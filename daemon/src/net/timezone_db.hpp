#pragma once

#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <fstream>
#include <mutex>
#include <string>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

namespace openstation {

inline uint32_t timezone_be32(const unsigned char* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

// Android's tzdata index consists of 52-byte entries beginning with a 40-byte name.
inline bool timezone_in_db(const std::string& zone, const std::string& path) {
    if (zone.empty() || zone.size() >= 40) return false;
    for (char c : zone) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '/' || c == '_' || c == '-' || c == '+')) return false;
    }
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const auto file_size = in.tellg();
    if (file_size < 24 || file_size > 16 * 1024 * 1024) return false;
    in.seekg(0);
    unsigned char header[24]{};
    if (!in.read(reinterpret_cast<char*>(header), sizeof(header)) || std::memcmp(header, "tzdata", 6) != 0) return false;
    const uint32_t index = timezone_be32(header + 12);
    const uint32_t data = timezone_be32(header + 16);
    if (index < 24 || data < index || data > static_cast<uint64_t>(file_size) || (data - index) % 52 != 0) return false;
    in.seekg(index);
    for (uint32_t pos = index; pos < data; pos += 52) {
        char entry[52]{};
        if (!in.read(entry, sizeof(entry))) return false;
        size_t len = 0;
        while (len < 40 && entry[len] != '\0') ++len;
        if (len == zone.size() && std::memcmp(entry, zone.data(), len) == 0) return true;
    }
    return false;
}

inline int64_t timezone_be64(const unsigned char* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | uint64_t(p[i]);
    return static_cast<int64_t>(v);
}

inline std::string active_tzdata_path() {
    const char* update = "/data/misc/zoneinfo/current/tzdata";
    std::ifstream updated(update, std::ios::binary);
    return updated ? std::string(update) : std::string("/system/usr/share/zoneinfo/tzdata");
}

// Reads the UTC offset (in seconds, e.g. +18000 for UTC+5) active at at_unix_sec directly from
// Android's tzdata TZif blob without mutating process-global TZ.
inline bool tzdata_zone_offset_sec(const std::string& zone, const std::string& path,
                                   int64_t at_unix_sec, int32_t& out_offset_sec) {
    out_offset_sec = 0;
    if (zone.empty() || zone.size() >= 40) return false;
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const auto file_size = static_cast<int64_t>(in.tellg());
    if (file_size < 24 || file_size > 16 * 1024 * 1024) return false;
    in.seekg(0);
    unsigned char header[24]{};
    if (!in.read(reinterpret_cast<char*>(header), sizeof(header)) || std::memcmp(header, "tzdata", 6) != 0) return false;
    const uint32_t index = timezone_be32(header + 12);
    const uint32_t data = timezone_be32(header + 16);
    if (index < 24 || data < index || data > static_cast<uint64_t>(file_size) || (data - index) % 52 != 0) return false;

    uint32_t entry_off = 0, entry_len = 0;
    bool found = false;
    in.seekg(index);
    for (uint32_t pos = index; pos < data; pos += 52) {
        unsigned char entry[52]{};
        if (!in.read(reinterpret_cast<char*>(entry), sizeof(entry))) return false;
        size_t len = 0;
        while (len < 40 && entry[len] != '\0') ++len;
        if (len == zone.size() && std::memcmp(entry, zone.data(), len) == 0) {
            entry_off = timezone_be32(entry + 40);
            entry_len = timezone_be32(entry + 44);
            found = true;
            break;
        }
    }
    if (!found || entry_len < 44 || entry_len > 262144) return false;
    if (static_cast<uint64_t>(data) + entry_off + entry_len > static_cast<uint64_t>(file_size)) return false;

    std::string blob(entry_len, '\0');
    in.seekg(static_cast<std::streamoff>(static_cast<uint64_t>(data) + entry_off));
    if (!in.read(&blob[0], entry_len)) return false;
    const unsigned char* b = reinterpret_cast<const unsigned char*>(blob.data());
    if (std::memcmp(b, "TZif", 4) != 0) return false;

    auto parse_block = [&](size_t off, bool is64, size_t& next_off, bool& ok_out) -> int32_t {
        ok_out = false;
        if (off + 44 > entry_len || std::memcmp(b + off, "TZif", 4) != 0) return 0;
        const uint32_t isutcnt = timezone_be32(b + off + 20);
        const uint32_t isstdcnt = timezone_be32(b + off + 24);
        const uint32_t leapcnt = timezone_be32(b + off + 28);
        const uint32_t timecnt = timezone_be32(b + off + 32);
        const uint32_t typecnt = timezone_be32(b + off + 36);
        const uint32_t charcnt = timezone_be32(b + off + 40);
        if (typecnt == 0 || typecnt > 256 || timecnt > 4096 || leapcnt > 4096 || charcnt > 16384 ||
            isstdcnt > 256 || isutcnt > 256) return 0;
        const size_t t_size = is64 ? 8u : 4u;
        const size_t l_size = is64 ? 12u : 8u;
        const size_t times_off = off + 44;
        const size_t types_idx_off = times_off + timecnt * t_size;
        const size_t ttinfo_off = types_idx_off + timecnt;
        const size_t end_off = ttinfo_off + typecnt * 6u + charcnt + leapcnt * l_size + isstdcnt + isutcnt;
        if (end_off > entry_len) return 0;
        next_off = end_off;

        uint8_t chosen = 0;
        for (uint32_t i = 0; i < timecnt; ++i) {
            const int64_t t = is64 ? timezone_be64(b + times_off + i * 8u)
                                   : static_cast<int32_t>(timezone_be32(b + times_off + i * 4u));
            if (t <= at_unix_sec) {
                chosen = b[types_idx_off + i];
            } else {
                break;
            }
        }
        if (chosen >= typecnt) return 0;
        ok_out = true;
        return static_cast<int32_t>(timezone_be32(b + ttinfo_off + chosen * 6u));
    };

    size_t v2_off = 0;
    bool ok1 = false;
    int32_t off1 = parse_block(0, false, v2_off, ok1);
    if (!ok1) return false;
    const unsigned char ver = b[4];
    if (ver == '2' || ver == '3' || ver == '4') {
        size_t ignored = 0;
        bool ok2 = false;
        int32_t off2 = parse_block(v2_off, true, ignored, ok2);
        if (ok2) {
            out_offset_sec = off2;
            return true;
        }
    }
    out_offset_sec = off1;
    return true;
}

// Kazakhstan unified all regions to permanent UTC+5 on 2024-03-01.
// Android 9 ships frozen 2018 tzdata where Asia/Almaty and Asia/Qostanay still report UTC+6 (+06).
// When the active OS tzdata reports the stale +06 offset, remap to POSIX Etc/GMT-5 (UTC+5).
inline std::string canonical_system_timezone_for_db(const std::string& zone, const std::string& db_path,
                                                    int64_t at_unix_sec) {
    if (zone == "Asia/Almaty" || zone == "Asia/Qostanay") {
        int32_t cur_off = 0;
        if (at_unix_sec >= 1709233200LL && tzdata_zone_offset_sec(zone, db_path, at_unix_sec, cur_off) &&
            cur_off == 21600 && timezone_in_db("Etc/GMT-5", db_path)) {
            return "Etc/GMT-5";
        }
    }
    return zone;
}

inline std::string canonical_system_timezone(const std::string& zone, int64_t at_unix_sec = 0) {
    if (at_unix_sec <= 0) at_unix_sec = static_cast<int64_t>(std::time(nullptr));
    return canonical_system_timezone_for_db(zone, active_tzdata_path(), at_unix_sec);
}

inline bool timezone_available(const std::string& zone) {
    // Android uses the downloaded database if it exists, otherwise the system copy.
    return timezone_in_db(zone, active_tzdata_path());
}

// Re-sync libc localtime_r() with Android's persist.sys.timezone property whenever it changes.
inline void refresh_process_timezone(bool force = false) {
#ifdef __ANDROID__
    static std::mutex mu;
    static std::string last_tz;
    char prop[PROP_VALUE_MAX]{};
    __system_property_get("persist.sys.timezone", prop);
    const std::string cur(prop);
    std::lock_guard<std::mutex> lk(mu);
    if (force || (!cur.empty() && cur != last_tz)) {
        if (!cur.empty() && std::getenv("TZ") != nullptr) {
            setenv("TZ", cur.c_str(), 1);
        }
        tzset();
        if (!cur.empty()) last_tz = cur;
    }
#else
    (void)force;
#endif
}

} // namespace openstation
