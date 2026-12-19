#include "ota/ota_health.hpp"

#include <cassert>
#include <string>

int main() {
    using namespace openstation;

    // 1. Daemon ready marker formatting & parsing (new + legacy)
    {
        const std::string m = format_daemon_ready_marker(4321, "1.6.56");
        assert(m == "4321 1.6.56\n");

        long pid = 0;
        std::string ver;
        assert(parse_daemon_ready_marker(m, pid, ver));
        assert(pid == 4321);
        assert(ver == "1.6.56");
        assert(ready_marker_matches_version(m, "1.6.56"));
        assert(ready_marker_matches_version(m, "v1.6.56"));
        assert(!ready_marker_matches_version(m, "1.6.55"));

        // Legacy "<pid>\n" marker without version
        assert(parse_daemon_ready_marker("987\n", pid, ver));
        assert(pid == 987);
        assert(ver.empty());
        assert(!ready_marker_matches_version("987\n", "1.6.56"));

        // Invalid markers
        assert(!parse_daemon_ready_marker("", pid, ver));
        assert(!parse_daemon_ready_marker("0 1.6.56", pid, ver));
        assert(!parse_daemon_ready_marker("-5 1.6.56", pid, ver));
        assert(!parse_daemon_ready_marker("abc 1.6.56", pid, ver));
        assert(!parse_daemon_ready_marker("123abc", pid, ver));
    }

    // 2. Post-OTA wizard guard against stale or partial/rolled-back daemon version
    {
        assert(should_show_post_ota_wizard("1.6.56", "1.6.56"));
        assert(should_show_post_ota_wizard("v1.6.56\r\n", "1.6.56"));
        assert(!should_show_post_ota_wizard("1.6.55", "1.6.32"));
        assert(!should_show_post_ota_wizard("1.6.55", "1.6.56"));
        assert(!should_show_post_ota_wizard("", "1.6.56"));
        assert(!should_show_post_ota_wizard("1.6.56", ""));
        assert(!should_show_post_ota_wizard("   \n", "1.6.56"));
    }

    // 3. Last OTA error parsing & UTF-8 safe truncation
    {
        assert(parse_last_ota_error("   \r\n\t  ").empty());
        assert(parse_last_ota_error("  Rollback to 1.6.32\n") == "Rollback to 1.6.32");

        // Multi-byte Russian UTF-8 string truncated safely without half-codepoint bytes
        std::string rus;
        for (int i = 0; i < 60; ++i) rus += "Ошибка обновления ";
        const std::string clipped = parse_last_ota_error(rus, 50);
        assert(clipped.size() <= 53); // <= 50 + "..."
        assert(clipped.substr(clipped.size() - 3) == "...");
        // Verify valid UTF-8 continuation invariant at cut point
        for (size_t i = 0; i + 3 < clipped.size();) {
            const unsigned char c = static_cast<unsigned char>(clipped[i]);
            if (c < 0x80) {
                i += 1;
            } else if ((c & 0xE0) == 0xC0) {
                assert(i + 1 + 3 < clipped.size());
                assert((static_cast<unsigned char>(clipped[i + 1]) & 0xC0) == 0x80);
                i += 2;
            } else {
                assert(false && "unexpected UTF-8 width in test string");
            }
        }
    }

    // A slow boot or a failed pm path call must not trigger self-heal.
    assert(!needs_boot_apk_repair(false, false, "", "aaa"));
    assert(!needs_boot_apk_repair(true, true, "", "aaa"));
    assert(!needs_boot_apk_repair(true, true, "aaa", "aaa"));
    assert(needs_boot_apk_repair(true, true, "bbb", "aaa"));
    assert(needs_boot_apk_repair(true, false, "", "aaa"));

    // 4. Component change detection helper
    {
        assert(!should_flag_ota_apk_component(true, "aaa", "", 1));
        assert(should_flag_ota_apk_component(true, "bbb", "bbb", 0));
        assert(!should_flag_ota_apk_component(false, "bbb", "bbb", 0));
        assert(should_flag_ota_apk_component(false, "aaa", "bbb", 0));
        assert(!should_flag_ota_apk_component(false, "", "bbb", 0));
        assert(should_flag_ota_apk_component(false, "", "bbb", 1));
    }

    return 0;
}
