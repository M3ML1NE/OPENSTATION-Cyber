#pragma once

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace openstation {

struct SntpTime {
    int64_t seconds = 0;
    long nanoseconds = 0;
};

inline uint32_t sntp_u32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

inline bool parse_sntp_reply(const uint8_t* reply, size_t size, const uint8_t* request_timestamp,
                             int64_t earliest, int64_t latest, SntpTime& out) {
    if (size < 48 || (reply[0] >> 6) == 3 || (reply[0] & 7) != 4 ||
        reply[1] == 0 || reply[1] > 15 || std::memcmp(reply + 24, request_timestamp, 8) != 0) return false;
    const uint32_t seconds = sntp_u32(reply + 40);
    const uint32_t fraction = sntp_u32(reply + 44);
    if (seconds == 0 && fraction == 0) return false;
    constexpr uint64_t offset = 2208988800ULL;
    const uint64_t ntp = seconds < offset ? uint64_t(seconds) + (1ULL << 32) : seconds;
    const int64_t unix_seconds = static_cast<int64_t>(ntp - offset);
    if (unix_seconds < earliest || unix_seconds >= latest) return false;
    out.seconds = unix_seconds;
    out.nanoseconds = static_cast<long>((uint64_t(fraction) * 1000000000ULL) >> 32);
    return true;
}

// Parses standard HTTP `Date` header (RFC 1123 GMT, e.g. "Fri, 18 Dec 2026 03:00:00 GMT")
// into UTC Unix epoch seconds. Pure civil-date conversion independent of host TZ or timegm().
inline bool parse_http_date_rfc1123(const std::string& hdr, int64_t earliest, int64_t latest, int64_t& out_sec) {
    auto comma = hdr.find(',');
    std::string s = (comma != std::string::npos) ? hdr.substr(comma + 1) : hdr;
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    s = s.substr(i);

    int day = 0, year = 0, hh = 0, mm = 0, ss = 0;
    char mon_s[8] = {};
    if (std::sscanf(s.c_str(), "%d %3s %d %d:%d:%d", &day, mon_s, &year, &hh, &mm, &ss) != 6) {
        return false;
    }
    if (day < 1 || day > 31 || year < 1970 || year > 2100 ||
        hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 60) {
        return false;
    }
    for (int k = 0; k < 3; ++k) {
        mon_s[k] = static_cast<char>(std::tolower(static_cast<unsigned char>(mon_s[k])));
    }
    static constexpr const char* kMonths[12] = {
        "jan", "feb", "mar", "apr", "may", "jun",
        "jul", "aug", "sep", "oct", "nov", "dec"
    };
    int month = 0;
    for (int m = 0; m < 12; ++m) {
        if (std::strcmp(mon_s, kMonths[m]) == 0) {
            month = m + 1;
            break;
        }
    }
    if (month == 0) return false;

    // Howard Hinnant civil-from-epoch algorithm (days since 1970-01-01).
    int y = year - (month <= 2 ? 1 : 0);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned m_adj = static_cast<unsigned>(month + (month > 2 ? -3 : 9));
    const unsigned doy = (153u * m_adj + 2u) / 5u + static_cast<unsigned>(day - 1);
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    const int64_t days = static_cast<int64_t>(era) * 146097LL + static_cast<int64_t>(doe) - 719468LL;
    const int64_t epoch = days * 86400LL + static_cast<int64_t>(hh) * 3600LL +
                          static_cast<int64_t>(mm) * 60LL + static_cast<int64_t>(ss);
    if (epoch < earliest || epoch >= latest) return false;
    out_sec = epoch;
    return true;
}

} // namespace openstation
