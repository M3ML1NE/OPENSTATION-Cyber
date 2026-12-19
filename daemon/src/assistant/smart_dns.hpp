#pragma once
#include <arpa/inet.h>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace openstation {

struct DnsServerSpec {
    const char* host;
    const char* ping_target;
    const char* label;
    bool is_smart_dns;
    const char* doh_url;
    std::array<const char*, 4> resolver_ips;
};

inline const std::vector<DnsServerSpec>& known_dns_servers() {
    static const std::vector<DnsServerSpec> kServers = {
        {
            "free.pereval.top",
            "153.80.200.170",
            "Перевал Smart DNS",
            true,
            "https://free.pereval.top/dns-query",
            {"153.80.200.170", nullptr, nullptr, nullptr},
        },
        {
            "dns.malw.link",
            "179.254.166.171",
            "Malw DNS",
            true,
            nullptr,
            {"179.254.166.171", "164.5.224.81", nullptr, nullptr},
        },
        {
            "xbox-dns.ru",
            "111.88.96.56",
            "Xbox DNS",
            true,
            "https://xbox-dns.ru/dns-query",
            {"111.88.96.56", "111.88.96.57", "111.88.96.54", "111.88.96.55"},
        },
        {
            "dns.geohide.ru",
            "5.175.161.3",
            "GeoHide DNS",
            true,
            "https://dns.geohide.ru/dns-query",
            {"5.175.161.3", "193.233.112.67", "37.221.93.141", "45.131.64.204"},
        },
        {
            "dns.comss.one",
            "dns.comss.one",
            "Comss DNS",
            true,
            "https://dns.comss.one/dns-query",
            {"45.8.146.108", "45.8.146.110", "91.107.124.176", nullptr},
        },
        {
            "one.one.one.one",
            "1.1.1.1",
            "Cloudflare",
            false,
            "https://cloudflare-dns.com/dns-query",
            {"1.1.1.1", "1.0.0.1", nullptr, nullptr},
        },
        {
            "dns.google",
            "8.8.8.8",
            "Google",
            false,
            "https://dns.google/dns-query",
            {"8.8.8.8", "8.8.4.4", nullptr, nullptr},
        },
        {
            "dns.quad9.net",
            "9.9.9.9",
            "Quad9",
            false,
            "https://dns.quad9.net/dns-query",
            {"9.9.9.9", "149.112.112.112", nullptr, nullptr},
        },
    };
    return kServers;
}

inline std::vector<unsigned char> build_dns_a_question(const std::string& domain) {
    std::vector<unsigned char> q;
    size_t pos = 0;
    while (pos <= domain.size()) {
        size_t dot = domain.find('.', pos);
        if (dot == std::string::npos) dot = domain.size();
        size_t label_len = dot - pos;
        if (label_len == 0 || label_len > 63) return {};
        q.push_back(static_cast<unsigned char>(label_len));
        for (size_t i = pos; i < dot; ++i) q.push_back(static_cast<unsigned char>(domain[i]));
        if (dot == domain.size()) break;
        pos = dot + 1;
    }
    q.push_back(0);
    q.push_back(0); q.push_back(1); // QTYPE = A
    q.push_back(0); q.push_back(1); // QCLASS = IN
    return q;
}

inline std::vector<unsigned char> build_dns_query_packet(uint16_t id, const std::vector<unsigned char>& question) {
    std::vector<unsigned char> packet = {
        static_cast<unsigned char>(id >> 8),
        static_cast<unsigned char>(id & 0xff),
        1, 0, // standard query, recursion desired
        0, 1, // QDCOUNT = 1
        0, 0, 0, 0, 0, 0
    };
    packet.insert(packet.end(), question.begin(), question.end());
    return packet;
}

inline std::string base64url_encode_nopad(const unsigned char* data, size_t len) {
    static const char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTbl[(v >> 18) & 0x3f]);
        out.push_back(kTbl[(v >> 12) & 0x3f]);
        if (i + 1 < len) out.push_back(kTbl[(v >> 6) & 0x3f]);
        if (i + 2 < len) out.push_back(kTbl[v & 0x3f]);
    }
    return out;
}

// Only accept A records from a successful reply to our exact question.
inline std::vector<std::string> parse_smart_dns_reply(const unsigned char* p, size_t n,
                                                      uint16_t id, const std::vector<unsigned char>& question) {
    std::vector<std::string> out;
    if (n < 12 || p[0] != (id >> 8) || p[1] != (id & 255) ||
        (p[2] & 0x80) == 0 || (p[2] & 0x78) != 0 || (p[2] & 0x02) != 0 ||
        (p[3] & 0x0f) != 0 || p[4] != 0 || p[5] != 1 || n < 12 + question.size()) return out;
    for (size_t i = 0; i < question.size(); ++i) if (p[12 + i] != question[i]) return out;
    size_t off = 12 + question.size();
    const unsigned count = (static_cast<unsigned>(p[6]) << 8) | p[7];
    for (unsigned i = 0; i < count; ++i) {
        if (off >= n) return {};
        if ((p[off] & 0xc0) == 0xc0) { if (off + 2 > n) return {}; off += 2; }
        else {
            bool jumped = false;
            while (off < n && p[off]) {
                if ((p[off] & 0xc0) == 0xc0) {
                    if (off + 2 > n) return {};
                    off += 2;
                    jumped = true;
                    break;
                }
                if ((p[off] & 0xc0) || p[off] > 63 || off + 1 + p[off] > n) return {};
                off += 1 + p[off];
            }
            if (!jumped) {
                if (off >= n) return {};
                ++off;
            }
        }
        if (off + 10 > n) return {};
        const unsigned type = (p[off] << 8) | p[off + 1];
        const unsigned cls = (p[off + 2] << 8) | p[off + 3];
        const unsigned len = (p[off + 8] << 8) | p[off + 9];
        off += 10;
        if (off + len > n) return {};
        if (type == 1 && cls == 1 && len == 4 && p[off] != 0 && p[off] != 10 && p[off] != 127 &&
            p[off] < 224 && !(p[off] == 169 && p[off+1] == 254) &&
            !(p[off] == 172 && p[off+1] >= 16 && p[off+1] <= 31) &&
            !(p[off] == 192 && p[off+1] == 168)) {
            char addr[INET_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET, p + off, addr, sizeof(addr))) out.emplace_back(addr);
        }
        off += len;
    }
    return out;
}

struct DnsProbeResult {
    std::string host;
    std::string label;
    bool is_smart_dns = false;
    int ping_ms = -1;
    int tls_ms = -1;
    bool gemini_ok = false;
    std::string working_ip;
    std::string error;
};

inline int effective_dns_latency_ms(const DnsProbeResult& r) {
    if (r.ping_ms >= 0) return r.ping_ms;
    if (r.tls_ms >= 0) return r.tls_ms;
    return 999999;
}

inline size_t pick_best_dns_index(const std::vector<DnsProbeResult>& results, bool require_gemini = true) {
    size_t best = results.size();
    for (size_t i = 0; i < results.size(); ++i) {
        const auto& r = results[i];
        if (require_gemini && !r.gemini_ok) continue;
        if (!require_gemini && !r.gemini_ok && (!r.is_smart_dns || r.ping_ms < 0)) continue;
        if (best == results.size()) {
            best = i;
            continue;
        }
        const auto& b = results[best];
        if (r.gemini_ok != b.gemini_ok) {
            if (r.gemini_ok) best = i;
            continue;
        }
        int r_lat = effective_dns_latency_ms(r);
        int b_lat = effective_dns_latency_ms(b);
        if (r_lat < b_lat) {
            best = i;
        } else if (r_lat == b_lat) {
            if (r.tls_ms >= 0 && (b.tls_ms < 0 || r.tls_ms < b.tls_ms)) best = i;
        }
    }
    return best;
}

} // namespace openstation
