#include "assistant/omniroute_client.hpp"
#include "net/http_client.hpp"
#include "utils/base64.hpp"
#include "utils/logger.hpp"

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/pk.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <mutex>

namespace openstation {

namespace {

std::string strip_trailing_slash(std::string url) {
    while (!url.empty() && url.back() == '/') url.pop_back();
    return url;
}

bool is_local_tts_host(const std::string& host) {
    if (host.empty() || host == "127.0.0.1" || host == "localhost" ||
        host.rfind("192.168.", 0) == 0 || host.rfind("10.", 0) == 0) {
        return true;
    }
    if (host.rfind("172.", 0) == 0) {
        int second = std::atoi(host.c_str() + 4);
        if (second >= 16 && second <= 31) return true;
    }
    return false;
}

bool has_mtls_certs() {
    return ::access("/data/local/openstation/tts_mtls/ca.crt", R_OK) == 0 &&
           ::access("/data/local/openstation/tts_mtls/client.crt", R_OK) == 0 &&
           ::access("/data/local/openstation/tts_mtls/client.key", R_OK) == 0;
}

int wyoming_bio_send(void* ctx, const unsigned char* buf, size_t len) {
    int fd = *static_cast<int*>(ctx);
    ssize_t n = ::send(fd, buf, len, MSG_NOSIGNAL);
    if (n < 0) {
        if (errno == EINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    return static_cast<int>(n);
}

int wyoming_bio_recv(void* ctx, unsigned char* buf, size_t len) {
    int fd = *static_cast<int*>(ctx);
    ssize_t n = ::recv(fd, buf, len, 0);
    if (n < 0) {
        if (errno == EINTR) return MBEDTLS_ERR_SSL_WANT_READ;
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    return static_cast<int>(n);
}

bool ssl_send_all(mbedtls_ssl_context* ssl, const void* buf, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(buf);
    size_t sent = 0;
    while (sent < len) {
        int r = mbedtls_ssl_write(ssl, p + sent, len - sent);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r <= 0) return false;
        sent += static_cast<size_t>(r);
    }
    return true;
}

bool ssl_recv_exact(mbedtls_ssl_context* ssl, uint8_t* dst, size_t n) {
    size_t got = 0;
    while (got < n) {
        int r = mbedtls_ssl_read(ssl, dst + got, n - got);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r <= 0) return false;
        got += static_cast<size_t>(r);
    }
    return true;
}

bool ssl_recv_line(mbedtls_ssl_context* ssl, std::string& out) {
    out.clear();
    uint8_t c = 0;
    while (out.size() < 65536) {
        int r = mbedtls_ssl_read(ssl, &c, 1);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (r <= 0) return false;
        if (c == '\n') return true;
        if (c != '\r') out.push_back(static_cast<char>(c));
    }
    return false;
}

bool send_all_fd(int fd, const void* buf, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(buf);
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool recv_exact_fd(int fd, uint8_t* dst, size_t n) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = ::recv(fd, dst + got, n - got, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        got += static_cast<size_t>(r);
    }
    return true;
}

bool recv_line_fd(int fd, std::string& out) {
    out.clear();
    char c = 0;
    while (out.size() < 65536) {
        ssize_t r = ::recv(fd, &c, 1, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        if (c == '\n') return true;
        if (c != '\r') out.push_back(c);
    }
    return false;
}

std::vector<int16_t> wyoming_tcp_synthesize(const std::string& host, int port,
                                            const std::string& voice,
                                            const std::string& text,
                                            int* out_rate, int timeout_ms) {
    std::vector<int16_t> out;
    if (host.empty() || port <= 0) {
        LOGE("OmniTTS", "Wyoming TCP host/port not configured (%s:%d)", host.c_str(), port);
        return out;
    }

    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    std::string port_str = std::to_string(port);
    int gai = ::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res);
    if (gai != 0 || !res) {
        LOGE("OmniTTS", "getaddrinfo(%s:%d) failed: %s", host.c_str(), port, gai_strerror(gai));
        return out;
    }

    int fd = -1;
    struct timeval tv {};
    tv.tv_sec = std::max(1, timeout_ms / 1000);
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    for (struct addrinfo* p = res; p; p = p->ai_next) {
        fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        int nodelay = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        if (::connect(fd, p->ai_addr, p->ai_addrlen) == 0) break;
        ::close(fd);
        fd = -1;
    }
    ::freeaddrinfo(res);

    if (fd < 0) {
        LOGE("OmniTTS", "Wyoming TCP connect(%s:%d) failed: %s", host.c_str(), port, strerror(errno));
        return out;
    }

    const bool use_mtls = !is_local_tts_host(host) && has_mtls_certs();
    mbedtls_ssl_context ssl{};
    mbedtls_ssl_config conf{};
    mbedtls_ctr_drbg_context drbg{};
    mbedtls_entropy_context entropy{};
    mbedtls_x509_crt cacert{};
    mbedtls_x509_crt clicert{};
    mbedtls_pk_context pkey{};
    bool tls_init = false;
    auto cleanup_tls = [&]() {
        if (tls_init) {
            mbedtls_ssl_close_notify(&ssl);
            mbedtls_ssl_free(&ssl);
            mbedtls_ssl_config_free(&conf);
            mbedtls_pk_free(&pkey);
            mbedtls_x509_crt_free(&clicert);
            mbedtls_x509_crt_free(&cacert);
            mbedtls_ctr_drbg_free(&drbg);
            mbedtls_entropy_free(&entropy);
            tls_init = false;
        }
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    };

    if (use_mtls) {
        static std::once_flag psa_once;
        std::call_once(psa_once, []() { psa_crypto_init(); });
        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&conf);
        mbedtls_ctr_drbg_init(&drbg);
        mbedtls_entropy_init(&entropy);
        mbedtls_x509_crt_init(&cacert);
        mbedtls_x509_crt_init(&clicert);
        mbedtls_pk_init(&pkey);
        tls_init = true;

        auto mbed_err_s = [](int rc) {
            char buf[128] = {};
            mbedtls_strerror(rc, buf, sizeof(buf));
            return std::string(buf);
        };
        const char* pers = "openstation_tts_mtls";
        int rc = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                                       reinterpret_cast<const unsigned char*>(pers), strlen(pers));
        if (rc == 0) rc = mbedtls_x509_crt_parse_file(&cacert, "/data/local/openstation/tts_mtls/ca.crt");
        if (rc == 0) rc = mbedtls_x509_crt_parse_file(&clicert, "/data/local/openstation/tts_mtls/client.crt");
        if (rc == 0) rc = mbedtls_pk_parse_keyfile(&pkey, "/data/local/openstation/tts_mtls/client.key",
                                                   nullptr, mbedtls_ctr_drbg_random, &drbg);
        if (rc == 0) rc = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT,
                                                      MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
        if (rc == 0) {
            mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
            mbedtls_ssl_conf_ca_chain(&conf, &cacert, nullptr);
            rc = mbedtls_ssl_conf_own_cert(&conf, &clicert, &pkey);
        }
        if (rc == 0) {
            mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
            rc = mbedtls_ssl_setup(&ssl, &conf);
        }
        if (rc == 0) rc = mbedtls_ssl_set_hostname(&ssl, host.c_str());
        if (rc != 0) {
            LOGE("OmniTTS", "mTLS setup failed (%s:%d): %s (%d)", host.c_str(), port, mbed_err_s(rc).c_str(), rc);
            cleanup_tls();
            return out;
        }
        mbedtls_ssl_set_bio(&ssl, &fd, &wyoming_bio_send, &wyoming_bio_recv, nullptr);
        auto hs_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(3000, timeout_ms));
        while (true) {
            rc = mbedtls_ssl_handshake(&ssl);
            if (rc == 0) break;
            if ((rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) &&
                std::chrono::steady_clock::now() < hs_deadline) {
                continue;
            }
            uint32_t vf = mbedtls_ssl_get_verify_result(&ssl);
            char vb[160] = {};
            if (vf != 0) mbedtls_x509_crt_verify_info(vb, sizeof(vb), "", vf);
            LOGE("OmniTTS", "mTLS handshake failed (%s:%d): %s (%d) %s",
                 host.c_str(), port, mbed_err_s(rc).c_str(), rc, vb);
            cleanup_tls();
            return out;
        }
    }

    using json::Value;
    Value data = Value::make_obj();
    data["text"] = Value::make_str(text);
    if (!voice.empty()) {
        Value v = Value::make_obj();
        v["name"] = Value::make_str(voice);
        data["voice"] = std::move(v);
    }
    std::string data_str = data.dump(-1);
    Value hdr = Value::make_obj();
    hdr["type"] = Value::make_str("synthesize");
    hdr["data_length"] = Value::make_int(static_cast<int64_t>(data_str.size()));
    std::string packet = hdr.dump(-1) + "\n" + data_str;

    bool sent_ok = use_mtls ? ssl_send_all(&ssl, packet.data(), packet.size())
                            : send_all_fd(fd, packet.data(), packet.size());
    if (!sent_ok) {
        LOGE("OmniTTS", "Wyoming %s send failed: %s", use_mtls ? "mTLS" : "TCP", strerror(errno));
        cleanup_tls();
        return out;
    }

    int rate = 22050;
    int width = 2;
    int channels = 1;
    std::string line;
    while (use_mtls ? ssl_recv_line(&ssl, line) : recv_line_fd(fd, line)) {
        if (line.empty()) continue;
        Value ev_hdr;
        if (!json::Parser::parse(line, ev_hdr) || !ev_hdr.is_obj()) continue;

        std::string type;
        if (const Value* t = ev_hdr.get("type"); t && t->is_str()) type = t->as_str();
        size_t data_len = 0;
        if (const Value* dl = ev_hdr.get("data_length")) {
            data_len = static_cast<size_t>(std::max<int64_t>(0, dl->as_i64()));
        }
        size_t payload_len = 0;
        if (const Value* pl = ev_hdr.get("payload_length")) {
            payload_len = static_cast<size_t>(std::max<int64_t>(0, pl->as_i64()));
        }
        if (data_len >= 1048576 || payload_len >= 16777216) {
            LOGE("OmniTTS", "Wyoming event too large: data=%zu payload=%zu", data_len, payload_len);
            break;
        }

        Value ev_data = Value::make_obj();
        if (const Value* d = ev_hdr.get("data"); d && d->is_obj()) ev_data = *d;
        if (data_len > 0) {
            std::string dstr(data_len, '\0');
            bool ok_d = use_mtls ? ssl_recv_exact(&ssl, reinterpret_cast<uint8_t*>(&dstr[0]), data_len)
                                 : recv_exact_fd(fd, reinterpret_cast<uint8_t*>(&dstr[0]), data_len);
            if (!ok_d) break;
            Value parsed;
            if (json::Parser::parse(dstr, parsed) && parsed.is_obj()) ev_data = std::move(parsed);
        }

        std::vector<uint8_t> payload;
        if (payload_len > 0) {
            payload.resize(payload_len);
            bool ok_p = use_mtls ? ssl_recv_exact(&ssl, payload.data(), payload_len)
                                 : recv_exact_fd(fd, payload.data(), payload_len);
            if (!ok_p) break;
        }

        if (type == "audio-start") {
            if (const Value* r = ev_data.get("rate"); r && r->as_i64() > 0) rate = static_cast<int>(r->as_i64());
            if (const Value* w = ev_data.get("width"); w && w->as_i64() > 0) width = static_cast<int>(w->as_i64());
            if (const Value* ch = ev_data.get("channels"); ch && ch->as_i64() > 0) channels = static_cast<int>(ch->as_i64());
            if (out_rate) *out_rate = rate;
        } else if (type == "audio-chunk") {
            if (const Value* r = ev_data.get("rate"); r && r->as_i64() > 0) {
                rate = static_cast<int>(r->as_i64());
                if (out_rate) *out_rate = rate;
            }
            if (const Value* w = ev_data.get("width"); w && w->as_i64() > 0) width = static_cast<int>(w->as_i64());
            if (const Value* ch = ev_data.get("channels"); ch && ch->as_i64() > 0) channels = static_cast<int>(ch->as_i64());

            if (width == 2 && channels >= 1) {
                const size_t frame_bytes = static_cast<size_t>(2 * channels);
                const size_t n_frames = payload.size() / frame_bytes;
                out.reserve(out.size() + n_frames);
                for (size_t i = 0; i < n_frames; ++i) {
                    int32_t acc = 0;
                    for (int c = 0; c < channels; ++c) {
                        const size_t off = i * frame_bytes + static_cast<size_t>(c) * 2;
                        int16_t s = static_cast<int16_t>(static_cast<uint16_t>(payload[off]) |
                                                         (static_cast<uint16_t>(payload[off + 1]) << 8));
                        acc += s;
                    }
                    out.push_back(static_cast<int16_t>(acc / channels));
                }
            }
        } else if (type == "audio-stop") {
            break;
        } else if (type == "error") {
            std::string msg = ev_data.get("text") ? ev_data.get("text")->as_str() : "wyoming error";
            LOGE("OmniTTS", "Wyoming server error: %s", msg.c_str());
            break;
        }
    }

    cleanup_tls();
    if (out_rate) *out_rate = rate;
    double sum = 0;
    for (auto v : out) sum += double(v) * v;
    LOGI("OmniTTS", "Wyoming %s(%s:%d, voice=%s) synth %zu frames @ %d Hz rms=%.0f",
         use_mtls ? "mTLS" : "TCP",
         host.c_str(), port, voice.c_str(), out.size(), rate,
         std::sqrt(sum / std::max<size_t>(1, out.size())));
    return out;
}

json::Value build_tools_json() {
    using json::Value;
    auto make_tool = [](const char* name, const char* desc, Value props) {
        Value p = Value::make_obj();
        p["type"] = Value::make_str("object");
        p["properties"] = std::move(props);
        Value f = Value::make_obj();
        f["name"] = Value::make_str(name);
        f["description"] = Value::make_str(desc);
        f["parameters"] = std::move(p);
        Value t = Value::make_obj();
        t["type"] = Value::make_str("function");
        t["function"] = std::move(f);
        return t;
    };
    auto str_prop = [](const char* desc) {
        Value p = Value::make_obj();
        p["type"] = Value::make_str("string");
        p["description"] = Value::make_str(desc);
        return p;
    };
    Value tools = Value::make_arr();
    {
        Value pp = Value::make_obj();
        pp["city"] = str_prop("City (default Mytishchi)");
        tools.push(make_tool("get_weather", "Current weather now", std::move(pp)));
    }
    {
        Value pp = Value::make_obj();
        pp["query"] = str_prop("Search query");
        tools.push(make_tool("web_search", "Web search", std::move(pp)));
    }
    {
        Value pp = Value::make_obj();
        pp["url"] = str_prop("Page URL");
        tools.push(make_tool("fetch_url", "Fetch page text", std::move(pp)));
    }
    {
        Value pp = Value::make_obj();
        Value lvl = Value::make_obj();
        lvl["type"] = Value::make_str("integer");
        lvl["description"] = Value::make_str("Volume 0..100");
        pp["level"] = std::move(lvl);
        tools.push(make_tool("set_volume", "Set speaker volume", std::move(pp)));
    }
    {
        Value pp = Value::make_obj();
        pp["action"] = str_prop("set | cancel | list");
        Value secs = Value::make_obj();
        secs["type"] = Value::make_str("integer");
        secs["description"] = Value::make_str("Seconds (for set)");
        pp["seconds"] = std::move(secs);
        pp["label"] = str_prop("Timer label");
        tools.push(make_tool("manage_timer", "Timers", std::move(pp)));
    }
    {
        Value pp = Value::make_obj();
        pp["action"] = str_prop("set | cancel | list | stop");
        pp["time"] = str_prop("Время будильника в формате ЧЧ:ММ (например '07:30', '08:00', '19:45')");
        pp["days"] = str_prop("Дни повтора (опционально: 'будни', 'выходные', 'каждый день' или пусто для однократного)");
        pp["label"] = str_prop("Название будильника");
        tools.push(make_tool("manage_alarm", "Управление будильниками: установка на время ЧЧ:ММ ('разбуди в 8:00', 'будильник на 7 утра'), список, отмена, отключение звонка. Для будильников вызывать ТОЛЬКО этот инструмент!", std::move(pp)));
    }
    {
        Value pp = Value::make_obj();
        pp["action"] = str_prop("play_my_wave | play_query | play_liked | play | pause | play_pause | stop | next | prev | like | dislike | open");
        pp["query"] = str_prop("Название песни, трека или исполнителя (для play_query)");
        tools.push(make_tool("music_control", "Включение и управление музыкой (Яндекс Музыка / плеер). КАТЕГОРИЧЕСКИ ЗАПРЕЩЕНО вызывать для будильников, таймеров или часов!", std::move(pp)));
    }
    {
        Value pp = Value::make_obj();
        pp["text"] = str_prop("Text for LED screen");
        tools.push(make_tool("show_screen_banner", "Show text on LED matrix", std::move(pp)));
    }
    {
        Value pp = Value::make_obj();
        pp["action"] = str_prop("discoverable | disable");
        tools.push(make_tool("bluetooth_control", "Speaker bluetooth", std::move(pp)));
    }
    {
        Value pp = Value::make_obj();
        pp["domain"] = str_prop("Optional domain: light | switch | fan | cover | climate | vacuum | media_player | scene | script | sensor | binary_sensor");
        pp["search"] = str_prop("Optional Russian or English substring to match entity_id or friendly_name");
        tools.push(make_tool("ha_list_entities", "List Home Assistant smart-home entities and their current states (lights, switches, sensors, climate, scenes)", std::move(pp)));
    }
    {
        Value pp = Value::make_obj();
        pp["domain"] = str_prop("Entity domain, e.g. light, switch, climate, cover, script, scene, homeassistant");
        pp["service"] = str_prop("Service name, e.g. turn_on, turn_off, toggle, set_temperature, open_cover, close_cover");
        pp["entity_id"] = str_prop("Target Home Assistant entity_id (from ha_list_entities)");
        pp["data"] = str_prop("Optional JSON object string of extra parameters, e.g. {\"brightness_pct\":50}");
        tools.push(make_tool("ha_call_service", "Control any smart-home device or scene in Home Assistant", std::move(pp)));
    }
    {
        Value pp = Value::make_obj();
        pp["action"] = str_prop("play_ambient | play_radio | stop");
        pp["preset"] = str_prop("rain | white_noise | pink_noise | brown_noise | ocean | record | europa_plus | relax_fm | monte_carlo | jazz | lofi");
        pp["url"] = str_prop("Optional custom HTTP/HTTPS radio stream URL");
        Value sm = Value::make_obj();
        sm["type"] = Value::make_str("integer");
        sm["description"] = Value::make_str("Optional sleep timer in minutes (1..480) to stop playback automatically");
        pp["sleep_minutes"] = std::move(sm);
        tools.push(make_tool("radio_ambient_control", "Play offline ambient sleep sounds (rain, white/pink/brown noise, ocean) or internet radio stations (Record, Europa Plus, Relax FM, Monte Carlo, Jazz, Lo-Fi) with optional sleep timer, or stop playback", std::move(pp)));
    }
    return tools;
}

std::string wav_base64_16k(const std::vector<int16_t>& pcm) {
    // Peak-normalize quiet microphone recordings (matching quasar-bridge VOICE_ONE_CALL)
    std::vector<int16_t> norm = pcm;
    int32_t max_abs = 0;
    for (int16_t s : norm) {
        int32_t a = s < 0 ? -static_cast<int32_t>(s) : static_cast<int32_t>(s);
        if (a > max_abs) max_abs = a;
    }
    if (max_abs > 150 && max_abs < 24000) {
        float scale = std::min(6.0f, 24000.0f / static_cast<float>(max_abs));
        for (int16_t& s : norm) {
            int32_t v = static_cast<int32_t>(std::lround(static_cast<float>(s) * scale));
            s = static_cast<int16_t>(std::clamp(v, -32768, 32767));
        }
    }

    const uint32_t n_samples = static_cast<uint32_t>(norm.size());
    const uint32_t data_len = n_samples * 2;
    const uint32_t riff_len = 36 + data_len;
    std::string w;
    w.reserve(44 + data_len);
    w += "RIFF";
    w.append(reinterpret_cast<const char*>(&riff_len), 4);
    w += "WAVEfmt ";
    const uint32_t fmt_len = 16, fmt = 1, ch = 1, rate = 16000, byte_rate = 32000;
    const uint16_t align = 2, bits = 16;
    w.append(reinterpret_cast<const char*>(&fmt_len), 4);
    w.append(reinterpret_cast<const char*>(&fmt), 2);
    w.append(reinterpret_cast<const char*>(&ch), 2);
    w.append(reinterpret_cast<const char*>(&rate), 4);
    w.append(reinterpret_cast<const char*>(&byte_rate), 4);
    w.append(reinterpret_cast<const char*>(&align), 2);
    w.append(reinterpret_cast<const char*>(&bits), 2);
    w += "data";
    w.append(reinterpret_cast<const char*>(&data_len), 4);
    w.append(reinterpret_cast<const char*>(norm.data()), data_len);
    return b64::encode_str(w);
}

} // namespace

OmniReply omniroute_chat(const std::string& base_url, const std::string& model,
                         const std::string& system_prompt,
                         const std::vector<int16_t>& pcm16k,
                         const std::string& user_text,
                         const json::Value& prior_msgs,
                         int max_tokens, int timeout_ms,
                         const std::string& api_key) {
    using json::Value;
    OmniReply rep;
    Value msgs = Value::make_arr();
    Value sys = Value::make_obj();
    sys["role"] = Value::make_str("system");
    sys["content"] = Value::make_str(system_prompt);
    msgs.push(std::move(sys));
    bool have_user = false;
    Value user = Value::make_obj();
    user["role"] = Value::make_str("user");
    if (!pcm16k.empty()) {
        Value content = Value::make_arr();
        Value ta = Value::make_obj();
        ta["type"] = Value::make_str("input_audio");
        Value ia = Value::make_obj();
        ia["data"] = Value::make_str(wav_base64_16k(pcm16k));
        ia["format"] = Value::make_str("wav");
        ta["input_audio"] = std::move(ia);
        content.push(std::move(ta));
        user["content"] = std::move(content);
        have_user = true;
    } else if (!user_text.empty()) {
        user["content"] = Value::make_str(user_text);
        have_user = true;
    }
    if (have_user) msgs.push(std::move(user));
    if (prior_msgs.is_arr()) {
        for (const auto& m : prior_msgs.arr_val) msgs.push(m);
    }
    Value body = Value::make_obj();
    body["model"] = Value::make_str(model);
    body["messages"] = std::move(msgs);
    body["tools"] = build_tools_json();
    body["temperature"] = Value::make_num(0.7);
    body["max_tokens"] = Value::make_int(max_tokens);
    {
        Value reasoning = Value::make_obj();
        reasoning["enabled"] = Value::make_bool(false);
        body["reasoning"] = std::move(reasoning);
    }
    HttpClientRequest req;
    req.method = "POST";
    req.url = strip_trailing_slash(base_url) + "/chat/completions";
    req.headers["Content-Type"] = "application/json";
    req.headers["User-Agent"] = "Mozilla/5.0 (X11; Linux x86_64) curl/8.5.0";
    if (!api_key.empty()) req.headers["Authorization"] = "Bearer " + api_key;
    req.body = body.dump(-1);
    req.timeout_ms = timeout_ms;
    req.max_body_bytes = 8 * 1024 * 1024;
    req.verify_tls = false;
    HttpClientResponse res = http_perform(req);
    if (!res.ok || res.status_code != 200) {
        rep.error = "omniroute HTTP " + std::to_string(res.status_code) + ": " + (res.error.empty() ? res.body.substr(0, 300) : res.error);
        return rep;
    }
    Value j;
    if (!json::Parser::parse(res.body, j) || !j.is_obj()) {
        rep.error = "omniroute: bad JSON";
        return rep;
    }
    const Value* choices = j.get("choices");
    if (!choices || choices->arr_val.empty()) {
        rep.error = "omniroute: no choices";
        return rep;
    }
    Value msg = choices->arr_val[0].get("message") ? *choices->arr_val[0].get("message") : Value::make_obj();
    if (const Value* c = msg.get("content"); c && c->is_str()) rep.text = c->as_str();
    if (const Value* tc = msg.get("tool_calls"); tc && tc->is_arr()) {
        for (const auto& call : tc->arr_val) {
            OmniToolCall t;
            if (const Value* f = call.get("function"); f && f->is_obj()) {
                if (const Value* n = f->get("name"); n && n->is_str()) t.name = n->as_str();
                if (const Value* a = f->get("arguments"); a && a->is_str()) t.args_json = a->as_str();
            }
            if (!t.name.empty()) rep.tool_calls.push_back(std::move(t));
        }
    }
    rep.ok = true;
    return rep;
}

json::Value omniroute_list_models(const std::string& base_url, const std::string& api_key, int timeout_ms) {
    using json::Value;
    HttpClientRequest req;
    req.method = "GET";
    req.url = strip_trailing_slash(base_url) + "/models";
    req.headers["User-Agent"] = "Mozilla/5.0 (X11; Linux x86_64) curl/8.5.0";
    if (!api_key.empty()) req.headers["Authorization"] = "Bearer " + api_key;
    req.timeout_ms = timeout_ms;
    req.max_body_bytes = 4 * 1024 * 1024;
    req.verify_tls = false;
    HttpClientResponse res = http_perform(req);
    Value out = Value::make_arr();
    if (!res.ok || res.status_code != 200) return out;
    Value j;
    if (!json::Parser::parse(res.body, j) || !j.is_obj()) return out;
    if (const Value* d = j.get("data"); d && d->is_arr()) {
        for (const auto& m : d->arr_val) {
            if (const Value* id = m.get("id"); id && id->is_str()) {
                Value e = Value::make_obj();
                e["id"] = Value::make_str(id->as_str());
                out.push(std::move(e));
            }
        }
    }
    return out;
}

bool read_line_fd(int fd, std::string& out, int timeout_ms) {
    out.clear();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        char c;
        ssize_t n = ::read(fd, &c, 1);
        if (n == 1) {
            if (c == 10) return true;
            out.push_back(c);
            continue;
        }
        if (n == 0) return !out.empty();
        usleep(2000);
    }
    return !out.empty();
}

// ===== TTS: Persistent Piper Server =====

struct PiperServer {
    pid_t pid = -1;
    int in_fd = -1;
    int out_fd = -1;
    std::mutex mu;
    uint64_t req_id = 0;

    bool ensure_started() {
        if (pid > 0 && kill(pid, 0) == 0) return true;
        stop();
        int in_pipe[2];
        int out_pipe[2];
        if (pipe(in_pipe) < 0 || pipe(out_pipe) < 0) {
            LOGE("OmniTTS", "pipe() failed: %s", strerror(errno));
            return false;
        }

        pid_t p = fork();
        if (p == 0) {
            // Child process
            dup2(in_pipe[0], STDIN_FILENO);
            dup2(out_pipe[1], STDOUT_FILENO);
            close(in_pipe[0]); close(in_pipe[1]);
            close(out_pipe[0]); close(out_pipe[1]);
            for (int fd = 3; fd < 1024; ++fd) {
                ::close(fd);
            }
            chdir("/data/local/openstation/piper");
            setenv("LD_LIBRARY_PATH", "/data/local/openstation/lib:/data/local/openstation/piper", 1);
            execl("./piper-bin", "./piper-bin", "--model", "alena_piper_ep119.onnx", "--json-input", (char*)0);
            _exit(1);
        }
        close(in_pipe[0]);
        close(out_pipe[1]);
        pid = p;
        in_fd = in_pipe[1];
        out_fd = out_pipe[0];
        LOGI("OmniTTS", "Started persistent piper server (pid=%d)", pid);
        return true;
    }

    void stop() {
        if (pid > 0) {
            kill(pid, SIGTERM);
            close(in_fd);
            close(out_fd);
            pid = -1;
            in_fd = -1;
            out_fd = -1;
        }
    }
};

static PiperServer g_piper;

std::vector<int16_t> wyoming_tts_synthesize(const std::string& host, int port,
                                            const std::string& voice,
                                            const std::string& text,
                                            int* out_rate, int timeout_ms) {
    std::vector<int16_t> out;
    if (out_rate) *out_rate = 22050;
    if (text.empty()) return out;

    const bool has_local_piper = (::access("/data/local/openstation/piper/piper-bin", X_OK) == 0);
    if (!is_local_tts_host(host)) {
        out = wyoming_tcp_synthesize(host, port, voice, text, out_rate, timeout_ms);
        if (!out.empty() || !has_local_piper) {
            return out;
        }
        LOGW("OmniTTS", "Remote TTS %s:%d failed, falling back to local piper", host.c_str(), port);
        if (out_rate) *out_rate = 22050;
    } else if (!has_local_piper) {
        return wyoming_tcp_synthesize(host, port, voice, text, out_rate, timeout_ms);
    }

    std::lock_guard<std::mutex> lk(g_piper.mu);
    if (!g_piper.ensure_started()) {
        LOGE("OmniTTS", "Failed to start piper server");
        return out;
    }

    uint64_t id = ++g_piper.req_id;
    std::string out_path = "/data/local/tmp/tts_" + std::to_string(id) + ".wav";
    unlink(out_path.c_str());

    using json::Value;
    Value req_obj = Value::make_obj();
    req_obj["text"] = Value::make_str(text);
    req_obj["output_file"] = Value::make_str(out_path);
    std::string req = req_obj.dump(-1);
    req.push_back(10);

    if (write(g_piper.in_fd, req.data(), req.size()) != (ssize_t)req.size()) {
        LOGE("OmniTTS", "Write to piper failed: %s", strerror(errno));
        g_piper.stop();
        return out;
    }

    // Read response line (piper outputs the path to stdout when done, after any startup/log lines)
    std::string resp_line;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(35000);
    bool got_file = false;
    while (std::chrono::steady_clock::now() < deadline) {
        int rem_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          deadline - std::chrono::steady_clock::now()).count());
        if (rem_ms <= 0 || !read_line_fd(g_piper.out_fd, resp_line, rem_ms)) {
            break;
        }
        if (resp_line.find(out_path) != std::string::npos || ::access(out_path.c_str(), R_OK) == 0) {
            got_file = true;
            break;
        }
    }
    if (!got_file && ::access(out_path.c_str(), R_OK) != 0) {
        LOGE("OmniTTS", "Piper timeout waiting for %s (last stdout: %s)", out_path.c_str(), resp_line.c_str());
        g_piper.stop();
        return out;
    }

    // Read the WAV file
    FILE* wf = ::fopen(out_path.c_str(), "rb");
    if (!wf) {
        LOGE("OmniTTS", "Piper output file %s not found", out_path.c_str());
        return out;
    }
    unsigned char hdr[44];
    if (::fread(hdr, 1, 44, wf) == 44) {
        uint32_t sr = 0;
        ::memcpy(&sr, hdr + 24, 4);
        if (out_rate) *out_rate = (int)sr;
        unsigned char b2[2];
        while (::fread(b2, 1, 2, wf) == 2) {
            int16_t v;
            ::memcpy(&v, b2, 2);
            out.push_back(v);
        }
    }
    ::fclose(wf);
    unlink(out_path.c_str());

    double sum = 0;
    for (auto v : out) sum += double(v) * v;
    LOGI("OmniTTS", "Piper synth %zu frames @ %d Hz rms=%.0f", out.size(), out_rate ? *out_rate : 0, std::sqrt(sum / std::max<size_t>(1, out.size())));
    return out;
}

} // namespace openstation
