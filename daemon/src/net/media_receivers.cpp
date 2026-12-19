#include "net/media_receivers.hpp"

#include "net/http_client.hpp"
#include "net/spotify_runtime_patch.hpp"
#include "system/station_helpers.hpp"
#include "utils/logger.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <mbedtls/sha256.h>
#include <string_view>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>
#include <vector>

namespace openstation {
namespace {

constexpr char kReceiverDir[] = "/data/local/openstation/receivers";
constexpr char kReceiverBaseUrl[] =
    "https://github.com/Olegu621/OPENSTATION/releases/download/v1.6.31/";

const MediaReceiverSpec kReceivers[] = {
    {"airplay", "/data/local/tmp/ya-airplay", "manage.sh", "OpenStationAirPlay2.tar", 8222720,
     "82222b8afaf7cd9dcb9966a82f90546b6d886fa68cff65aec152c975fdedbdad"},
    {"spotify", "/data/local/openstation/receivers/spotify", "control.sh", "OpenStationSpotifyConnect.tar", 19599360,
     "9810e77fe22b91c9a0bb8aa7db51ee8dc51e08c16cfd27d347ed0ed6c2488b09"},
};

bool is_airplay(const MediaReceiverSpec& receiver) {
    return std::string_view(receiver.id) == "airplay";
}

bool trusted_path(const char* path, bool directory) {
    struct stat st {};
    return lstat(path, &st) == 0 && (directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode)) &&
           st.st_uid == 0 && (st.st_mode & 0022) == 0;
}

bool trusted_receiver(const MediaReceiverSpec& receiver) {
    return trusted_path(receiver.root, true) &&
           trusted_path((std::string(receiver.root) + "/" + receiver.control).c_str(), false);
}

const char* receiver_compatibility(const MediaReceiverSpec& receiver) {
    char device[PROP_VALUE_MAX] {}, abi[PROP_VALUE_MAX] {};
    __system_property_get("ro.product.device", device);
    __system_property_get("ro.product.cpu.abi", abi);
    if (strcmp(device, "yandexstation_2") != 0 || strcmp(abi, "arm64-v8a") != 0)
        return "Доступно на Станции Макс (arm64)";
    if (!is_airplay(receiver)) return nullptr;
    char build[PROP_VALUE_MAX] {}, sdk[PROP_VALUE_MAX] {};
    __system_property_get("ro.build.version.incremental", build);
    __system_property_get("ro.build.version.sdk", sdk);
    if (strcmp(sdk, "28") != 0 || (strcmp(build, "5000000921") != 0 && strcmp(build, "2875769476") != 0))
        return "AirPlay 2 доступен на сборках Android 9: 5000000921 и 2875769476";
    const auto mode = run_argv_with_timeout({"/system/bin/getenforce"}, 2, 64);
    if (mode.exit_code != 0 || trim_ws_copy(mode.output) != "Permissive")
        return "AirPlay 2 недоступен при текущих настройках системы";
    return nullptr;
}

ShellResult receiver_command(const MediaReceiverSpec& receiver, const std::string& action) {
    const std::string script = std::string(receiver.root) + "/" +
        (is_airplay(receiver) ? action + ".sh" : receiver.control);
    if (!trusted_path(script.c_str(), false)) return ShellResult{};
    if (is_airplay(receiver))
        return run_argv_with_timeout({"/system/bin/sh", script}, action == "status" ? 4 : 22, 256);
    return run_argv_with_timeout({"/system/bin/sh", script, action}, action == "status" ? 4 : 22, 256);
}

bool read_file_exact(const std::string& path, std::string& out, size_t max_bytes) {
    FILE* f = ::fopen(path.c_str(), "rb");
    if (!f) return false;
    struct stat st {};
    if (::fstat(::fileno(f), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        static_cast<size_t>(st.st_size) > max_bytes) {
        ::fclose(f);
        return false;
    }
    out.resize(static_cast<size_t>(st.st_size));
    size_t off = 0;
    while (off < out.size()) {
        size_t n = ::fread(&out[off], 1, out.size() - off, f);
        if (n == 0) break;
        off += n;
    }
    ::fclose(f);
    if (off != out.size()) return false;
    return true;
}

bool write_file_mode_atomic(const std::string& path, const std::string& content, mode_t mode) {
    const std::string tmp = path + ".tmp." + std::to_string(static_cast<long>(::getpid()));
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return false;
    ::fchmod(fd, mode);
    size_t off = 0;
    bool ok = true;
    while (off < content.size()) {
        ssize_t n = ::write(fd, content.data() + off, content.size() - off);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            ok = false;
            break;
        }
        off += static_cast<size_t>(n);
    }
    if (ok && ::fsync(fd) != 0) ok = false;
    if (::close(fd) != 0) ok = false;
    if (!ok || ::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

void write_tmp_resolv_conf_from_android_props() {
    std::vector<std::string> dns;
    const char* props[] = {"net.dns1", "net.dns2", "net.dns3", "net.dns4"};
    for (const char* p : props) {
        char val[PROP_VALUE_MAX] {};
        if (__system_property_get(p, val) > 0) {
            dns.emplace_back(val);
        }
    }
    const std::string want = build_resolv_conf_content(dns);
    std::string cur;
    if (read_file_exact("/tmp/resolv.conf", cur, 4096) && cur == want) {
        ::chmod("/tmp/resolv.conf", 0644);
        return;
    }
    write_file_mode_atomic("/tmp/resolv.conf", want, 0644);
}

void prepare_spotify_runtime(const MediaReceiverSpec& receiver, bool restart_if_patched_running) {
    if (is_airplay(receiver) || !trusted_path(receiver.root, true)) return;
    write_tmp_resolv_conf_from_android_props();

    const std::string root = receiver.root;
    const std::string bin_path = root + "/librespot";
    bool binary_patched = false;
    if (trusted_path(bin_path.c_str(), false)) {
        std::string bin;
        if (read_file_exact(bin_path, bin, 32ULL * 1024ULL * 1024ULL)) {
            bool mod = false;
            if (patch_librespot_resolv_path_bytes(bin, &mod) && mod) {
                if (write_file_mode_atomic(bin_path, bin, 0700)) {
                    binary_patched = true;
                    LOGI("Receivers", "Patched librespot DNS resolv path to /tmp/resolv.conf");
                }
            }
        }
    }

    const std::string ev_path = root + "/event.sh";
    const std::string want_ev = spotify_receiver_event_script();
    std::string cur_ev;
    if (!read_file_exact(ev_path, cur_ev, 32768) || cur_ev != want_ev) {
        write_file_mode_atomic(ev_path, want_ev, 0700);
    }

    const std::string ctl_path = root + "/control.sh";
    const std::string want_ctl = spotify_receiver_control_script();
    std::string cur_ctl;
    bool ctl_updated = false;
    if (!read_file_exact(ctl_path, cur_ctl, 32768) || cur_ctl != want_ctl) {
        ctl_updated = write_file_mode_atomic(ctl_path, want_ctl, 0700);
    }

    if (restart_if_patched_running && (binary_patched || ctl_updated)) {
        const auto st = receiver_command(receiver, "status");
        if (st.exit_code == 0 && trim_ws_copy(st.output) == "running") {
            LOGI("Receivers", "Restarting Spotify Connect after DNS/runtime fix");
            receiver_command(receiver, "stop");
            receiver_command(receiver, "start");
        }
    }
}

} // namespace

MediaReceiverManager::MediaReceiverManager(const std::atomic<bool>& shutdown) : shutdown_(shutdown) {
    sync_dns_and_runtime();
}

MediaReceiverManager::~MediaReceiverManager() {
    join();
}

void MediaReceiverManager::join() {
    std::thread j;
    {
        std::lock_guard<std::mutex> lock(mu_);
        j = std::move(job_);
    }
    if (j.joinable()) j.join();
}

const MediaReceiverSpec* MediaReceiverManager::find_spec(const std::string& id) const {
    for (const auto& receiver : kReceivers) {
        if (id == receiver.id) return &receiver;
    }
    return nullptr;
}

json::Value MediaReceiverManager::receiver_status_locked(const MediaReceiverSpec& receiver) const {
    auto value = json::Value::make_obj();
    const bool installed = trusted_receiver(receiver);
    value["installed"] = json::Value::make_bool(installed);
    const char* state = "missing";
    if (const char* unsupported = receiver_compatibility(receiver)) {
        state = "unsupported";
        value["message"] = json::Value::make_str(unsupported);
    } else if (installing_receiver_ == receiver.id) {
        state = "installing";
    } else {
        if (auto error = errors_.find(receiver.id); error != errors_.end())
            value["message"] = json::Value::make_str(error->second);
        if (installed) {
            state = "error";
            const auto status = receiver_command(receiver, "status");
            if (is_airplay(receiver)) {
                if (status.exit_code == 0) state = "running";
                else if (status.exit_code == 3) state = "stopped";
            } else if (status.exit_code == 0) {
                const auto response = trim_ws_copy(status.output);
                if (response == "running") state = "running";
                else if (response == "stopped") state = "stopped";
            }
        }
    }
    value["state"] = json::Value::make_str(state);
    return value;
}

const char* MediaReceiverManager::install_receiver(const MediaReceiverSpec& receiver) const {
    if (!trusted_path("/data/local/openstation", true) ||
        (mkdir(kReceiverDir, 0700) != 0 && errno != EEXIST) ||
        !trusted_path(kReceiverDir, true))
        return "Не удалось подготовить папку приёмников";
    HttpClientRequest request;
    request.url = std::string(kReceiverBaseUrl) + receiver.asset;
    request.timeout_ms = 120000;
    request.max_body_bytes = receiver.size + 1;
    request.abort_req = &shutdown_;
    auto response = http_perform(request);
    if (!response.ok || response.status_code != 200)
        return "Не удалось скачать приёмник с GitHub. Проверьте интернет на станции";
    if (response.truncated || response.body.size() != receiver.size)
        return "Пакет скачан не полностью. Повторите установку";
    unsigned char digest[32] {};
    if (mbedtls_sha256(reinterpret_cast<const unsigned char*>(response.body.data()),
                       response.body.size(), digest, 0) != 0)
        return "Не удалось проверить пакет приёмника";
    char hex[65] {};
    for (size_t i = 0; i < sizeof(digest); ++i)
        snprintf(hex + i * 2, 3, "%02x", static_cast<unsigned int>(digest[i]));
    if (strcmp(hex, receiver.sha256) != 0) return "Не совпала контрольная сумма пакета";
    if (shutdown_.load()) return "Установка прервана при выключении станции";
    std::string stage = std::string(kReceiverDir) + "/stage-XXXXXX";
    if (!mkdtemp(stage.data())) return "Не удалось создать временную папку";
    const std::string archive = stage + "/bundle.tar";
    const bool saved = write_text_file_atomic(archive.c_str(), response.body);
    response.body.clear();
    const char* error = nullptr;
    if (!saved) {
        error = "Не удалось сохранить пакет. Проверьте свободное место на станции";
    } else if (run_argv_with_timeout({"/system/bin/tar", "-xf", archive, "-C", stage}, 12).exit_code != 0) {
        error = "Не удалось распаковать приёмник";
    } else {
        unlink(archive.c_str());
        if (is_airplay(receiver)) {
            const auto result = run_argv_with_timeout(
                {"/system/bin/sh", stage + "/manage.sh", "install", "off", "off"}, 90);
            if (result.exit_code != 0) {
                LOGW("Receivers", "AirPlay installer returned %d", result.exit_code);
                error = "Не удалось установить AirPlay 2. Попробуйте перезапустить станцию";
            }
        } else {
            struct stat existing {};
            if (lstat(receiver.root, &existing) == 0 || rename(stage.c_str(), receiver.root) != 0) {
                error = "Не удалось сохранить Spotify Connect";
            } else {
                stage.clear();
            }
        }
        if (!error && !trusted_receiver(receiver))
            error = "Не удалось проверить установленный приёмник";
        if (!error && !is_airplay(receiver)) {
            prepare_spotify_runtime(receiver, false);
            if (receiver_command(receiver, "start").exit_code != 0)
                error = "Spotify Connect установлен, но не запустился. Нажмите «Включить»";
        }
    }
    std::error_code cleanup_error;
    if (!stage.empty()) std::filesystem::remove_all(stage, cleanup_error);
    return error;
}

void MediaReceiverManager::sync_dns_and_runtime() {
    write_tmp_resolv_conf_from_android_props();
    // Only patch/sync Spotify runtime once per process boot (and on install/start),
    // avoiding re-reading the ~19 MB librespot binary from flash every 5 seconds.
    MediaReceiverSpec to_sync {};
    bool need_sync = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!spotify_runtime_synced_ && installing_receiver_.empty() && busy_receiver_.empty()) {
            for (const auto& receiver : kReceivers) {
                if (!is_airplay(receiver) && trusted_receiver(receiver)) {
                    to_sync = receiver;
                    need_sync = true;
                    spotify_runtime_synced_ = true;
                    break;
                }
            }
        }
    }
    if (need_sync) {
        prepare_spotify_runtime(to_sync, true);
    }
}

json::Value MediaReceiverManager::get_all_status() {
    std::lock_guard<std::mutex> lock(mu_);
    auto out = json::Value::make_obj();
    for (const auto& receiver : kReceivers) out[receiver.id] = receiver_status_locked(receiver);
    return out;
}

HttpResponse MediaReceiverManager::handle_post(const HttpRequest& req, const std::function<void()>& on_spotify_started) {
    json::Value input;
    if (!json::Parser::parse(req.body, input) || !input.is_obj()) {
        return HttpResponse::json("{\"error\":\"invalid json\"}", 400);
    }
    const auto* id = input.get("receiver");
    const auto* op = input.get("action");
    const auto action = op ? op->as_str() : "";
    if (!id || (action != "install" && action != "start" && action != "stop")) {
        return HttpResponse::json("{\"error\":\"invalid receiver action\"}", 400);
    }
    if (action == "install") {
        const bool json_request = req.content_type == "application/json" ||
                                  req.content_type.rfind("application/json;", 0) == 0;
        const bool same_origin = req.origin.empty() || req.origin == "http://" + req.host ||
                                 req.origin == "https://" + req.host;
        if (!json_request || !same_origin) {
            return HttpResponse::json("{\"error\":\"Откройте веб-пульт станции напрямую\"}", 403);
        }
    }
    const MediaReceiverSpec* receiver = find_spec(id->as_str());
    if (!receiver) return HttpResponse::json("{\"error\":\"unknown receiver\"}", 404);

    MediaReceiverSpec spec_copy {};
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!installing_receiver_.empty() || !busy_receiver_.empty()) {
            return HttpResponse::json("{\"error\":\"Дождитесь завершения операции приёмника\"}", 409);
        }
        if (const char* unsupported = receiver_compatibility(*receiver)) {
            auto value = json::Value::make_obj();
            value["error"] = json::Value::make_str(unsupported);
            return HttpResponse::json(value.dump(-1), 409);
        }
        if (action == "install") {
            if (trusted_receiver(*receiver))
                return HttpResponse::json(receiver_status_locked(*receiver).dump(-1));
            if (job_.joinable()) job_.join();
            errors_.erase(receiver->id);
            installing_receiver_ = receiver->id;
            const MediaReceiverSpec spec = *receiver;
            job_ = std::thread([this, spec] {
                const char* error = install_receiver(spec);
                std::lock_guard<std::mutex> done(mu_);
                if (error) errors_[spec.id] = error;
                else if (!is_airplay(spec)) spotify_runtime_synced_ = true;
                installing_receiver_.clear();
            });
            return HttpResponse::json(receiver_status_locked(*receiver).dump(-1), 202);
        }
        if (!trusted_receiver(*receiver)) {
            return HttpResponse::json("{\"error\":\"Сначала установите приёмник\"}", 404);
        }
        errors_.erase(receiver->id);
        busy_receiver_ = receiver->id;
        spec_copy = *receiver;
    }

    // Run potentially blocking shell/file work without holding mu_
    if (!is_airplay(spec_copy) && action == "start") {
        prepare_spotify_runtime(spec_copy, false);
    }
    const auto result = receiver_command(spec_copy, action);

    json::Value value;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        busy_receiver_.clear();
        if (!is_airplay(spec_copy) && action == "start") spotify_runtime_synced_ = true;
        value = receiver_status_locked(spec_copy);
        const auto* state = value.get("state");
        changed = state && state->as_str() == (action == "start" ? "running" : "stopped");
        value["ok"] = json::Value::make_bool(changed);
        if (!changed) value["error"] = json::Value::make_str(
            result.timed_out ? "Приёмник не ответил вовремя" : "Не удалось переключить приёмник");
    }
    if (changed && action == "start" && !is_airplay(spec_copy) && on_spotify_started) {
        on_spotify_started();
    }
    return HttpResponse::json(value.dump(-1), changed ? 200 : 500);
}

} // namespace openstation
