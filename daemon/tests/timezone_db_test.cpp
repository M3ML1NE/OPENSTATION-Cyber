#include "net/timezone_db.hpp"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include <unistd.h>

namespace {

void write_be32(std::vector<unsigned char>& buf, size_t off, uint32_t val) {
    buf[off + 0] = static_cast<unsigned char>((val >> 24) & 0xFFu);
    buf[off + 1] = static_cast<unsigned char>((val >> 16) & 0xFFu);
    buf[off + 2] = static_cast<unsigned char>((val >> 8) & 0xFFu);
    buf[off + 3] = static_cast<unsigned char>(val & 0xFFu);
}

std::string write_synthetic_tzdata(const std::vector<std::string>& zones) {
    const char* base = (::access("/tmp", W_OK | X_OK) == 0) ? "/tmp" : "/data/local/tmp";
    std::string tmpl = std::string(base) + "/openstation_tzdata_test_XXXXXX";
    int fd = ::mkstemp(&tmpl[0]);
    assert(fd >= 0);
    ::close(fd);

    const uint32_t index_off = 24u;
    const uint32_t data_off = index_off + static_cast<uint32_t>(zones.size() * 52u);
    std::vector<unsigned char> blob(data_off, 0u);
    std::memcpy(blob.data(), "tzdata2025a\0", 12);
    write_be32(blob, 12, index_off);
    write_be32(blob, 16, data_off);
    write_be32(blob, 20, data_off);
    for (size_t i = 0; i < zones.size(); ++i) {
        assert(zones[i].size() < 40);
        std::memcpy(blob.data() + index_off + i * 52u, zones[i].data(), zones[i].size());
    }

    std::ofstream out(tmpl, std::ios::binary | std::ios::trunc);
    assert(out.is_open());
    out.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
    out.close();
    assert(out.good());
    return tmpl;
}

void run_common_checks(const char* db) {
    using openstation::timezone_in_db;
    assert(timezone_in_db("Europe/Moscow", db));
    assert(timezone_in_db("America/New_York", db));
    assert(!timezone_in_db("Europe/NotARealCity", db));
    assert(!timezone_in_db("Europe/Moscow;reboot", db));
    assert(!timezone_in_db("../Europe/Moscow", db));
    assert(!timezone_in_db("Europe/Moscow", "/does/not/exist"));
}

void run_stale_almaty_check() {
    const char* base = (::access("/tmp", W_OK | X_OK) == 0) ? "/tmp" : "/data/local/tmp";
    std::string tmpl = std::string(base) + "/openstation_tzdata_kz_XXXXXX";
    int fd = ::mkstemp(&tmpl[0]);
    assert(fd >= 0);
    ::close(fd);

    // Build a minimal TZif v1 blob with fixed UTC+6 offset (21600s) for Asia/Almaty and UTC+5 (18000s) for Etc/GMT-5.
    auto make_tzif_fixed = [](int32_t gmt_off) {
        std::vector<unsigned char> t(44 + 6 + 1, 0u);
        std::memcpy(t.data(), "TZif", 4);
        write_be32(t, 36, 1u); // typecnt = 1
        write_be32(t, 40, 1u); // charcnt = 1
        write_be32(t, 44, static_cast<uint32_t>(gmt_off));
        return t;
    };
    const auto almaty_blob = make_tzif_fixed(21600);
    const auto gmt5_blob = make_tzif_fixed(18000);
    const uint32_t index_off = 24u;
    const uint32_t data_off = index_off + 2u * 52u;
    std::vector<unsigned char> blob(data_off + almaty_blob.size() + gmt5_blob.size(), 0u);
    std::memcpy(blob.data(), "tzdata2018e\0", 12);
    write_be32(blob, 12, index_off);
    write_be32(blob, 16, data_off);
    write_be32(blob, 20, static_cast<uint32_t>(blob.size()));

    std::memcpy(blob.data() + index_off, "Asia/Almaty", 11);
    write_be32(blob, index_off + 40, 0u);
    write_be32(blob, index_off + 44, static_cast<uint32_t>(almaty_blob.size()));
    std::memcpy(blob.data() + index_off + 52, "Etc/GMT-5", 9);
    write_be32(blob, index_off + 52 + 40, static_cast<uint32_t>(almaty_blob.size()));
    write_be32(blob, index_off + 52 + 44, static_cast<uint32_t>(gmt5_blob.size()));
    std::memcpy(blob.data() + data_off, almaty_blob.data(), almaty_blob.size());
    std::memcpy(blob.data() + data_off + almaty_blob.size(), gmt5_blob.data(), gmt5_blob.size());

    std::ofstream out(tmpl, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
    out.close();

    assert(openstation::canonical_system_timezone_for_db("Asia/Almaty", tmpl, 1797647000LL) == "Etc/GMT-5");
    assert(openstation::canonical_system_timezone_for_db("Etc/GMT-5", tmpl, 1797647000LL) == "Etc/GMT-5");
    ::unlink(tmpl.c_str());
}

}  // namespace

int main() {
    const std::string synth_db = write_synthetic_tzdata({"America/New_York", "Europe/Moscow"});
    run_common_checks(synth_db.c_str());
    ::unlink(synth_db.c_str());
    run_stale_almaty_check();

    const char* android_db = "/system/usr/share/zoneinfo/tzdata";
    if (std::ifstream(android_db, std::ios::binary).good()) {
        run_common_checks(android_db);
        assert(openstation::canonical_system_timezone_for_db("Asia/Almaty", android_db, 1797647000LL) == "Etc/GMT-5");
        assert(openstation::canonical_system_timezone_for_db("Asia/Qostanay", android_db, 1797647000LL) == "Etc/GMT-5");
        assert(openstation::canonical_system_timezone_for_db("Europe/Moscow", android_db, 1797647000LL) == "Europe/Moscow");
    }
    return 0;
}
