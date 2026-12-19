#include "net/soundcloud_music.hpp"

#include "assistant/assistant_intents.hpp"
#include "net/http_client.hpp"
#include "net/soundcloud_track_match.hpp"
#include "system/station_helpers.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <map>
#include <sys/stat.h>
#include <unistd.h>

namespace openstation {
namespace {

using json::Value;

constexpr char kScStatePath[] = "/data/local/openstation/.soundcloud-music.json";
constexpr char kScUserAgent[] =
    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36";

HttpResponse reply_json(Value v, int status = 200) {
    return HttpResponse::json(v.dump(-1), status);
}

HttpResponse error_json(const std::string& msg, int status = 400) {
    Value v = Value::make_obj();
    v["ok"] = Value::make_bool(false);
    v["error"] = Value::make_str(msg);
    return reply_json(std::move(v), status);
}

std::string str_field(const Value& obj, const char* key) {
    const auto* v = obj.get(key);
    return v ? v->as_str() : "";
}

bool valid_track_id(const std::string& s) {
    return !s.empty() && s.size() <= 24 &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

bool valid_playlist_id(const std::string& s) {
    if (valid_track_id(s)) return true;
    if (s.rfind("soundcloud:system-playlists:", 0) != 0 || s.size() > 96) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return std::isalnum(c) != 0 || c == ':' || c == '-' || c == '_';
    });
}

std::string playlist_id_of(const Value& pl) {
    if (const auto* idv = pl.get("id")) {
        if (idv->is_num() && idv->as_i64(0) > 0) return std::to_string(idv->as_i64(0));
        if (idv->is_str() && !idv->as_str().empty()) return idv->as_str();
    }
    return str_field(pl, "urn");
}

bool safe_post_req(const HttpRequest& req) {
    const std::string& v = req.origin;
    if (v.empty()) return true;
    if (!req.host.empty() && (v == "http://" + req.host || v == "https://" + req.host)) {
        return true;
    }
    return v.rfind("http://127.0.0.1", 0) == 0 ||
           v.rfind("http://[::1]", 0) == 0 ||
           v.rfind("http://localhost", 0) == 0 ||
           v.rfind("http://192.168.", 0) == 0 ||
           v.rfind("http://10.", 0) == 0 ||
           v.rfind("http://172.", 0) == 0 ||
           v.rfind("http://100.", 0) == 0 ||
           v.find(".local") != std::string::npos;
}

bool is_sc_url(const std::string& q) {
    return q.rfind("https://soundcloud.com/", 0) == 0 ||
           q.rfind("http://soundcloud.com/", 0) == 0 ||
           q.rfind("https://m.soundcloud.com/", 0) == 0 ||
           q.rfind("http://m.soundcloud.com/", 0) == 0 ||
           q.rfind("https://on.soundcloud.com/", 0) == 0 ||
           q.rfind("http://on.soundcloud.com/", 0) == 0;
}

std::string normalize_sc_url(std::string url) {
    if (url.rfind("https://m.soundcloud.com/", 0) == 0) {
        url.replace(0, 25, "https://soundcloud.com/");
    } else if (url.rfind("http://m.soundcloud.com/", 0) == 0) {
        url.replace(0, 24, "https://soundcloud.com/");
    } else if (url.rfind("http://soundcloud.com/", 0) == 0) {
        url.replace(0, 7, "https://");
    } else if (url.rfind("http://on.soundcloud.com/", 0) == 0) {
        url.replace(0, 7, "https://");
    }
    return url;
}

std::string resolve_share_url_if_needed(const std::string& url, const std::atomic<bool>& shutdown) {
    if (url.rfind("https://on.soundcloud.com/", 0) != 0) return url;
    HttpClientRequest req;
    req.method = "HEAD";
    req.url = url;
    req.headers["User-Agent"] = kScUserAgent;
    req.timeout_ms = 5000;
    req.max_redirects = 4;
    req.abort_req = &shutdown;
    const HttpClientResponse resp = http_perform(req);
    if (!resp.final_url.empty() && resp.final_url.rfind("https://soundcloud.com/", 0) == 0) {
        return resp.final_url;
    }
    return url;
}

} // namespace

SoundCloudMusic::SoundCloudMusic(const std::atomic<bool>& shutdown) : shutdown_(shutdown) {
    load_state();
}

bool SoundCloudMusic::load_state() {
    const int fd = ::open(kScStatePath, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st {};
    std::array<char, 8192> buf {};
    const ssize_t sz = (fstat(fd, &st) == 0 && S_ISREG(st.st_mode))
                           ? ::read(fd, buf.data(), buf.size() - 1)
                           : -1;
    ::close(fd);
    if (sz <= 0) return false;
    Value root;
    if (!json::Parser::parse(std::string(buf.data(), static_cast<size_t>(sz)), root) || !root.is_obj()) {
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    client_id_ = str_field(root, "clientId");
    oauth_token_ = soundcloud::normalize_oauth_token(str_field(root, "oauthToken"));
    user_id_ = root.get("userId") ? root.get("userId")->as_i64(0) : 0;
    username_ = str_field(root, "username");
    full_name_ = str_field(root, "fullName");
    avatar_url_ = str_field(root, "avatarUrl");
    if (!client_id_.empty()) {
        client_id_until_ = Clock::now() + std::chrono::hours(6);
    }
    return true;
}

bool SoundCloudMusic::save_state() const {
    Value root = Value::make_obj();
    {
        std::lock_guard<std::mutex> lk(mu_);
        root["clientId"] = Value::make_str(client_id_);
        root["oauthToken"] = Value::make_str(oauth_token_);
        root["userId"] = Value::make_int(user_id_);
        root["username"] = Value::make_str(username_);
        root["fullName"] = Value::make_str(full_name_);
        root["avatarUrl"] = Value::make_str(avatar_url_);
    }
    const std::string data = root.dump(2) + "\n";
    char temp[] = "/data/local/openstation/.soundcloud-music-XXXXXX";
    const int fd = mkstemp(temp);
    if (fd < 0) return false;
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t w = ::write(fd, data.data() + sent, data.size() - sent);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        sent += static_cast<size_t>(w);
    }
    const bool ok = (sent == data.size()) && (::fsync(fd) == 0);
    ::fchmod(fd, 0600);
    const bool closed = (::close(fd) == 0);
    if (ok && closed && ::rename(temp, kScStatePath) == 0) return true;
    ::unlink(temp);
    return false;
}

bool SoundCloudMusic::is_logged_in() {
    std::lock_guard<std::mutex> lk(mu_);
    return !oauth_token_.empty() && user_id_ > 0;
}

bool SoundCloudMusic::ensure_client_id(bool force_refresh) {
    std::string stale_cid;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!force_refresh && !client_id_.empty() && Clock::now() < client_id_until_) {
            return true;
        }
        if (force_refresh) {
            stale_cid = client_id_;
        }
    }

    std::lock_guard<std::mutex> rlk(refresh_mu_);
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!client_id_.empty() && Clock::now() < client_id_until_ &&
            (!force_refresh || client_id_ != stale_cid)) {
            return true;
        }
    }

    std::string found_cid;
    std::string last_diag;

    auto try_host_page = [&](const char* page_url, int timeout_ms) {
        if (!found_cid.empty() || shutdown_.load()) return;
        HttpClientRequest page_req;
        page_req.method = "GET";
        page_req.url = page_url;
        page_req.headers["User-Agent"] = kScUserAgent;
        page_req.headers["Accept"] = "text/html,application/xhtml+xml,*/*";
        page_req.timeout_ms = timeout_ms;
        page_req.max_body_bytes = 2 * 1024 * 1024;
        page_req.abort_req = &shutdown_;
        const HttpClientResponse page_resp = http_perform(page_req);
        if (!page_resp.ok || page_resp.status_code != 200) {
            last_diag = std::string(page_url) + " -> status=" + std::to_string(page_resp.status_code) +
                        " err=" + page_resp.error;
            LOGW("SoundCloud", "ClientId page fetch failed: %s", last_diag.c_str());
            return;
        }
        found_cid = soundcloud::extract_client_id_from_html(page_resp.body);
        if (!found_cid.empty()) {
            LOGI("SoundCloud", "Extracted client_id inline from %s", page_url);
            return;
        }
        const auto scripts = soundcloud::extract_script_urls_from_html(page_resp.body);
        for (size_t i = 0; i < scripts.size() && i < 10 && !shutdown_.load(); ++i) {
            HttpClientRequest js_req;
            js_req.method = "GET";
            js_req.url = scripts[i];
            js_req.headers["User-Agent"] = kScUserAgent;
            js_req.headers["Accept"] = "*/*";
            js_req.timeout_ms = 9000;
            js_req.max_body_bytes = 4 * 1024 * 1024;
            js_req.abort_req = &shutdown_;
            const HttpClientResponse js_resp = http_perform(js_req);
            if (!js_resp.ok || js_resp.status_code != 200) continue;
            found_cid = soundcloud::extract_client_id_from_js(js_resp.body);
            if (!found_cid.empty()) break;
        }
    };

    // m.soundcloud.com embeds runtimeConfig.clientId directly in __NEXT_DATA__ HTML (~57 KB)
    // and connects even where root soundcloud.com is SNI-blocked or throttled.
    try_host_page("https://m.soundcloud.com", 7000);
    if (found_cid.empty()) {
        try_host_page("https://soundcloud.com", 6500);
    }

    if (found_cid.empty()) {
        std::lock_guard<std::mutex> lk(mu_);
        if (force_refresh && !stale_cid.empty() && client_id_ == stale_cid) {
            client_id_.clear();
            client_id_until_ = Clock::time_point{};
        }
        if (!client_id_.empty()) return true;
        last_error_ = "Не удалось подключиться к SoundCloud";
        LOGW("SoundCloud", "ensure_client_id failed: %s", last_diag.c_str());
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(mu_);
        client_id_ = found_cid;
        client_id_until_ = Clock::now() + std::chrono::hours(12);
        last_error_.clear();
    }
    save_state();
    LOGI("SoundCloud", "Refreshed public client_id=%s", found_cid.c_str());
    return true;
}

int SoundCloudMusic::api_method(const std::string& method,
                                const std::string& url_or_path,
                                const std::string& body,
                                Value& out,
                                bool send_oauth,
                                const std::string* override_oauth) {
    if (!ensure_client_id(false)) return 503;

    auto perform_once = [&](int& status_code, bool with_oauth) -> bool {
        std::string cid, tok;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cid = client_id_;
            tok = override_oauth ? *override_oauth : oauth_token_;
        }
        std::string full = url_or_path;
        if (full.rfind("http://", 0) != 0 && full.rfind("https://", 0) != 0) {
            if (full.empty() || full[0] != '/') full.insert(full.begin(), '/');
            full = "https://api-v2.soundcloud.com" + full;
        }
        if (full.find("client_id=") == std::string::npos) {
            full += (full.find('?') == std::string::npos ? "?client_id=" : "&client_id=") + cid;
        }
        HttpClientRequest req;
        req.method = method;
        req.url = full;
        req.headers["User-Agent"] = kScUserAgent;
        req.headers["Accept"] = "application/json";
        if (with_oauth && !tok.empty()) {
            req.headers["Authorization"] = "OAuth " + tok;
        }
        if (!body.empty()) {
            req.body = body;
            req.headers["Content-Type"] = "application/json";
        }
        req.timeout_ms = 9000;
        req.max_body_bytes = 2 * 1024 * 1024;
        req.abort_req = &shutdown_;
        const HttpClientResponse resp = http_perform(req);
        if (!resp.ok) {
            status_code = 502;
            LOGW("SoundCloud", "API %s failed: %s (%s)", method.c_str(), url_or_path.c_str(), resp.error.c_str());
            return false;
        }
        status_code = resp.status_code;
        if (!resp.body.empty()) {
            json::Parser::parse(resp.body, out);
        }
        return status_code >= 200 && status_code < 300;
    };

    const bool is_private_ep = (url_or_path.rfind("/me", 0) == 0 ||
                                url_or_path.rfind("/users/", 0) == 0 ||
                                url_or_path.rfind("/stream", 0) == 0);

    int code = 0;
    if (perform_once(code, send_oauth)) return code;
    if (code == 401 && send_oauth && !override_oauth && !is_private_ep) {
        // Never allow an expired/revoked oauth_token to poison public endpoints.
        out = Value::make_null();
        if (perform_once(code, false)) return code;
    }
    if ((code == 401 || code == 403) && ensure_client_id(true)) {
        out = Value::make_null();
        if (perform_once(code, send_oauth && (is_private_ep || override_oauth != nullptr))) {
            return code;
        }
    }
    if (code == 401 && is_private_ep && send_oauth && !override_oauth) {
        bool had_tok = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            had_tok = !oauth_token_.empty();
            oauth_token_.clear();
            user_id_ = 0;
            username_.clear();
            full_name_.clear();
            avatar_url_.clear();
            last_error_ = "Сессия SoundCloud истекла — войдите заново.";
        }
        if (had_tok) {
            save_state();
            LOGW("SoundCloud", "Cleared expired OAuth token after 401 on %s", url_or_path.c_str());
        }
    }
    return code;
}

int SoundCloudMusic::api_get(const std::string& url_or_path, Value& out, bool send_oauth,
                             const std::string* override_oauth) {
    return api_method("GET", url_or_path, "", out, send_oauth, override_oauth);
}

bool SoundCloudMusic::refresh_profile(std::string& err_out) {
    Value me;
    const int code = api_get("/me", me, true);
    if (code < 200 || code >= 300 || !me.is_obj()) {
        err_out = (code == 401 || code == 403)
                      ? "Недействительный токен SoundCloud (OAuth)"
                      : ("SoundCloud вернул HTTP " + std::to_string(code));
        return false;
    }
    const int64_t uid = me.get("id") ? me.get("id")->as_i64(0) : 0;
    if (uid <= 0) {
        err_out = "Не удалось прочитать профиль SoundCloud";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        user_id_ = uid;
        username_ = str_field(me, "username");
        full_name_ = str_field(me, "full_name");
        avatar_url_ = soundcloud::upgrade_artwork_url(str_field(me, "avatar_url"));
        last_error_.clear();
    }
    save_state();
    return true;
}

void SoundCloudMusic::append_hydrated_tracks(const Value* arr,
                                             Value& items,
                                             bool unwrap_track_field,
                                             bool default_liked) {
    if (!arr || !arr->is_arr() || items.arr_val.size() >= 45) return;

    struct Candidate {
        Value obj;
        int64_t tid = 0;
        bool needs_hydrate = false;
    };
    std::vector<Candidate> cands;
    cands.reserve(arr->arr_val.size());

    auto push_candidate = [&](const Value* tr) {
        if (!tr || !tr->is_obj()) return;
        const int64_t tid = tr->get("id") ? tr->get("id")->as_i64(0) : 0;
        if (tid <= 0) return;
        const std::string kind = str_field(*tr, "kind");
        if (!kind.empty() && kind != "track") return;
        const bool has_media = tr->get("media") && tr->get("media")->is_obj();
        const bool has_title = !str_field(*tr, "title").empty();
        Candidate c;
        c.obj = *tr;
        c.tid = tid;
        c.needs_hydrate = (!has_media || !has_title);
        cands.push_back(std::move(c));
    };

    for (const auto& el : arr->arr_val) {
        if (cands.size() >= 50) break;
        const Value* tr = &el;
        if (unwrap_track_field && el.is_obj()) {
            if (const auto* inner = el.get("track"); inner && inner->is_obj()) {
                tr = inner;
            } else if (const auto* orig = el.get("origin"); orig && orig->is_obj()) {
                tr = orig;
            } else if (const auto* pl = el.get("playlist"); pl && pl->is_obj()) {
                if (const auto* ptrs = pl->get("tracks"); ptrs && ptrs->is_arr()) {
                    for (const auto& sub : ptrs->arr_val) {
                        if (cands.size() >= 50) break;
                        push_candidate(&sub);
                    }
                }
                continue;
            }
        }
        push_candidate(tr);
    }

    // SoundCloud playlists and mixed-selections return stub track objects ({id, kind})
    // beyond index 5; batch-hydrate them via /tracks?ids=... so no blank rows appear.
    std::string ids_csv;
    size_t stub_count = 0;
    for (const auto& c : cands) {
        if (!c.needs_hydrate || stub_count >= 50) continue;
        if (!ids_csv.empty()) ids_csv += ',';
        ids_csv += std::to_string(c.tid);
        ++stub_count;
    }

    std::map<int64_t, Value> hydrated;
    if (!ids_csv.empty() && !shutdown_.load()) {
        Value full_arr;
        const int hcode = api_get("/tracks?ids=" + ids_csv, full_arr, false);
        if (hcode >= 200 && hcode < 300 && full_arr.is_arr()) {
            for (const auto& row : full_arr.arr_val) {
                if (!row.is_obj()) continue;
                const int64_t rtid = row.get("id") ? row.get("id")->as_i64(0) : 0;
                if (rtid > 0) hydrated[rtid] = row;
            }
        }
    }

    for (const auto& c : cands) {
        if (items.arr_val.size() >= 45) break;
        const Value* src = &c.obj;
        if (c.needs_hydrate) {
            auto it = hydrated.find(c.tid);
            if (it == hydrated.end()) continue;
            src = &it->second;
        }
        if (str_field(*src, "title").empty() && !src->get("media")) continue;
        Value norm = soundcloud::normalize_track_json(*src, default_liked);
        if (!norm.is_null() && !str_field(norm, "title").empty()) {
            items.push(std::move(norm));
        }
    }
}

bool SoundCloudMusic::resolve_track_stream(const std::string& track_id, Value& out, int* http_status_out) {
    if (!valid_track_id(track_id)) {
        if (http_status_out) *http_status_out = 400;
        return false;
    }
    Value track_v;
    const int code = api_get("/tracks/" + track_id, track_v, is_logged_in());
    if (code < 200 || code >= 300 || !track_v.is_obj()) {
        if (http_status_out) *http_status_out = (code == 503 || code == 404) ? code : 502;
        out = Value::make_obj();
        out["ok"] = Value::make_bool(false);
        out["error"] = Value::make_str(code == 404
                                           ? "Трек SoundCloud не найден."
                                           : "Не удалось получить данные трека SoundCloud.");
        return false;
    }

    const std::string policy = str_field(track_v, "policy");
    const std::string tstate = str_field(track_v, "state");
    if (policy == "BLOCK" || tstate == "blocked") {
        if (http_status_out) *http_status_out = 403;
        out = Value::make_obj();
        out["ok"] = Value::make_bool(false);
        out["error"] = Value::make_str("Трек недоступен в этом регионе или ограничен правообладателем.");
        return false;
    }

    const soundcloud::ResolvedTranscoding tr = soundcloud::select_best_transcoding(track_v);
    Value norm = soundcloud::normalize_track_json(track_v);
    if (!norm.is_obj()) {
        if (http_status_out) *http_status_out = 502;
        return false;
    }
    if (tr.drm_only || tr.transcoding_url.empty()) {
        if (http_status_out) *http_status_out = 403;
        out = Value::make_obj();
        out["ok"] = Value::make_bool(false);
        out["drmProtected"] = Value::make_bool(tr.drm_only);
        out["error"] = Value::make_str(
            tr.drm_only
                ? "Трек защищён DRM (SoundCloud Go+) и не может воспроизводиться напрямую."
                : "Для трека нет поддерживаемого аудиопотока.");
        return false;
    }

    std::string resolve_url = tr.transcoding_url;
    const std::string track_auth = str_field(track_v, "track_authorization");
    if (!track_auth.empty() && resolve_url.find("track_authorization=") == std::string::npos) {
        resolve_url += (resolve_url.find('?') == std::string::npos ? "?" : "&") +
                       std::string("track_authorization=") + url_encode(track_auth);
    }

    Value cdn_json;
    const int s_code = api_get(resolve_url, cdn_json, is_logged_in());
    const std::string stream_url = (s_code >= 200 && s_code < 300 && cdn_json.is_obj())
                                       ? str_field(cdn_json, "url")
                                       : "";
    if (stream_url.empty()) {
        if (http_status_out) *http_status_out = (s_code == 503 || s_code == 403 || s_code == 404) ? s_code : 502;
        out = Value::make_obj();
        out["ok"] = Value::make_bool(false);
        out["error"] = Value::make_str("SoundCloud не выдал ссылку на поток.");
        return false;
    }

    if (http_status_out) *http_status_out = 200;
    out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["streamUrl"] = Value::make_str(stream_url);
    out["protocol"] = Value::make_str(tr.protocol);
    out["mimeType"] = Value::make_str(tr.mime_type);
    out["snip"] = Value::make_bool(tr.is_snip);
    out["track"] = std::move(norm);
    return true;
}

HttpResponse SoundCloudMusic::get_status() {
    {
        std::string cur_tok, cur_user;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cur_tok = oauth_token_;
            cur_user = username_;
        }
        if (!cur_tok.empty() && cur_user.empty()) {
            std::string dummy_err;
            refresh_profile(dummy_err);
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["loggedIn"] = Value::make_bool(!oauth_token_.empty() && user_id_ > 0);
    out["userId"] = Value::make_int(user_id_);
    out["username"] = Value::make_str(username_);
    out["fullName"] = Value::make_str(full_name_);
    out["avatarUrl"] = Value::make_str(avatar_url_);
    out["clientIdReady"] = Value::make_bool(!client_id_.empty());
    out["error"] = Value::make_str(last_error_);
    return reply_json(std::move(out));
}

HttpResponse SoundCloudMusic::post_auth(const Value& input) {
    const std::string action = str_field(input, "action");
    if (action == "logout") {
        {
            std::lock_guard<std::mutex> lk(mu_);
            oauth_token_.clear();
            user_id_ = 0;
            username_.clear();
            full_name_.clear();
            avatar_url_.clear();
            last_error_.clear();
        }
        save_state();
        return get_status();
    }

    const std::string tok = soundcloud::normalize_oauth_token(str_field(input, "oauthToken"));
    if (tok.size() < 10) {
        return error_json("Укажите корректный oauth_token SoundCloud.", 400);
    }

    // Validate candidate token before mutating shared oauth_token_ (avoids exposing unvalidated token on race)
    Value me;
    const int code = api_get("/me", me, true, &tok);
    if (code < 200 || code >= 300 || !me.is_obj()) {
        const std::string err = (code == 401 || code == 403)
                                    ? "Недействительный токен SoundCloud (OAuth)"
                                    : ("SoundCloud вернул HTTP " + std::to_string(code));
        return error_json(err, 401);
    }
    const int64_t uid = me.get("id") ? me.get("id")->as_i64(0) : 0;
    if (uid <= 0) {
        return error_json("Не удалось прочитать профиль SoundCloud", 401);
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        oauth_token_ = tok;
        user_id_ = uid;
        username_ = str_field(me, "username");
        full_name_ = str_field(me, "full_name");
        avatar_url_ = soundcloud::upgrade_artwork_url(str_field(me, "avatar_url"));
        last_error_.clear();
    }
    save_state();
    return get_status();
}

HttpResponse SoundCloudMusic::post_browse(const Value& input) {
    const std::string section = str_field(input, "section");
    const std::string q = str_field(input, "query");
    const std::string id = str_field(input, "id");
    const std::string cursor = str_field(input, "cursor");
    const int64_t offset = input.get("offset") ? std::max<int64_t>(0, input.get("offset")->as_i64(0)) : 0;

    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["section"] = Value::make_str(section);
    Value items = Value::make_arr();
    std::string next_cursor;

    if (cursor.size() > 2048) return error_json("Некорректный курсор пагинации.", 400);
    const bool use_cursor = (cursor.rfind("https://api-v2.soundcloud.com/", 0) == 0);
    auto set_next_cursor = [&](const Value& doc) {
        const std::string nh = str_field(doc, "next_href");
        if (nh.rfind("https://api-v2.soundcloud.com/", 0) == 0) {
            next_cursor = nh;
        }
    };

    auto push_playlist_rows = [&](const Value* arr, bool unwrap_playlist) {
        if (!arr || !arr->is_arr()) return;
        for (const auto& entry : arr->arr_val) {
            const Value* pl = unwrap_playlist ? entry.get("playlist") : &entry;
            if (!pl || !pl->is_obj()) continue;
            const std::string pid = playlist_id_of(*pl);
            if (pid.empty()) continue;
            Value item = Value::make_obj();
            item["id"] = Value::make_str(pid);
            item["kind"] = Value::make_str("playlist");
            item["title"] = Value::make_str(str_field(*pl, "title"));
            const auto* usr = pl->get("user");
            item["artist"] = Value::make_str((usr && usr->get("username")) ? usr->get("username")->as_str() : "SoundCloud");
            std::string art = str_field(*pl, "artwork_url");
            if (art.empty() && pl->get("tracks") && pl->get("tracks")->is_arr() && !pl->get("tracks")->arr_val.empty()) {
                art = str_field(pl->get("tracks")->arr_val[0], "artwork_url");
            }
            item["artworkUrl"] = Value::make_str(soundcloud::upgrade_artwork_url(art));
            item["trackCount"] = Value::make_int(pl->get("track_count") ? pl->get("track_count")->as_i64(0) : 0);
            items.push(std::move(item));
        }
    };

    if (section == "search") {
        if (q.empty()) return error_json("Введите запрос для поиска.", 400);
        if (q.size() > 256) return error_json("Слишком длинный поисковый запрос (максимум 256 байт).", 400);
        if (is_sc_url(q) && !use_cursor) {
            const std::string clean_url = resolve_share_url_if_needed(normalize_sc_url(q), shutdown_);
            Value resolved;
            const int code = api_get("/resolve?url=" + url_encode(clean_url), resolved, false);
            if (code == 503) return error_json("SoundCloud временно недоступен.", 503);
            if (code == 404) return error_json("Ссылка в SoundCloud не найдена.", 404);
            if (code < 200 || code >= 300 || !resolved.is_obj()) {
                return error_json("Не удалось открыть ссылку SoundCloud.", 502);
            }
            const std::string k = str_field(resolved, "kind");
            if (k == "track") {
                Value norm = soundcloud::normalize_track_json(resolved);
                if (!norm.is_null()) items.push(std::move(norm));
            } else if ((k == "playlist" || k == "system-playlist") && resolved.get("tracks")) {
                append_hydrated_tracks(resolved.get("tracks"), items, false);
            } else if (k == "user") {
                const int64_t uid = resolved.get("id") ? resolved.get("id")->as_i64(0) : 0;
                if (uid > 0) {
                    Value ut;
                    if (api_get("/users/" + std::to_string(uid) + "/tracks?limit=30", ut, false) == 200) {
                        append_hydrated_tracks(ut.get("collection"), items, false);
                        set_next_cursor(ut);
                    }
                }
            }
        } else {
            Value data;
            const std::string ep = use_cursor
                                       ? cursor
                                       : ("/search/tracks?q=" + url_encode(q) + "&limit=25&offset=" + std::to_string(offset));
            const int code = api_get(ep, data, false);
            if (code < 200 || code >= 300) {
                return error_json("Поиск SoundCloud временно недоступен.", code == 503 ? 503 : 502);
            }
            append_hydrated_tracks(data.get("collection"), items, false);
            set_next_cursor(data);
        }
    } else if (section == "likes") {
        if (!is_logged_in()) return error_json("Войдите в аккаунт SoundCloud для доступа к лайкам.", 401);
        Value data;
        const std::string ep = use_cursor ? cursor : "/me/track_likes?limit=40";
        const int code = api_get(ep, data, true);
        if (code == 401) return error_json("Сессия SoundCloud истекла — войдите заново.", 401);
        if (code < 200 || code >= 300) return error_json("Не удалось загрузить лайки SoundCloud.", 502);
        append_hydrated_tracks(data.get("collection"), items, true, true);
        set_next_cursor(data);
    } else if (section == "feed") {
        if (!is_logged_in()) return error_json("Войдите в аккаунт SoundCloud для доступа к ленте.", 401);
        Value data;
        const std::string ep = use_cursor ? cursor : "/stream?limit=35";
        const int code = api_get(ep, data, true);
        if (code == 401) return error_json("Сессия SoundCloud истекла — войдите заново.", 401);
        if (code < 200 || code >= 300) return error_json("Не удалось загрузить ленту подписок.", 502);
        append_hydrated_tracks(data.get("collection"), items, true);
        set_next_cursor(data);
    } else if (section == "related") {
        if (!valid_track_id(id)) return error_json("Некорректный ID трека.", 400);
        Value data;
        const int code = api_get("/tracks/" + id + "/related?limit=25", data, false);
        if (code < 200 || code >= 300) return error_json("Не удалось подобрать похожие треки.", 502);
        append_hydrated_tracks(data.get("collection"), items, false);
    } else if (section == "playlist") {
        if (!valid_playlist_id(id)) return error_json("Некорректный ID плейлиста.", 400);
        Value data;
        const std::string ep = (id.rfind("soundcloud:system-playlists:", 0) == 0)
                                   ? ("/system-playlists/" + url_encode(id))
                                   : ("/playlists/" + id + "?representation=full");
        const int code = api_get(ep, data, is_logged_in());
        if (code < 200 || code >= 300) return error_json("Не удалось загрузить плейлист.", code == 404 ? 404 : 502);
        append_hydrated_tracks(data.get("tracks"), items, false);
    } else if (section == "playlists") {
        if (is_logged_in()) {
            Value data;
            const std::string ep = use_cursor ? cursor : "/me/library/all?limit=30";
            const int code = api_get(ep, data, true);
            if (code == 401) return error_json("Сессия SoundCloud истекла — войдите заново.", 401);
            if (code < 200 || code >= 300) return error_json("Не удалось загрузить плейлисты SoundCloud.", 502);
            push_playlist_rows(data.get("collection"), true);
            set_next_cursor(data);
        } else {
            Value data;
            const std::string ep = use_cursor
                                       ? cursor
                                       : ("/search/playlists?q=trending%20mix&limit=16&offset=" + std::to_string(offset));
            const int code = api_get(ep, data, false);
            if (code < 200 || code >= 300) {
                return error_json("Подборки плейлистов SoundCloud временно недоступны.", code == 503 ? 503 : 502);
            }
            push_playlist_rows(data.get("collection"), false);
            set_next_cursor(data);
        }
    } else {
        // Default: discover via mixed-selections (+ curated popular tracks fallback)
        Value data;
        const std::string ep = use_cursor ? cursor : "/mixed-selections?variant_version=1&limit=10";
        const int code = api_get(ep, data, false);
        if (code >= 200 && code < 300 && data.get("collection") && data.get("collection")->is_arr()) {
            for (const auto& sel : data.get("collection")->arr_val) {
                const auto* inner_items = sel.get("items");
                const auto* coll = inner_items ? inner_items->get("collection") : nullptr;
                if (!coll || !coll->is_arr()) continue;
                for (const auto& pl : coll->arr_val) {
                    if (pl.get("tracks") && pl.get("tracks")->is_arr()) {
                        append_hydrated_tracks(pl.get("tracks"), items, false);
                    } else if (pl.get("media")) {
                        Value norm = soundcloud::normalize_track_json(pl);
                        if (!norm.is_null() && items.arr_val.size() < 45) items.push(std::move(norm));
                    }
                    if (items.arr_val.size() >= 35) break;
                }
                if (items.arr_val.size() >= 35) break;
            }
            set_next_cursor(data);
        }
        if (items.arr_val.empty()) {
            Value fallback;
            const int fcode = api_get("/search/tracks?q=top%20electronic%20chill&limit=25", fallback, false);
            if (fcode >= 200 && fcode < 300) {
                append_hydrated_tracks(fallback.get("collection"), items, false);
                set_next_cursor(fallback);
            } else if (code < 200 || code >= 300) {
                return error_json("Каталог SoundCloud временно недоступен.", (fcode == 503 || code == 503) ? 503 : 502);
            }
        }
    }

    out["items"] = std::move(items);
    if (!next_cursor.empty()) {
        out["nextCursor"] = Value::make_str(next_cursor);
    }
    return reply_json(std::move(out));
}

HttpResponse SoundCloudMusic::get_resolve(const std::string& track_id) {
    Value out;
    int http_st = 404;
    if (!resolve_track_stream(track_id, out, &http_st)) {
        const std::string err = out.is_obj() ? str_field(out, "error") : "Не удалось загрузить поток SoundCloud";
        return error_json(err.empty() ? "Трек недоступен" : err, http_st);
    }
    return reply_json(std::move(out));
}

HttpResponse SoundCloudMusic::post_like(const Value& input) {
    if (!is_logged_in()) return error_json("Войдите в аккаунт SoundCloud для лайков.", 401);
    const std::string tid = str_field(input, "trackId");
    if (!valid_track_id(tid)) return error_json("Некорректный ID трека.", 400);
    const bool like = input.get("liked") ? input.get("liked")->as_bool(true) : true;
    int64_t uid = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        uid = user_id_;
    }
    Value resp_v;
    const std::string path = "/users/" + std::to_string(uid) + "/track_likes/" + tid;
    const int code = api_method(like ? "PUT" : "DELETE", path, like ? "{}" : "", resp_v, true);
    if (code == 401) {
        return error_json("Сессия SoundCloud истекла — войдите заново.", 401);
    }
    if (code < 200 || code >= 300) {
        return error_json("Не удалось обновить лайк в SoundCloud.", 502);
    }
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["liked"] = Value::make_bool(like);
    out["trackId"] = Value::make_str(tid);
    return reply_json(std::move(out));
}

HttpResponse SoundCloudMusic::post_command(const Value& input) {
    const std::string action = str_field(input, "action");
    if (!ensure_launcher_service_udp(8086)) {
        return error_json("Аудиослужба станции недоступна (UDP 8086).", 503);
    }

    if (action == "play" && (input.get("track") || !str_field(input, "trackId").empty())) {
        Value track = input.get("track") ? *input.get("track") : Value::make_null();
        if (!track.is_obj()) {
            const std::string tid = str_field(input, "trackId");
            if (!valid_track_id(tid)) return error_json("Не указан трек.", 400);
            Value raw;
            const int code = api_get("/tracks/" + tid, raw, is_logged_in());
            if (code < 200 || code >= 300) return error_json("Трек SoundCloud не найден.", code == 503 ? 503 : 404);
            track = soundcloud::normalize_track_json(raw);
        }
        if (track.get("playable") && !track.get("playable")->as_bool(true)) {
            const bool drm = track.get("drmProtected") && track.get("drmProtected")->as_bool(false);
            return error_json(drm
                                  ? "Трек защищён DRM (SoundCloud Go+) и недоступен для воспроизведения."
                                  : "Трек SoundCloud недоступен для воспроизведения.",
                              403);
        }
        Value udp = Value::make_obj();
        udp["cmd"] = Value::make_str("sc_play");
        udp["track"] = track;
        if (const auto* q = input.get("queue"); q && q->is_arr()) {
            // Cap UDP datagram safely inside StationAudioService's 32 KB receive buffer (<= 22 KB).
            Value capped = Value::make_arr();
            size_t budget = track.dump(-1).size() + 256;
            for (const auto& item : q->arr_val) {
                const size_t item_sz = item.dump(-1).size() + 2;
                if (capped.arr_val.size() >= 35 || budget + item_sz > 22000) break;
                budget += item_sz;
                capped.push(item);
            }
            udp["queue"] = std::move(capped);
        }
        if (const auto* src_lbl = input.get("sourceLabel"); src_lbl && src_lbl->is_str()) {
            udp["sourceLabel"] = *src_lbl;
        }
        if (!send_udp_json(8086, udp.dump(-1))) {
            return error_json("Не удалось передать команду воспроизведения плееру.", 502);
        }
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["started"] = Value::make_bool(true);
        out["track"] = track;
        return reply_json(std::move(out));
    }

    if (action == "seek") {
        const int64_t pos_ms = input.get("positionMs") ? input.get("positionMs")->as_i64(0) : 0;
        Value udp = Value::make_obj();
        udp["cmd"] = Value::make_str("sc_action");
        udp["action"] = Value::make_str("SEEK_TO");
        udp["positionMs"] = Value::make_int(std::max<int64_t>(0, pos_ms));
        if (!send_udp_json(8086, udp.dump(-1))) {
            return error_json("Не удалось передать перемотку плееру.", 502);
        }
        return HttpResponse::json("{\"ok\":true}");
    }

    if (action == "play_wave" || action == "play_my_wave" || action == "play_liked") {
        Value vc = input;
        if (action == "play_wave") vc["action"] = Value::make_str("play_my_wave");
        return voice_command(vc);
    }

    if (action == "like" || action == "unlike" || action == "dislike") {
        const std::string tid = str_field(input, "trackId");
        bool api_synced = false;
        if (action == "like" && !is_logged_in()) {
            return error_json("Войдите в аккаунт SoundCloud для лайков.", 401);
        }
        if (valid_track_id(tid) && is_logged_in()) {
            Value lk = Value::make_obj();
            lk["trackId"] = Value::make_str(tid);
            lk["liked"] = Value::make_bool(action == "like");
            const auto lres = post_like(lk);
            if (lres.status != 200) {
                return lres;
            }
            api_synced = true;
        }
        Value udp = Value::make_obj();
        udp["cmd"] = Value::make_str("sc_action");
        udp["action"] = Value::make_str(action == "like" ? "LIKE" : (action == "dislike" ? "DISLIKE" : "UNLIKE"));
        udp["apiSynced"] = Value::make_bool(api_synced);
        if (!send_udp_json(8086, udp.dump(-1))) {
            return error_json("Не удалось передать оценку плееру.", 502);
        }
        Value out = Value::make_obj();
        out["ok"] = Value::make_bool(true);
        out["confirmed"] = Value::make_bool(action == "like" && api_synced);
        return reply_json(std::move(out));
    }

    std::string act_up = action;
    if (act_up == "pause") act_up = "PAUSE";
    else if (act_up == "resume" || act_up == "play") act_up = "RESUME";
    else if (act_up == "play_pause" || act_up == "toggle") act_up = "PLAY_PAUSE";
    else if (act_up == "next") act_up = "NEXT";
    else if (act_up == "prev" || act_up == "previous") act_up = "PREV";
    else if (act_up == "stop") act_up = "STOP";
    else return error_json("Неизвестная команда SoundCloud.", 400);

    Value udp = Value::make_obj();
    udp["cmd"] = Value::make_str("sc_action");
    udp["action"] = Value::make_str(act_up);
    if (!send_udp_json(8086, udp.dump(-1))) {
        return error_json("Не удалось передать команду плееру SoundCloud.", 502);
    }
    Value out = Value::make_obj();
    out["ok"] = Value::make_bool(true);
    out["action"] = Value::make_str(act_up);
    return reply_json(std::move(out));
}

HttpResponse SoundCloudMusic::voice_command(const Value& args) {
    std::string act = str_field(args, "action");
    std::string query = str_field(args, "query");
    const std::string title = str_field(args, "trackTitle");
    const std::string artist = str_field(args, "artist");
    if (query.empty() && (!title.empty() || !artist.empty())) {
        query = (!artist.empty() && !title.empty()) ? (artist + " " + title) : (!title.empty() ? title : artist);
    }

    if (act == "play_query" && is_liked_music_query(query, title, artist)) {
        act = "play_liked";
    }

    if (act == "play_query") {
        if (query.empty()) {
            return error_json("Уточните, что именно включить в SoundCloud.", 400);
        }
        Value browse_in = Value::make_obj();
        browse_in["section"] = Value::make_str("search");
        browse_in["query"] = Value::make_str(query);
        const auto br = post_browse(browse_in);
        Value parsed;
        if (br.status != 200 || !json::Parser::parse(std::string(br.body.begin(), br.body.end()), parsed)) {
            if (br.status == 404) return error_json("Ссылка в SoundCloud не найдена.", 404);
            return error_json("Поиск SoundCloud не ответил.", br.status >= 400 ? br.status : 502);
        }
        const auto* arr = parsed.get("items");
        if (!arr || !arr->is_arr() || arr->arr_val.empty()) {
            return error_json("В SoundCloud не найдены треки по запросу.", 404);
        }
        Value first;
        Value queue = Value::make_arr();
        for (const auto& item : arr->arr_val) {
            if (!item.get("playable") || !item.get("playable")->as_bool(false)) continue;
            if (first.is_null()) first = item;
            queue.push(item);
        }
        if (first.is_null()) {
            return error_json("Найденные треки SoundCloud защищены DRM или недоступны.", 403);
        }
        Value cmd_in = Value::make_obj();
        cmd_in["action"] = Value::make_str("play");
        cmd_in["track"] = first;
        cmd_in["queue"] = queue;
        cmd_in["sourceLabel"] = Value::make_str("SoundCloud · " + query);
        return post_command(cmd_in);
    }

    if (act == "play_liked") {
        if (!is_logged_in()) {
            Value err = Value::make_obj();
            err["ok"] = Value::make_bool(false);
            err["authRequired"] = Value::make_bool(true);
            err["error"] = Value::make_str("Войдите в аккаунт SoundCloud, чтобы включить ваши лайки.");
            return reply_json(std::move(err), 401);
        }
        Value browse_in = Value::make_obj();
        browse_in["section"] = Value::make_str("likes");
        const auto br = post_browse(browse_in);
        Value parsed;
        if (br.status != 200 || !json::Parser::parse(std::string(br.body.begin(), br.body.end()), parsed) ||
            !parsed.get("items") || !parsed.get("items")->is_arr() || parsed.get("items")->arr_val.empty()) {
            return error_json("Список ваших лайков в SoundCloud пуст.", br.status == 401 ? 401 : 404);
        }
        Value first;
        Value queue = Value::make_arr();
        for (const auto& item : parsed.get("items")->arr_val) {
            if (!item.get("playable") || !item.get("playable")->as_bool(false)) continue;
            if (first.is_null()) first = item;
            queue.push(item);
        }
        if (first.is_null()) return error_json("В ваших лайках SoundCloud нет воспроизводимых треков.", 404);
        Value cmd_in = Value::make_obj();
        cmd_in["action"] = Value::make_str("play");
        cmd_in["track"] = first;
        cmd_in["queue"] = queue;
        cmd_in["sourceLabel"] = Value::make_str("SoundCloud · Лайки");
        return post_command(cmd_in);
    }

    if (act == "play_my_wave") {
        const std::string sec = is_logged_in() ? "feed" : "discover";
        Value browse_in = Value::make_obj();
        browse_in["section"] = Value::make_str(sec);
        auto br = post_browse(browse_in);
        Value parsed;
        bool has_items = (br.status == 200 && json::Parser::parse(std::string(br.body.begin(), br.body.end()), parsed) &&
                          parsed.get("items") && parsed.get("items")->is_arr() && !parsed.get("items")->arr_val.empty());
        if (!has_items && sec != "discover") {
            browse_in["section"] = Value::make_str("discover");
            br = post_browse(browse_in);
            has_items = (br.status == 200 && json::Parser::parse(std::string(br.body.begin(), br.body.end()), parsed) &&
                         parsed.get("items") && parsed.get("items")->is_arr() && !parsed.get("items")->arr_val.empty());
        }
        if (!has_items) {
            return error_json("Лента SoundCloud пуста.", br.status >= 500 ? br.status : 404);
        }
        Value first;
        Value queue = Value::make_arr();
        for (const auto& item : parsed.get("items")->arr_val) {
            if (!item.get("playable") || !item.get("playable")->as_bool(false)) continue;
            if (first.is_null()) first = item;
            queue.push(item);
        }
        if (first.is_null()) return error_json("В ленте SoundCloud нет воспроизводимых треков.", 404);
        Value cmd_in = Value::make_obj();
        cmd_in["action"] = Value::make_str("play");
        cmd_in["track"] = first;
        cmd_in["queue"] = queue;
        cmd_in["sourceLabel"] = Value::make_str("SoundCloud · Волна");
        return post_command(cmd_in);
    }

    if (act == "seek") {
        if (!ensure_launcher_service_udp(8086)) {
            return error_json("Аудиослужба станции недоступна (UDP 8086).", 503);
        }
        const std::string mode = str_field(args, "mode");
        const auto* pos_sec = args.get("position_sec");
        const auto* secs_v = args.get("seconds");
        const bool is_abs = (mode == "absolute") || (pos_sec != nullptr);
        const auto* num_v = pos_sec ? pos_sec : secs_v;
        if (!num_v || !num_v->is_num()) {
            return error_json("Нужно указать время перемотки.", 400);
        }
        const int64_t val = num_v->as_i64(0);
        if (is_abs ? (val < 0 || val > 36000) : (val < -600 || val > 600)) {
            return error_json("Значение вне диапазона перемотки.", 400);
        }
        if (!is_abs && val == 0) {
            return error_json("Укажите ненулевое смещение перемотки.", 400);
        }
        Value udp = Value::make_obj();
        udp["cmd"] = Value::make_str("sc_action");
        if (is_abs) {
            udp["action"] = Value::make_str("SEEK_TO");
            udp["positionMs"] = Value::make_int(val * 1000LL);
        } else {
            udp["action"] = Value::make_str("SEEK_BY");
            udp["seconds"] = Value::make_int(val);
        }
        if (!send_udp_json(8086, udp.dump(-1))) {
            return error_json("Не удалось передать перемотку плееру SoundCloud.", 502);
        }
        return HttpResponse::json("{\"ok\":true}");
    }

    Value cmd_in = Value::make_obj();
    cmd_in["action"] = Value::make_str(act);
    const std::string tid = str_field(args, "trackId");
    if (!tid.empty()) cmd_in["trackId"] = Value::make_str(tid);
    return post_command(cmd_in);
}

Value SoundCloudMusic::music_command(const std::string& action, const Value& args, const std::atomic<bool>* abort) {
    if (shutdown_.load() || (abort && abort->load())) {
        Value err = Value::make_obj();
        err["ok"] = Value::make_bool(false);
        err["code"] = Value::make_str("cancelled");
        err["error"] = Value::make_str("Команда отменена");
        err["silent"] = Value::make_bool(false);
        err["stopSession"] = Value::make_bool(true);
        return err;
    }
    Value input = args;
    input["action"] = Value::make_str(action);
    const HttpResponse response = voice_command(input);
    Value result;
    if (!json::Parser::parse(std::string(response.body.begin(), response.body.end()), result) || !result.is_obj()) {
        Value err = Value::make_obj();
        err["ok"] = Value::make_bool(false);
        err["code"] = Value::make_str("soundcloud_response_invalid");
        err["error"] = Value::make_str("Не удалось прочитать ответ SoundCloud");
        err["silent"] = Value::make_bool(false);
        err["stopSession"] = Value::make_bool(true);
        return err;
    }
    if (shutdown_.load() || (abort && abort->load())) {
        Value err = Value::make_obj();
        err["ok"] = Value::make_bool(false);
        err["code"] = Value::make_str("cancelled");
        err["error"] = Value::make_str("Команда отменена");
        err["silent"] = Value::make_bool(false);
        err["stopSession"] = Value::make_bool(true);
        return err;
    }
    if (response.status != 200) {
        Value err = Value::make_obj();
        err["ok"] = Value::make_bool(false);
        err["code"] = Value::make_str("soundcloud_error");
        const auto* msg = result.get("error");
        err["error"] = Value::make_str((msg && msg->is_str() && !msg->as_str().empty()) ? msg->as_str() : "Ошибка SoundCloud");
        err["silent"] = Value::make_bool(false);
        err["stopSession"] = Value::make_bool(true);
        return err;
    }
    result["ok"] = Value::make_bool(true);
    if (const auto* auth_req = result.get("authRequired"); auth_req && auth_req->as_bool(false)) {
        result["ok"] = Value::make_bool(false);
    }
    if (const auto* conf = result.get("confirmed"); !conf || !conf->is_bool()) {
        result["confirmed"] = Value::make_bool(false);
    }
    return result;
}

HttpResponse SoundCloudMusic::handle(const HttpRequest& request) {
    if (request.method == "GET" && request.path == "/api/music/soundcloud/status") {
        return get_status();
    }
    if (request.method == "GET" && request.path == "/api/music/soundcloud/resolve") {
        return get_resolve(url_decode_str(get_query_param(request.query, "id")));
    }
    if (request.method != "POST") {
        return error_json("Неизвестный запрос SoundCloud.", 404);
    }
    if (!safe_post_req(request) || request.body.size() > 262144) {
        return error_json("Недопустимый запрос.", 400);
    }
    Value input;
    if (!json::Parser::parse(request.body, input) || !input.is_obj()) {
        return error_json("Ожидался JSON объект.", 400);
    }
    if (request.path == "/api/music/soundcloud/auth") return post_auth(input);
    if (request.path == "/api/music/soundcloud/browse") return post_browse(input);
    if (request.path == "/api/music/soundcloud/like") return post_like(input);
    if (request.path == "/api/music/soundcloud/command") return post_command(input);
    return error_json("Неизвестный endpoint SoundCloud.", 404);
}

} // namespace openstation
