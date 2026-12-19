#include "assistant/proxy_selector.hpp"
#include "assistant/ca_roots_fallback.hpp"
#include "assistant/smart_dns.hpp"
#include "assistant/tls_ws_client.hpp"
#include "net/http_client.hpp"
#include "system/station_helpers.hpp"
#include "utils/logger.hpp"

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace openstation {
namespace {

constexpr const char* kGeminiHost = "generativelanguage.googleapis.com";
constexpr const char* kGeminiWsPathPrefix =
    "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent?key=";

std::mutex cache_mu;
std::string cache_host, cache_address;
std::chrono::steady_clock::time_point cache_until;
std::map<std::string, std::chrono::steady_clock::time_point> failed_ips;
std::map<std::string, int> failed_ip_strikes;
std::atomic<bool> g_proxy_preferred{false};

void mark_ip_failed(const std::string& ip, int base_ttl_sec = 180) {
    if (ip.empty()) return;
    std::lock_guard<std::mutex> lock(cache_mu);
    const auto now = std::chrono::steady_clock::now();
    const int strikes = std::min(failed_ip_strikes[ip] + 1, 6);
    failed_ip_strikes[ip] = strikes;
    const int ttl_sec = std::min(3600, std::max(base_ttl_sec, base_ttl_sec * (1 << (strikes - 1))));
    failed_ips[ip] = now + std::chrono::seconds(ttl_sec);
    if (cache_address == ip) {
        cache_address.clear();
        cache_host.clear();
    }
    for (auto it = failed_ips.begin(); it != failed_ips.end();) {
        if (it->second <= now) it = failed_ips.erase(it);
        else ++it;
    }
}

void clear_ip_failed(const std::string& ip) {
    if (ip.empty()) return;
    std::lock_guard<std::mutex> lock(cache_mu);
    failed_ips.erase(ip);
    failed_ip_strikes.erase(ip);
}

bool is_ip_recently_failed(const std::string& ip) {
    std::lock_guard<std::mutex> lock(cache_mu);
    auto it = failed_ips.find(ip);
    if (it == failed_ips.end()) return false;
    if (std::chrono::steady_clock::now() >= it->second) {
        failed_ips.erase(it);
        return false;
    }
    return true;
}

bool build_dns_sockaddr(const std::string& ip, int port, sockaddr_in& out) {
    out = {};
    out.sin_family = AF_INET;
    out.sin_port = htons(static_cast<uint16_t>(port));
    return inet_pton(AF_INET, ip.c_str(), &out.sin_addr) == 1;
}

int connect_ipv4_nonblock(const std::string& ip, int port, int timeout_ms) {
    sockaddr_in server{};
    if (!build_dns_sockaddr(ip, port, server)) return -1;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&server), sizeof(server));
    if (rc == 0) return fd;
    if (errno == EINPROGRESS) {
        pollfd pfd{fd, POLLOUT, 0};
        if (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLOUT)) {
            int err = 0;
            socklen_t elen = sizeof(err);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) == 0 && err == 0) {
                return fd;
            }
        }
    }
    ::close(fd);
    return -1;
}

struct DotBioCtx {
    int fd = -1;
    int timeout_ms = 2200;
};

int dot_bio_send(void* ctx, const unsigned char* buf, size_t len) {
    auto* c = static_cast<DotBioCtx*>(ctx);
    ssize_t n = ::send(c->fd, buf, len, MSG_NOSIGNAL);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    return static_cast<int>(n);
}

int dot_bio_recv_timeout(void* ctx, unsigned char* buf, size_t len, uint32_t timeout) {
    auto* c = static_cast<DotBioCtx*>(ctx);
    int tmo = timeout > 0 ? static_cast<int>(timeout) : c->timeout_ms;
    pollfd pfd{c->fd, POLLIN, 0};
    int pr = poll(&pfd, 1, tmo);
    if (pr == 0) return MBEDTLS_ERR_SSL_TIMEOUT;
    if (pr < 0) return (errno == EINTR) ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
    ssize_t n = ::recv(c->fd, buf, len, 0);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_READ;
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    return static_cast<int>(n);
}

int dot_bio_recv(void* ctx, unsigned char* buf, size_t len) {
    return dot_bio_recv_timeout(ctx, buf, len, static_cast<uint32_t>(static_cast<DotBioCtx*>(ctx)->timeout_ms));
}

std::vector<std::string> query_dns_dot(const std::string& server_ip,
                                       const std::string& sni_host,
                                       const std::vector<unsigned char>& packet,
                                       uint16_t id,
                                       const std::vector<unsigned char>& question,
                                       const std::string& ca_path,
                                       int timeout_ms = 2200) {
    if (packet.size() > 65000 || sni_host.empty()) return {};
    int fd = connect_ipv4_nonblock(server_ip, 853, timeout_ms);
    if (fd < 0) return {};

    static std::once_flag s_psa_once;
    std::call_once(s_psa_once, []() { psa_crypto_init(); });

    std::vector<std::string> answers;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt cacert;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context ent;
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    mbedtls_x509_crt_init(&cacert);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_entropy_init(&ent);

    DotBioCtx bio{fd, timeout_ms};
    const char* pers = "openstation_dot";
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent,
                              reinterpret_cast<const unsigned char*>(pers), strlen(pers)) == 0) {
        int certs_ok = 0;
        if (!ca_path.empty() && ::access(ca_path.c_str(), R_OK) == 0 &&
            mbedtls_x509_crt_parse_file(&cacert, ca_path.c_str()) >= 0) {
            certs_ok++;
        }
        if (mbedtls_x509_crt_parse(&cacert,
                                   reinterpret_cast<const unsigned char*>(kFallbackCaRootsPem),
                                   sizeof(kFallbackCaRootsPem)) >= 0) {
            certs_ok++;
        }
        if (certs_ok > 0 &&
            mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT,
                                        MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) == 0) {
            mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
            mbedtls_ssl_conf_ca_chain(&conf, &cacert, nullptr);
            mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
            mbedtls_ssl_conf_read_timeout(&conf, static_cast<uint32_t>(timeout_ms));
            if (mbedtls_ssl_setup(&ssl, &conf) == 0 &&
                mbedtls_ssl_set_hostname(&ssl, sni_host.c_str()) == 0) {
                mbedtls_ssl_set_bio(&ssl, &bio, dot_bio_send, dot_bio_recv, dot_bio_recv_timeout);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
                auto wait_dot_io = [&](int rc) -> bool {
                    const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         deadline - std::chrono::steady_clock::now())
                                         .count();
                    if (rem <= 0) return false;
                    struct pollfd pfd {fd, static_cast<short>(rc == MBEDTLS_ERR_SSL_WANT_WRITE ? POLLOUT : POLLIN), 0};
                    int pr = ::poll(&pfd, 1, static_cast<int>(rem));
                    return pr > 0 && !(pfd.revents & (POLLERR | POLLHUP | POLLNVAL));
                };
                int hrc = 0;
                while ((hrc = mbedtls_ssl_handshake(&ssl)) == MBEDTLS_ERR_SSL_WANT_READ ||
                       hrc == MBEDTLS_ERR_SSL_WANT_WRITE) {
                    if (!wait_dot_io(hrc)) break;
                }
                if (hrc == 0) {
                    std::vector<unsigned char> framed(2 + packet.size());
                    framed[0] = static_cast<unsigned char>(packet.size() >> 8);
                    framed[1] = static_cast<unsigned char>(packet.size() & 0xff);
                    std::copy(packet.begin(), packet.end(), framed.begin() + 2);
                    size_t sent = 0;
                    while (sent < framed.size()) {
                        int w = mbedtls_ssl_write(&ssl, framed.data() + sent, framed.size() - sent);
                        if (w > 0) {
                            sent += static_cast<size_t>(w);
                        } else if (w == MBEDTLS_ERR_SSL_WANT_READ || w == MBEDTLS_ERR_SSL_WANT_WRITE) {
                            if (!wait_dot_io(w)) break;
                        } else {
                            break;
                        }
                    }
                    if (sent == framed.size()) {
                        unsigned char buf[4098];
                        size_t got = 0;
                        while (got < sizeof(buf) && std::chrono::steady_clock::now() < deadline) {
                            int n = mbedtls_ssl_read(&ssl, buf + got, sizeof(buf) - got);
                            if (n > 0) {
                                got += static_cast<size_t>(n);
                                if (got >= 2) {
                                    uint16_t exp = static_cast<uint16_t>((buf[0] << 8) | buf[1]);
                                    if (exp > 4096) break;
                                    if (got >= static_cast<size_t>(2 + exp)) {
                                        answers = parse_smart_dns_reply(buf + 2, exp, id, question);
                                        break;
                                    }
                                }
                            } else if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) {
                                if (!wait_dot_io(n)) break;
                            } else {
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&conf);
    mbedtls_x509_crt_free(&cacert);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&ent);
    ::close(fd);
    return answers;
}

std::vector<std::string> query_dns_doh(const std::string& doh_url,
                                       const std::vector<unsigned char>& question,
                                       int timeout_ms = 2500) {
    if (doh_url.empty() || question.empty()) return {};
    const std::vector<unsigned char> pkt = build_dns_query_packet(0, question);
    const std::string b64 = base64url_encode_nopad(pkt.data(), pkt.size());
    HttpClientRequest req;
    req.method = "GET";
    req.url = doh_url + "?dns=" + b64;
    req.headers["Accept"] = "application/dns-message";
    req.timeout_ms = timeout_ms;
    req.max_redirects = 2;
    req.max_body_bytes = 16384;
    HttpClientResponse resp = http_perform(req);
    if (!resp.ok || resp.status_code != 200 || resp.body.empty()) return {};
    return parse_smart_dns_reply(reinterpret_cast<const unsigned char*>(resp.body.data()),
                                 resp.body.size(), 0, question);
}

std::vector<std::string> query_dns_udp(const std::string& server_ip,
                                       const std::vector<unsigned char>& packet,
                                       uint16_t id,
                                       const std::vector<unsigned char>& question,
                                       int timeout_ms = 900) {
    sockaddr_in server{};
    if (!build_dns_sockaddr(server_ip, 53, server)) return {};
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return {};
    std::vector<std::string> answers;
    if (connect(fd, reinterpret_cast<sockaddr*>(&server), sizeof(server)) == 0 &&
        send(fd, packet.data(), packet.size(), 0) == static_cast<ssize_t>(packet.size())) {
        pollfd pfd{fd, POLLIN, 0};
        if (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN)) {
            unsigned char buf[4096];
            ssize_t n = recv(fd, buf, sizeof(buf), 0);
            if (n > 0) answers = parse_smart_dns_reply(buf, static_cast<size_t>(n), id, question);
        }
    }
    ::close(fd);
    return answers;
}

std::vector<std::string> query_dns_tcp(const std::string& server_ip,
                                       const std::vector<unsigned char>& packet,
                                       uint16_t id,
                                       const std::vector<unsigned char>& question,
                                       int timeout_ms = 1100) {
    if (packet.size() > 65000) return {};
    int fd = connect_ipv4_nonblock(server_ip, 53, timeout_ms);
    if (fd < 0) return {};
    std::vector<std::string> answers;
    std::vector<unsigned char> framed(2 + packet.size());
    framed[0] = static_cast<unsigned char>(packet.size() >> 8);
    framed[1] = static_cast<unsigned char>(packet.size() & 0xff);
    std::copy(packet.begin(), packet.end(), framed.begin() + 2);
    size_t sent = 0;
    while (sent < framed.size()) {
        ssize_t n = send(fd, framed.data() + sent, framed.size() - sent, MSG_NOSIGNAL);
        if (n > 0) { sent += static_cast<size_t>(n); continue; }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            pollfd wp{fd, POLLOUT, 0};
            if (poll(&wp, 1, timeout_ms) > 0) continue;
        }
        break;
    }
    if (sent == framed.size()) {
        unsigned char buf[4098];
        size_t got = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (got < sizeof(buf)) {
            int rem = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count());
            if (rem <= 0) break;
            pollfd rp{fd, POLLIN, 0};
            if (poll(&rp, 1, rem) <= 0 || !(rp.revents & POLLIN)) break;
            ssize_t n = recv(fd, buf + got, sizeof(buf) - got, 0);
            if (n <= 0) break;
            got += static_cast<size_t>(n);
            if (got >= 2) {
                uint16_t exp = static_cast<uint16_t>((buf[0] << 8) | buf[1]);
                if (exp > 4096) break;
                if (got >= static_cast<size_t>(2 + exp)) {
                    answers = parse_smart_dns_reply(buf + 2, exp, id, question);
                    break;
                }
            }
        }
    }
    ::close(fd);
    return answers;
}

void append_unique_ip(std::vector<std::string>& dst, const std::string& ip) {
    if (ip.empty()) return;
    if (std::find(dst.begin(), dst.end(), ip) == dst.end()) {
        dst.push_back(ip);
    }
}

std::vector<std::string> resolve_host_ips(const char* hostname, size_t max_ips = 4) {
    std::vector<std::string> out;
    if (!hostname || !*hostname) return out;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* results = nullptr;
    if (getaddrinfo(hostname, "443", &hints, &results) != 0 || !results) return out;
    for (auto* p = results; p && out.size() < max_ips; p = p->ai_next) {
        char ip[INET_ADDRSTRLEN]{};
        const void* src = &reinterpret_cast<sockaddr_in*>(p->ai_addr)->sin_addr;
        if (inet_ntop(AF_INET, src, ip, sizeof(ip))) append_unique_ip(out, ip);
    }
    freeaddrinfo(results);
    return out;
}

std::vector<std::string> query_single_dns_server(const DnsServerSpec& spec,
                                                 const std::string& ca_path,
                                                 bool allow_system_resolve) {
    const std::vector<unsigned char> question = build_dns_a_question(kGeminiHost);
    const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
    const uint16_t id = static_cast<uint16_t>((ticks ^ static_cast<decltype(ticks)>(getpid())) | 1);
    const std::vector<unsigned char> pkt = build_dns_query_packet(id, question);

    std::vector<std::string> candidates;
    // Smart DNS resolver IPs often double as their SNI proxy entrypoint even when
    // one of the DNS-returned edge IPs is filtered on an ISP (e.g. Pereval 153.80.200.170).
    if (spec.is_smart_dns) {
        for (const char* ip : spec.resolver_ips) {
            if (ip && *ip) append_unique_ip(candidates, ip);
        }
    }

    std::vector<std::string> resolved_resolvers;
    for (const char* ip : spec.resolver_ips) {
        if (ip && *ip) append_unique_ip(resolved_resolvers, ip);
    }
    if (allow_system_resolve) {
        for (const auto& ip : resolve_host_ips(spec.host, 2)) {
            append_unique_ip(resolved_resolvers, ip);
        }
    }

    // Try encrypted DNS first (DoH / DoT) so ISP/router port-53 drops do not block discovery.
    std::vector<std::string> dns_answers;
    if (spec.doh_url && *spec.doh_url) {
        dns_answers = query_dns_doh(spec.doh_url, question, 2400);
    }
    for (size_t i = 0; i < resolved_resolvers.size() && dns_answers.empty() && i < 2; ++i) {
        dns_answers = query_dns_dot(resolved_resolvers[i], spec.host, pkt, id, question, ca_path, 2200);
    }
    if (dns_answers.empty() && !resolved_resolvers.empty()) {
        dns_answers = query_dns_udp(resolved_resolvers[0], pkt, id, question, 900);
    }
    if (dns_answers.empty() && !resolved_resolvers.empty()) {
        dns_answers = query_dns_tcp(resolved_resolvers[0], pkt, id, question, 1100);
    }
    for (const auto& ip : dns_answers) append_unique_ip(candidates, ip);
    return candidates;
}

std::vector<std::string> query_smart_dns(const std::string& ca_path) {
    const auto& specs = known_dns_servers();
    std::vector<const DnsServerSpec*> smart_specs;
    for (const auto& s : specs) {
        if (s.is_smart_dns) smart_specs.push_back(&s);
    }
    std::vector<std::vector<std::string>> per_spec(smart_specs.size());
    std::vector<std::thread> workers;
    for (size_t i = 0; i < smart_specs.size(); ++i) {
        workers.emplace_back([&, i]() {
            per_spec[i] = query_single_dns_server(*smart_specs[i], ca_path, true);
        });
    }
    for (auto& w : workers) w.join();

    std::vector<std::string> out;
    for (const auto& list : per_spec) {
        for (const auto& ip : list) append_unique_ip(out, ip);
    }
    return out;
}

int measure_ping_ms(const char* target) {
    if (!target || !*target) return -1;
    auto result = run_argv_with_timeout({"/system/bin/ping", "-c", "2", "-W", "1", target}, 4, 2048);
    if (result.timed_out || result.exit_code != 0) return -1;
    const auto pos = result.output.find(" = ");
    if (pos == std::string::npos) return -1;
    const char* p = result.output.c_str() + pos + 3;
    char* end = nullptr;
    (void)strtod(p, &end); // min/avg/max/mdev
    if (!end || *end != '/') return -1;
    double avg = strtod(end + 1, &end);
    if (avg < 0 || avg > 60000) return -1;
    return static_cast<int>(std::round(avg));
}

bool probe_gemini_endpoint(const std::string& ip_override,
                           const std::string& api_key,
                           const std::string& model,
                           const std::string& ca_path,
                           int& out_ms,
                           std::string& out_err) {
    out_ms = -1;
    out_err.clear();
    const auto t0 = std::chrono::steady_clock::now();
    TlsWsClient ws;
    std::string err;

    if (api_key.empty()) {
        bool ok = ws.connect(kGeminiHost, 443, "", ca_path, err, 2800, ip_override, true);
        if (ok) {
            out_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count());
            return true;
        }
        out_err = err;
        return false;
    }

    const std::string path = std::string(kGeminiWsPathPrefix) + api_key;
    if (!ws.connect(kGeminiHost, 443, path, ca_path, err, 3500, ip_override, false)) {
        out_err = err;
        return false;
    }
    std::string clean_model = model.empty() ? std::string("gemini-3.8-live") : model;
    if (clean_model.rfind("models/", 0) != 0) clean_model = "models/" + clean_model;
    const std::string setup = "{\"setup\":{\"model\":\"" + clean_model +
                              "\",\"generationConfig\":{\"responseModalities\":[\"AUDIO\"]}}}";
    if (!ws.send_text(setup)) {
        ws.close();
        out_err = "Failed to send Gemini setup";
        return false;
    }
    WsFrame fr;
    std::string rerr;
    WsRecvStatus st = ws.recv_frame(fr, 3800, rerr);
    ws.close();
    if (st == WsRecvStatus::Frame) {
        json::Value j;
        if (json::Parser::parse(fr.payload, j) && j.is_obj()) {
            if (const auto* eo = j.get("error"); eo && eo->is_obj()) {
                const auto* msgp = eo->get("message");
                out_err = (msgp && msgp->is_str()) ? msgp->as_str() : "Gemini API error";
                return false;
            }
        }
        out_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
        return true;
    }
    if (st == WsRecvStatus::Closed) {
        std::string reason = fr.payload.size() > 2 ? fr.payload.substr(2) : rerr;
        out_err = "code=" + std::to_string(fr.close_code) + (reason.empty() ? "" : (": " + reason));
        return false;
    }
    out_err = rerr.empty() ? "setupComplete timeout" : rerr;
    return false;
}

std::vector<std::pair<std::string, int>> probe_ranked_tls_candidates(const std::string& host,
                                                                     const std::string& ca_path,
                                                                     const std::string& exclude) {
    if (host.empty()) return {};
    unsigned char numeric[sizeof(in6_addr)];
    if (inet_pton(AF_INET, host.c_str(), numeric) == 1 ||
        inet_pton(AF_INET6, host.c_str(), numeric) == 1) {
        if (host == exclude) return {};
        return {{host, 0}};
    }

    std::vector<std::string> addresses;
    if (host == "smart-auto") {
        addresses = query_smart_dns(ca_path);
    } else {
        addresses = resolve_host_ips(host.c_str(), 8);
    }

    addresses.erase(std::remove_if(addresses.begin(), addresses.end(), [&](const std::string& ip) {
        return ip.empty() || ip == exclude || is_ip_recently_failed(ip);
    }), addresses.end());
    if (addresses.size() > 12) addresses.resize(12);
    if (addresses.empty()) return {};

    std::vector<long long> latency(addresses.size(), -1);
    std::vector<std::thread> threads;
    for (size_t i = 0; i < addresses.size(); ++i) {
        threads.emplace_back([&, i]() {
            const auto start = std::chrono::steady_clock::now();
            TlsWsClient probe;
            std::string error;
            if (probe.connect(kGeminiHost, 443, "", ca_path, error, 2600, addresses[i], true)) {
                latency[i] = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - start).count();
            }
        });
    }
    for (auto& t : threads) t.join();

    std::vector<std::pair<std::string, int>> ranked;
    for (size_t i = 0; i < addresses.size(); ++i) {
        if (latency[i] >= 0) {
            clear_ip_failed(addresses[i]);
            ranked.emplace_back(addresses[i], static_cast<int>(latency[i]));
        } else {
            mark_ip_failed(addresses[i], 300);
        }
    }
    std::sort(ranked.begin(), ranked.end(),
              [](const auto& a, const auto& b) { return a.second < b.second; });
    return ranked;
}

} // namespace

std::string cached_proxy_address(const std::string& host) {
    unsigned char numeric[sizeof(in6_addr)];
    if (inet_pton(AF_INET, host.c_str(), numeric) == 1 ||
        inet_pton(AF_INET6, host.c_str(), numeric) == 1) return host;
    std::lock_guard<std::mutex> lock(cache_mu);
    if (cache_host == host || (host == "smart-auto" && cache_host == "ai-pool.comss.one"))
        return cache_address;
    return {};
}

void invalidate_proxy_selection(const std::string& host) {
    std::string cached;
    {
        std::lock_guard<std::mutex> lock(cache_mu);
        if (cache_host == host && !cache_address.empty()) {
            cached = cache_address;
        }
    }
    if (!cached.empty()) {
        mark_ip_failed(cached, 180);
    }
}

void set_smart_auto_preferred_ip(const std::string& ip) {
    if (ip.empty()) return;
    std::lock_guard<std::mutex> lock(cache_mu);
    failed_ips.erase(ip);
    cache_host = "smart-auto";
    cache_address = ip;
    cache_until = std::chrono::steady_clock::now() + std::chrono::minutes(10);
}

bool is_proxy_route_preferred() {
    return g_proxy_preferred.load();
}

void set_proxy_route_preferred(bool preferred) {
    g_proxy_preferred.store(preferred);
}

std::string select_fast_proxy(const std::string& host, const std::string& ca_path,
                              bool force_refresh, const std::string& exclude) {
    if (host.empty()) return {};
    unsigned char numeric[sizeof(in6_addr)];
    if (inet_pton(AF_INET, host.c_str(), numeric) == 1 ||
        inet_pton(AF_INET6, host.c_str(), numeric) == 1) {
        return host == exclude ? "" : host;
    }
    {
        std::lock_guard<std::mutex> lock(cache_mu);
        if (!force_refresh && cache_host == host && !cache_address.empty() &&
            cache_address != exclude && std::chrono::steady_clock::now() < cache_until) {
            return cache_address;
        }
    }
    auto ranked = probe_ranked_tls_candidates(host, ca_path, exclude);
    if (ranked.empty()) return {};
    LOGI("ProxySelector", "Selected %s from %s (TLS %d ms)",
         ranked[0].first.c_str(), host.c_str(), ranked[0].second);
    {
        std::lock_guard<std::mutex> lock(cache_mu);
        cache_host = host;
        cache_address = ranked[0].first;
        cache_until = std::chrono::steady_clock::now() + std::chrono::minutes(5);
    }
    return ranked[0].first;
}

bool connect_best_proxy(TlsWsClient& client, const std::string& host,
                        const std::string& path, const std::string& ca_path,
                        std::string& error, int timeout_ms) {
    std::string cached;
    {
        std::lock_guard<std::mutex> lock(cache_mu);
        if (cache_host == host && !cache_address.empty() &&
            std::chrono::steady_clock::now() < cache_until) {
            cached = cache_address;
        }
    }
    if (!cached.empty() && !is_ip_recently_failed(cached)) {
        if (client.connect(kGeminiHost, 443, path, ca_path, error, timeout_ms, cached)) {
            return true;
        }
        mark_ip_failed(cached, 180);
        if (error == "aborted") return false;
    }

    auto ranked = probe_ranked_tls_candidates(host, ca_path, cached);
    if (ranked.empty()) {
        if (host == "smart-auto") {
            error = "Smart DNS (Pereval / Malw / Xbox / GeoHide / Comss) unreachable";
        } else if (error.empty()) {
            error = "No reachable proxy IP for " + host;
        }
        return false;
    }

    const size_t limit = std::min<size_t>(ranked.size(), 4);
    // For smart-auto when no verified cache exists yet and an API key is present,
    // verify WebSocket setupComplete in parallel before returning a geo-blocked IP
    // (e.g. a Smart DNS returning a direct edge IP that accepts TLS then closes 1007).
    if (host == "smart-auto" && limit > 1) {
        std::string api_key;
        const size_t kpos = path.find("key=");
        if (kpos != std::string::npos) {
            api_key = path.substr(kpos + 4);
            const size_t amp = api_key.find('&');
            if (amp != std::string::npos) api_key.resize(amp);
        }
        if (!api_key.empty()) {
            std::vector<int> verified_ms(limit, -1);
            std::vector<std::thread> vthreads;
            for (size_t i = 0; i < limit; ++i) {
                vthreads.emplace_back([&, i]() {
                    int ms = -1;
                    std::string verr;
                    if (probe_gemini_endpoint(ranked[i].first, api_key, "", ca_path, ms, verr)) {
                        verified_ms[i] = ms;
                    } else {
                        mark_ip_failed(ranked[i].first, 180);
                    }
                });
            }
            for (auto& vt : vthreads) vt.join();
            size_t best_v = limit;
            for (size_t i = 0; i < limit; ++i) {
                if (verified_ms[i] >= 0 && (best_v == limit || verified_ms[i] < verified_ms[best_v])) {
                    best_v = i;
                }
            }
            if (best_v < limit) {
                const std::string& ip = ranked[best_v].first;
                if (client.connect(kGeminiHost, 443, path, ca_path, error, timeout_ms, ip)) {
                    std::lock_guard<std::mutex> lock(cache_mu);
                    cache_host = host;
                    cache_address = ip;
                    cache_until = std::chrono::steady_clock::now() + std::chrono::minutes(10);
                    return true;
                }
                mark_ip_failed(ip, 180);
            }
        }
    }

    for (size_t i = 0; i < limit; ++i) {
        const std::string& ip = ranked[i].first;
        if (is_ip_recently_failed(ip)) continue;
        if (client.connect(kGeminiHost, 443, path, ca_path, error, timeout_ms, ip)) {
            std::lock_guard<std::mutex> lock(cache_mu);
            cache_host = host;
            cache_address = ip;
            cache_until = std::chrono::steady_clock::now() + std::chrono::minutes(5);
            return true;
        }
        mark_ip_failed(ip, 180);
        if (error == "aborted") return false;
    }
    return false;
}

std::vector<DnsProbeResult> probe_all_dns_for_gemini(const std::string& api_key,
                                                     const std::string& model,
                                                     const std::string& ca_path,
                                                     bool check_direct_too,
                                                     bool* direct_works_out) {
    ensure_sntp_time(1500);
    const auto& specs = known_dns_servers();
    std::vector<DnsProbeResult> results(specs.size());

    std::atomic<bool> direct_ok{false};
    std::thread direct_thread;
    if (check_direct_too) {
        direct_thread = std::thread([&]() {
            int ms = -1;
            std::string err;
            direct_ok.store(probe_gemini_endpoint("", api_key, model, ca_path, ms, err));
        });
    }

    // Deduplicate identical IP checks across DNS servers (e.g. multiple public DNS returning same RU Google IP).
    std::mutex shared_ip_mu;
    std::map<std::string, std::pair<bool, std::pair<int, std::string>>> shared_ip_cache;

    std::vector<std::thread> workers;
    for (size_t i = 0; i < specs.size(); ++i) {
        workers.emplace_back([&, i]() {
            const auto& spec = specs[i];
            DnsProbeResult res;
            res.host = spec.host;
            res.label = spec.label;
            res.is_smart_dns = spec.is_smart_dns;

            std::vector<std::string> candidates;
            std::thread ping_t([&]() {
                res.ping_ms = measure_ping_ms(spec.ping_target);
            });
            candidates = query_single_dns_server(spec, ca_path, false);
            ping_t.join();

            if (candidates.empty()) {
                res.error = "DNS query failed or returned 0 IPs";
                results[i] = std::move(res);
                return;
            }

            const size_t try_count = std::min<size_t>(candidates.size(), 4);
            for (size_t k = 0; k < try_count; ++k) {
                const std::string& ip = candidates[k];
                bool cached_hit = false;
                bool ok = false;
                int tls_ms = -1;
                std::string err;
                {
                    std::lock_guard<std::mutex> lk(shared_ip_mu);
                    auto it = shared_ip_cache.find(ip);
                    if (it != shared_ip_cache.end()) {
                        cached_hit = true;
                        ok = it->second.first;
                        tls_ms = it->second.second.first;
                        err = it->second.second.second;
                    }
                }
                if (!cached_hit) {
                    ok = probe_gemini_endpoint(ip, api_key, model, ca_path, tls_ms, err);
                    std::lock_guard<std::mutex> lk(shared_ip_mu);
                    shared_ip_cache[ip] = {ok, {tls_ms, err}};
                }
                if (ok) {
                    if (!res.gemini_ok || (tls_ms >= 0 && (res.tls_ms < 0 || tls_ms < res.tls_ms))) {
                        res.gemini_ok = true;
                        res.tls_ms = tls_ms;
                        res.working_ip = ip;
                        res.error.clear();
                    }
                    // For Smart DNS, keep checking remaining candidates only if first was slower;
                    // for regular DNS, stop as soon as one IP works.
                    if (!spec.is_smart_dns) break;
                } else if (res.error.empty() && !err.empty()) {
                    res.error = err;
                }
            }
            if (!res.gemini_ok && res.error.empty()) {
                res.error = "Gemini handshake failed";
            }
            results[i] = std::move(res);
        });
    }
    for (auto& w : workers) w.join();
    if (direct_thread.joinable()) direct_thread.join();

    if (direct_works_out) *direct_works_out = direct_ok.load();
    return results;
}

} // namespace openstation
