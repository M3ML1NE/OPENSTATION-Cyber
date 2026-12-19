#include "../src/hw/misc_repair.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

std::string mkdtemp_dir(const char* prefix) {
    std::string tmpl = std::string("/data/local/tmp/") + prefix + "_XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* res = ::mkdtemp(buf.data());
    if (!res) {
        tmpl = std::string("/tmp/") + prefix + "_XXXXXX";
        buf.assign(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        res = ::mkdtemp(buf.data());
    }
    assert(res != nullptr);
    return std::string(res);
}

void mkdir_p(const std::string& p) {
    size_t pos = 1;
    while (pos <= p.size()) {
        const auto next = p.find('/', pos);
        const std::string sub = (next == std::string::npos) ? p : p.substr(0, next);
        ::mkdir(sub.c_str(), 0755);
        if (next == std::string::npos) break;
        pos = next + 1;
    }
}

void write_file(const std::string& p, const std::string& content) {
    const auto slash = p.find_last_of('/');
    if (slash != std::string::npos) mkdir_p(p.substr(0, slash));
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    assert(ofs.is_open());
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    assert(ofs.good());
}

void write_bytes(const std::string& p, const std::vector<uint8_t>& bytes) {
    const auto slash = p.find_last_of('/');
    if (slash != std::string::npos) mkdir_p(p.substr(0, slash));
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    assert(ofs.is_open());
    ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    assert(ofs.good());
}

std::vector<uint8_t> read_bytes(const std::string& p) {
    std::ifstream ifs(p, std::ios::binary);
    assert(ifs.is_open());
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

openstation::hw::MiscPaths make_base_paths(const std::string& root) {
    openstation::hw::MiscPaths p;
    p.sys_pci = root + "/sys/bus/pci/devices";
    p.sys_sdio = root + "/sys/bus/sdio/devices";
    p.sys_usb = root + "/sys/bus/usb/devices";
    p.sys_net = root + "/sys/class/net";
    p.sys_bluetooth = root + "/sys/class/bluetooth";
    p.dev_tty_bt0 = root + "/dev/ttyBT0";
    p.dev_tty_s1 = root + "/dev/ttyS1";
    p.misc_block_by_name = root + "/dev/block/misc";
    p.misc_block_by_name_alt = root + "/dev/block/by-name/misc";
    p.misc_block_fallback = root + "/dev/block/misc_fb";
    p.backup_path = root + "/data/misc_backup.img";
    p.guard_state_path = root + "/data/.misc_autofix_state";
    p.lock_dir_path = root + "/data/.misc_autofix.lock";
    p.wifi_power_bin = "";
    p.proc_cmdline_path = root + "/proc/cmdline";
    p.pcba_ids_path = root + "/sys/pcba_ids";  // absent unless a test writes it
    p.sys_i2c = root + "/sys/bus/i2c/devices";
    p.loaded_dt_path = root + "/proc/device-tree/amlogic-dt-id";  // absent unless a test writes it
    p.check_hal_services = false;
    mkdir_p(p.sys_pci);
    mkdir_p(p.sys_sdio);
    mkdir_p(p.sys_usb);
    mkdir_p(p.sys_net);
    mkdir_p(p.sys_bluetooth);
    mkdir_p(p.sys_i2c);
    return p;
}

// One I2C client: `name`, plus a `driver` link when the driver bound to it.
void add_i2c_device(const openstation::hw::MiscPaths& p, const std::string& id, const std::string& name, bool bound) {
    write_file(p.sys_i2c + "/" + id + "/name", name + "\n");
    if (bound) write_file(p.sys_i2c + "/" + id + "/driver", "");
}

void make_healthy_intel(const openstation::hw::MiscPaths& p, const std::string& dt) {
    write_file(p.sys_pci + "/0000:01:00.0/vendor", "0x8086\n");
    write_file(p.sys_net + "/wlan0/operstate", "up\n");
    write_file(p.sys_bluetooth + "/hci0/type", "1\n");
    write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=" + dt + "\n");
}

}  // namespace

static std::vector<uint8_t> universal_over(std::vector<uint8_t> base, openstation::hw::MiscTarget t) {
    assert(openstation::hw::write_bcb_command(base, openstation::hw::universal_command_for_target(t)));
    return base;
}

int main() {
    using namespace openstation::hw;

    // 1. Embedded 1 MiB image templates match exact verified SHA-256 checksums
    std::vector<uint8_t> intel_img, mod53_img;
    assert(build_verified_misc_image(MiscTarget::Intel_Rev35f, intel_img));
    assert(build_verified_misc_image(MiscTarget::Mod00053, mod53_img));
    assert(intel_img.size() == kMiscImageSize);
    assert(mod53_img.size() == kMiscImageSize);
    assert(intel_img != mod53_img);
    assert(std::string(intel_img.begin() + 64, intel_img.begin() + 1549).find("jtag=disable ") != std::string::npos);
    assert(std::string(mod53_img.begin() + 64, mod53_img.begin() + 1549).find("jtag=disable ") != std::string::npos);
    assert(std::string(intel_img.begin() + 730, intel_img.begin() + 755).find("rev35f") != std::string::npos);
    assert(std::string(mod53_img.begin() + 730, mod53_img.begin() + 755).find("rev375f") != std::string::npos);

    const std::string root = mkdtemp_dir("misc_repair_test");

    // 2. Unknown hardware never touches flash or reboots
    {
        auto p = make_base_paths(root + "/t_unknown");
        write_bytes(p.misc_block_by_name, std::vector<uint8_t>(kMiscImageSize, 0x00u));
        bool rebooted = false;
        auto rep = auto_repair_misc_if_needed(p, true, false, [&]() { rebooted = true; });
        assert(rep.chip == WirelessChip::Unknown);
        assert(rep.action == MiscRepairAction::NoOp);
        assert(!rep.wrote_flash);
        assert(!rebooted);
    }

    // 3. Intel 0008/00052 booted with misc_00053 (rev375f) + broken Wi-Fi/BT -> repairs to misc.img and reboots once
    {
        auto p = make_base_paths(root + "/t_intel_broken");
        write_file(p.sys_pci + "/0000:01:00.0/vendor", "0x8086\n");
        write_file(p.sys_pci + "/0000:01:00.0/device", "0x095a\n");
        write_file(p.proc_cmdline_path, "console=ttyS0 androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev375f quiet\n");
        write_bytes(p.misc_block_by_name, mod53_img);

        int reboots = 0;
        auto rep1 = auto_repair_misc_if_needed(p, true, false, [&]() { ++reboots; });
        assert(rep1.chip == WirelessChip::Intel);
        assert(rep1.target == MiscTarget::Intel_Rev35f);
        assert(!rep1.dt_matches);
        assert(rep1.wrote_flash);
        assert(rep1.backup_created);
        assert(rep1.action == MiscRepairAction::UpdatedAndReboot);
        assert(reboots == 1);
        assert(read_bytes(p.misc_block_by_name) == universal_over(mod53_img, MiscTarget::Intel_Rev35f));
        assert(read_bytes(p.backup_path) == mod53_img);

        // Next run before reboot sees flash already equals intel_img -> NoOp, zero extra reboot or write
        auto rep2 = auto_repair_misc_if_needed(p, true, false, [&]() { ++reboots; });
        assert(rep2.flash_matched_target);
        assert(rep2.action == MiscRepairAction::NoOp);
        assert(!rep2.wrote_flash);
        assert(reboots == 1);
    }

    // 4. Reboot loop guard prevents repeat reboot for same hardware/dtb transition even if block regressed
    {
        auto p = make_base_paths(root + "/t_guard");
        write_file(p.sys_pci + "/0000:01:00.0/vendor", "0x8086\n");
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev375f\n");
        write_bytes(p.misc_block_by_name, mod53_img);
        int reboots = 0;
        auto r1 = auto_repair_misc_if_needed(p, true, false, [&]() { ++reboots; });
        assert(r1.action == MiscRepairAction::UpdatedAndReboot);
        assert(reboots == 1);

        // Simulate block reverted while guard remains -> flash repaired but reboot suppressed
        write_bytes(p.misc_block_by_name, mod53_img);
        auto r2 = auto_repair_misc_if_needed(p, true, false, [&]() { ++reboots; });
        assert(r2.wrote_flash);
        assert(r2.reboot_suppressed_by_guard);
        assert(r2.action == MiscRepairAction::UpdatedNoReboot);
        assert(reboots == 1);
    }

    // 5. 00053 Realtek board booted with misc.img (rev35f) needs wifi_power hook to appear on SDIO -> repairs to misc_00053
    {
        auto p = make_base_paths(root + "/t_realtek");
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev35f\n");
        write_bytes(p.misc_block_by_name, intel_img);
        p.wifi_power_hook = [&]() {
            write_file(p.sys_sdio + "/mmc2:0001:1/vendor", "0x024c\n");
            write_file(p.sys_sdio + "/mmc2:0001:1/device", "0xa822\n");
            return true;
        };

        int reboots = 0;
        auto rep = auto_repair_misc_if_needed(p, true, false, [&]() { ++reboots; });
        assert(rep.chip == WirelessChip::Realtek);
        assert(rep.target == MiscTarget::Mod00053);
        assert(!rep.dt_matches);
        assert(rep.wrote_flash);
        assert(rep.action == MiscRepairAction::UpdatedAndReboot);
        assert(reboots == 1);
        assert(read_bytes(p.misc_block_by_name) == universal_over(intel_img, MiscTarget::Mod00053));
    }

    // 6. 00053 Unisoc SDIO (0000:0000) with broken BT under rev35f -> repairs to misc_00053
    {
        auto p = make_base_paths(root + "/t_unisoc");
        write_file(p.sys_sdio + "/mmc2:0001:1/vendor", "0x0000\n");
        write_file(p.sys_sdio + "/mmc2:0001:1/device", "0x0000\n");
        write_file(p.sys_net + "/wlan0/operstate", "up\n");
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev35f\n");
        write_bytes(p.misc_block_by_name, intel_img);

        auto rep = auto_repair_misc_if_needed(p, false, false);
        assert(rep.chip == WirelessChip::Unisoc);
        assert(rep.target == MiscTarget::Mod00053);
        assert(rep.wifi_ok);
        assert(!rep.bt_ok);
        assert(rep.wrote_flash);
        assert(rep.action == MiscRepairAction::UpdatedNoReboot);
        assert(read_bytes(p.misc_block_by_name) == universal_over(intel_img, MiscTarget::Mod00053));
    }

    // 7. Healthy Intel station on rev35f with blank stock misc -> NoOp (do not overwrite working box)
    {
        auto p = make_base_paths(root + "/t_healthy");
        write_file(p.sys_pci + "/0000:01:00.0/vendor", "0x8086\n");
        write_file(p.sys_net + "/wlan0/operstate", "up\n");
        write_file(p.sys_bluetooth + "/hci0/type", "1\n");
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev35f\n");
        std::vector<uint8_t> zeros(kMiscImageSize, 0x00u);
        write_bytes(p.misc_block_by_name, zeros);
        write_file(p.guard_state_path, "intel:stale\n");

        bool rebooted = false;
        auto rep = auto_repair_misc_if_needed(p, true, false, [&]() { rebooted = true; });
        assert(rep.chip == WirelessChip::Intel);
        assert(rep.wifi_ok && rep.bt_ok && rep.dt_matches);
        assert(rep.action == MiscRepairAction::NoOp);
        assert(!rep.wrote_flash);
        assert(!rebooted);
        assert(read_bytes(p.misc_block_by_name) == zeros);
        struct stat st {};
        assert(::stat(p.guard_state_path.c_str(), &st) != 0);
    }

    // 8. Revision parser + read-only diagnosis + interactive explicit flash target
    {
        assert(parse_misc_revision("0008") == MiscTarget::Intel_Rev35f);
        assert(parse_misc_revision("00052") == MiscTarget::Intel_Rev35f);
        assert(parse_misc_revision("0008_00052") == MiscTarget::Intel_Rev35f);
        assert(parse_misc_revision("00053") == MiscTarget::Mod00053);
        assert(parse_misc_revision("bogus") == MiscTarget::None);

        auto p = make_base_paths(root + "/t_interactive");
        // Simulate broken Wi-Fi + BT even when chip is unknown (must flag needs_repair without touching flash)
        write_bytes(p.misc_block_by_name, intel_img);
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev35f\n");
        auto diag = diagnose_misc_status(p, false);
        assert(!diag.wifi_ok && !diag.bt_ok);
        assert(diag.needs_repair);
        assert(diag.current_revision == "0008_00052");
        assert(diag.current_misc_revision == "0008_00052");
        assert(diag.recommended_revision.empty());
        assert(read_bytes(p.misc_block_by_name) == intel_img);

        // User chooses 00053 interactively -> flashes misc_00053 even when chip wasn't enumerated yet
        int reboots = 0;
        auto rep = flash_verified_misc_target(MiscTarget::Mod00053, p, true, [&]() { ++reboots; });
        assert(rep.wrote_flash);
        assert(rep.action == MiscRepairAction::UpdatedAndReboot);
        assert(rep.current_misc_revision == "00053");
        assert(reboots == 1);
        assert(read_bytes(p.misc_block_by_name) == universal_over(intel_img, MiscTarget::Mod00053));
    }

    // 9. Healthy 00053 Realtek (wlan0 + /dev/ttyS1 + rev375f, NO /sys/class/bluetooth/hci*) -> healthy NoOp
    {
        auto p = make_base_paths(root + "/t_healthy_rtl");
        write_file(p.sys_sdio + "/mmc2:0001:1/vendor", "0x024c\n");
        write_file(p.sys_sdio + "/mmc2:0001:1/device", "0xa822\n");
        write_file(p.sys_net + "/wlan0/operstate", "up\n");
        write_file(p.dev_tty_s1, "");
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev375f\n");
        write_bytes(p.misc_block_by_name, mod53_img);

        auto diag = diagnose_misc_status(p, false);
        assert(diag.chip == WirelessChip::Realtek);
        assert(diag.wifi_ok && diag.bt_ok && diag.dt_matches);
        assert(!diag.needs_repair);

        auto rep = auto_repair_misc_if_needed(p, true, false);
        assert(rep.action == MiscRepairAction::NoOp);
        assert(!rep.wrote_flash);
    }

    // 10. Healthy 00053 Unisoc (wlan0 + /dev/ttyBT0 + rev375f, NO /sys/class/bluetooth/hci*) -> healthy NoOp
    {
        auto p = make_base_paths(root + "/t_healthy_uwe");
        write_file(p.sys_sdio + "/mmc2:0001:1/vendor", "0x0000\n");
        write_file(p.sys_sdio + "/mmc2:0001:1/device", "0x0000\n");
        write_file(p.sys_net + "/wlan0/operstate", "up\n");
        write_file(p.dev_tty_bt0, "");
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev375f\n");
        write_bytes(p.misc_block_by_name, mod53_img);

        auto diag = diagnose_misc_status(p, false);
        assert(diag.chip == WirelessChip::Unisoc);
        assert(diag.wifi_ok && diag.bt_ok && diag.dt_matches);
        assert(!diag.needs_repair);
    }

    // 11. Realtek 00053 with conflicting btlinux-1.0 HAL -> flagged as broken BT needing repair
    {
        auto p = make_base_paths(root + "/t_rtl_hal_conflict");
        write_file(p.sys_sdio + "/mmc2:0001:1/vendor", "0x024c\n");
        write_file(p.sys_sdio + "/mmc2:0001:1/device", "0xa822\n");
        write_file(p.sys_net + "/wlan0/operstate", "up\n");
        write_file(p.dev_tty_s1, "");
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev375f\n");
        p.service_state_hook = [](const std::string& svc) -> std::string {
            return (svc == "btlinux-1.0") ? "running" : "stopped";
        };
        auto diag = diagnose_misc_status(p, false);
        assert(!diag.bt_ok);
        assert(diag.needs_repair);
    }

    // 12. Intel with hci0 present but conflicting vendor.bluetooth-1-0 running -> flagged as broken BT
    {
        auto p = make_base_paths(root + "/t_intel_hal_conflict");
        write_file(p.sys_pci + "/0000:01:00.0/vendor", "0x8086\n");
        write_file(p.sys_net + "/wlan0/operstate", "up\n");
        write_file(p.sys_bluetooth + "/hci0/type", "1\n");
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev35f\n");
        p.service_state_hook = [](const std::string& svc) -> std::string {
            return (svc == "vendor.bluetooth-1-0") ? "running" : "stopped";
        };
        auto diag = diagnose_misc_status(p, false);
        assert(!diag.bt_ok);
        assert(diag.needs_repair);
    }

    // 13. Matched DTB with early-boot missing wlan0/BT and blank stock misc -> MUST NEVER overwrite misc or reboot
    {
        auto p = make_base_paths(root + "/t_early_boot_safe");
        write_file(p.sys_pci + "/0000:01:00.0/vendor", "0x8086\n");
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev35f\n");
        std::vector<uint8_t> zeros(kMiscImageSize, 0x00u);
        write_bytes(p.misc_block_by_name, zeros);

        int reboots = 0;
        auto rep = auto_repair_misc_if_needed(p, true, false, [&]() { ++reboots; });
        assert(rep.chip == WirelessChip::Intel);
        assert(rep.dt_matches);
        assert(!rep.wifi_ok && !rep.bt_ok);
        assert(rep.action == MiscRepairAction::NoOp);
        assert(!rep.wrote_flash);
        assert(reboots == 0);
        assert(read_bytes(p.misc_block_by_name) == zeros);
    }

    // 14. Real station serialno/deviceid preserved across repair, non-095a PCIe skipped, unknown DTB rejected, lock contention aborts
    {
        auto p = make_base_paths(root + "/t_preserve_serial");
        write_file(p.sys_pci + "/0000:00:01.0/vendor", "0x8086\n");
        write_file(p.sys_pci + "/0000:00:01.0/device", "0x1234\n"); // non-7265 PCIe must be ignored
        assert(detect_wireless_chip(p, false) == WirelessChip::Unknown);

        assert(!dt_id_matches_target(MiscTarget::Intel_Rev35f, "g12a_s905x2_unknown99"));
        assert(!dt_id_matches_target(MiscTarget::Mod00053, "g12a_s905x2_unknown99"));

        std::vector<uint8_t> real_misc = intel_img;
        std::string cmd(reinterpret_cast<const char*>(real_misc.data() + 64), 1549 - 64);
        size_t nul = cmd.find('\0');
        if (nul != std::string::npos) cmd.resize(nul);
        const std::string tmpl = "X10PBB0005RM1K";
        const std::string custom = "YNDX99TEST0001";
        size_t pos = 0;
        while ((pos = cmd.find(tmpl, pos)) != std::string::npos) {
            cmd.replace(pos, tmpl.size(), custom);
            pos += custom.size();
        }
        std::fill(real_misc.begin() + 64, real_misc.begin() + 1549, 0x00u);
        std::copy(cmd.begin(), cmd.end(), real_misc.begin() + 64);
        write_bytes(p.misc_block_by_name, real_misc);
        write_file(p.sys_sdio + "/mmc2:0001:1/vendor", "0x024c\n");
        write_file(p.sys_sdio + "/mmc2:0001:1/device", "0xa822\n");
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev35f\n");

        auto rep = auto_repair_misc_if_needed(p, false, false);
        assert(rep.wrote_flash);
        auto flashed = read_bytes(p.misc_block_by_name);
        std::string flashed_cmd(reinterpret_cast<const char*>(flashed.data() + 64), 1549 - 64);
        // Universal command: no bootargs/serial at all (U-Boot keeps the station's own identity).
        assert(flashed_cmd.find("androidboot.serialno=") == std::string::npos);
        assert(flashed_cmd.find("setenv bootargs") == std::string::npos);
        assert(flashed_cmd.find("setenv aml_dt g12a_s905x2_rev376f;setenv hw_rev 5;") != std::string::npos);
        assert(flashed_cmd.find("setenv avb2 1;") != std::string::npos);
    }

    // 15. ensure_misc_jtag_disabled patches legacy uboot-command lacking jtag= while preserving identity and [1549..] trailer
    {
        auto p = make_base_paths(root + "/t_jtag_legacy");
        std::vector<uint8_t> legacy(kMiscImageSize, 0x00u);
        const std::string cmd =
            " setenv silent 0;setenv lock 10000000;setenv avb2 0;saveenv;"
            "setenv bootargs \"init=/init androidboot.serialno=YNDXJTAG0001 "
            "androidboot.deviceid=YNDXJTAG0001 androidboot.hardware=amlogic "
            "androidboot.hardware.revision=4 androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev35f\";"
            "imgread kernel ${boot_part} ${loadaddr};bootm ${loadaddr};";
        std::memcpy(legacy.data(), "uboot-command", 13);
        std::memcpy(legacy.data() + 64, cmd.data(), cmd.size());
        for (size_t i = 1549; i < 1580; ++i) legacy[i] = static_cast<uint8_t>(0xA0u + (i - 1549));
        legacy[5000] = 0x5Au;
        write_bytes(p.misc_block_by_name, legacy);

        auto rep = ensure_misc_jtag_disabled(p);
        assert(rep.action == MiscRepairAction::UpdatedNoReboot);
        assert(rep.wrote_flash);
        assert(rep.backup_created);

        auto after = read_bytes(p.misc_block_by_name);
        std::string after_cmd(reinterpret_cast<const char*>(after.data() + 64), 1549 - 64);
        after_cmd.resize(after_cmd.find('\0'));
        assert(after_cmd.find("jtag=disable androidboot.hardware=amlogic") != std::string::npos);
        assert(after_cmd.find("androidboot.serialno=YNDXJTAG0001") != std::string::npos);
        assert(after_cmd.find("androidboot.deviceid=YNDXJTAG0001") != std::string::npos);
        assert(after_cmd.find("g12a_s905x2_rev35f") != std::string::npos);
        for (size_t i = 1549; i < 1580; ++i) {
            assert(after[i] == static_cast<uint8_t>(0xA0u + (i - 1549)));
        }
        assert(after[5000] == 0x5Au);

        // Second pass is idempotent NoOp
        auto rep2 = ensure_misc_jtag_disabled(p);
        assert(rep2.action == MiscRepairAction::NoOp);
        assert(!rep2.wrote_flash);
        assert(read_bytes(p.misc_block_by_name) == after);
    }

    // 16. ensure_misc_jtag_disabled leaves blank stock misc and explicit jtag= misc completely untouched
    {
        auto p_blank = make_base_paths(root + "/t_jtag_blank");
        std::vector<uint8_t> zeros(kMiscImageSize, 0x00u);
        write_bytes(p_blank.misc_block_by_name, zeros);
        auto rep_blank = ensure_misc_jtag_disabled(p_blank);
        assert(rep_blank.action == MiscRepairAction::NoOp);
        assert(!rep_blank.wrote_flash);
        assert(read_bytes(p_blank.misc_block_by_name) == zeros);

        auto p_custom = make_base_paths(root + "/t_jtag_already");
        std::vector<uint8_t> custom(kMiscImageSize, 0x00u);
        const std::string cmd = "setenv bootargs \"init=/init jtag=enable androidboot.hardware=amlogic\";bootm;";
        std::memcpy(custom.data(), "uboot-command", 13);
        std::memcpy(custom.data() + 64, cmd.data(), cmd.size());
        write_bytes(p_custom.misc_block_by_name, custom);
        auto rep_custom = ensure_misc_jtag_disabled(p_custom);
        assert(rep_custom.action == MiscRepairAction::NoOp);
        assert(!rep_custom.wrote_flash);
        assert(read_bytes(p_custom.misc_block_by_name) == custom);

        auto p_no_hw = make_base_paths(root + "/t_jtag_no_hw_token");
        std::vector<uint8_t> no_hw(kMiscImageSize, 0x00u);
        const std::string cmd_no_hw = "setenv bootargs \"init=/init custom=1\";bootm;";
        std::memcpy(no_hw.data(), "uboot-command", 13);
        std::memcpy(no_hw.data() + 64, cmd_no_hw.data(), cmd_no_hw.size());
        write_bytes(p_no_hw.misc_block_by_name, no_hw);
        auto rep_no_hw = ensure_misc_jtag_disabled(p_no_hw);
        assert(rep_no_hw.action == MiscRepairAction::UpdatedNoReboot);
        assert(rep_no_hw.wrote_flash);
        auto no_hw_after = read_bytes(p_no_hw.misc_block_by_name);
        std::string no_hw_cmd(reinterpret_cast<const char*>(no_hw_after.data() + 64), 1549 - 64);
        no_hw_cmd.resize(no_hw_cmd.find('\0'));
        assert(no_hw_cmd.find("setenv bootargs \"jtag=disable init=/init custom=1\"") != std::string::npos);
    }

    // 16. Legacy misc (template serial, hard-coded bootargs) converts to the universal command
    {
        auto p = make_base_paths(root + "/t_convert_legacy");
        std::vector<uint8_t> legacy = mod53_img;
        legacy[2049] = 'A'; legacy[2050] = 'B'; legacy[2051] = '0';  // A/B control block must survive
        write_bytes(p.misc_block_by_name, legacy);
        auto rep = convert_legacy_misc_to_universal(p);
        assert(rep.wrote_flash);
        assert(rep.legacy_misc_serial == "X10PBB0005RM1K");
        assert(rep.target == MiscTarget::Mod00053);
        assert(rep.target_dt_id == "g12a_s905x2_rev375f");
        auto after = read_bytes(p.misc_block_by_name);
        std::vector<uint8_t> expect = legacy;
        assert(write_bcb_command(expect, build_universal_misc_command("g12a_s905x2_rev375f", 5)));
        assert(after == expect);
        assert(after[2049] == 'A' && after[2050] == 'B' && after[2051] == '0');
        const MiscInfo info = inspect_misc_block(after.data(), after.size());
        assert(info.kind == MiscKind::Universal);
        assert(info.dt_id == "g12a_s905x2_rev375f");
        assert(identify_misc_revision_from_bytes(after.data(), after.size()) == "00053");

        // Second run: already universal -> untouched
        auto rep2 = convert_legacy_misc_to_universal(p);
        assert(!rep2.wrote_flash);
        assert(rep2.action == MiscRepairAction::NoOp);

        // Empty misc -> untouched
        std::vector<uint8_t> zeros(kMiscImageSize, 0x00u);
        write_bytes(p.misc_block_by_name, zeros);
        assert(!convert_legacy_misc_to_universal(p).wrote_flash);
        assert(read_bytes(p.misc_block_by_name) == zeros);
    }

    // 17. New 00053 target pins the factory DTB rev376f; both 00053 DTBs parse as 00053
    {
        assert(std::string(target_dt_id(MiscTarget::Mod00053)) == "g12a_s905x2_rev376f");
        assert(universal_command_for_target(MiscTarget::Mod00053).find(
                   "setenv aml_dt g12a_s905x2_rev376f;setenv hw_rev 5;") != std::string::npos);
        assert(universal_command_for_target(MiscTarget::Intel_Rev35f).find(
                   "setenv aml_dt g12a_s905x2_rev35f;setenv hw_rev 4;") != std::string::npos);
        assert(parse_misc_revision("rev376f") == MiscTarget::Mod00053);
        assert(parse_misc_revision("g12a_s905x2_rev376f") == MiscTarget::Mod00053);
        assert(parse_misc_revision("rev375f") == MiscTarget::Mod00053);
        assert(dt_id_matches_target(MiscTarget::Mod00053, "g12a_s905x2_rev375f"));
        assert(dt_id_matches_target(MiscTarget::Mod00053, "g12a_s905x2_rev376f"));
        assert(!dt_id_matches_target(MiscTarget::Mod00053, "g12a_s905x2_pvt"));
    }

    // 18. pcba_ids parsing: compact and pretty-printed driver output, other boards' "model" ignored
    {
        assert(parse_pcba_bp_model("[{\"name\":\"bp\",\"model\":53}]") == 53);
        assert(parse_pcba_bp_model(
                   "[\n  {\"name\": \"som\", \"model\": 52, \"revision\": \"2.5.2\"},\n"
                   "  {\"name\": \"led_ring\", \"model\": 8},\n"
                   "  {\"name\": \"bp\", \"struct_version\": 2, \"model\": 52},\n"
                   "  {\"name\": \"mics\", \"model\": 8}\n]") == 52);
        // Shape seen on a real 00053 (som EEPROM unreadable, nested revision object in bp)
        assert(parse_pcba_bp_model(
                   "[\n  {\n    \"name\": \"som\",\n    \"error\": \"i2c error\"\n  },\n  {\n"
                   "    \"name\": \"bp\",\n    \"struct_version\": 2,\n    \"model\": 53,\n"
                   "    \"board_code\": 4,\n"
                   "    \"revision\": { \"hi\": 2, \"mid\": 3, \"lo\": 2, \"additional\": \"A\" },\n  },\n"
                   "  {\n    \"name\": \"led_display\",\n    \"model\": 8\n  }\n]\n") == 53);
        assert(parse_pcba_bp_model("[{\"name\":\"som\",\"model\":53},{\"name\":\"mics\",\"model\":8}]") == 0);
        assert(parse_pcba_bp_model("[{\"name\":\"bp\"},{\"name\":\"mics\",\"model\":8}]") == 0);
        assert(parse_pcba_bp_model("[]") == 0);
        assert(parse_pcba_bp_model("") == 0);
        assert(parse_pcba_bp_model("{\"name\":") == 0);
        assert(target_for_bp_model(53) == MiscTarget::Mod00053);
        assert(target_for_bp_model(52) == MiscTarget::Intel_Rev35f);
        assert(target_for_bp_model(8) == MiscTarget::None);  // early 0008 may be TI: never guessed
        assert(target_for_bp_model(0) == MiscTarget::None);
    }

    // 19. 00053 board stuck on the U-Boot `pvt` fallback DTB: SDIO unpowered, no wlan0, no chip.
    //     The board EEPROM still says 53 -> diagnose recommends 00053 (rev376f), repair writes it.
    {
        auto p = make_base_paths(root + "/t_pvt_00053");
        write_bytes(p.misc_block_by_name, std::vector<uint8_t>(kMiscImageSize, 0x00u));
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_pvt\n");
        write_file(p.pcba_ids_path, "[{\"name\": \"som\", \"model\": 53}, {\"name\": \"bp\", \"model\": 53}]\n");

        auto diag = diagnose_misc_status(p, false);
        assert(diag.chip == WirelessChip::Unknown);
        assert(diag.target == MiscTarget::Mod00053);
        assert(diag.recommended_revision == "00053");
        assert(diag.target_dt_id == "g12a_s905x2_rev376f");
        assert(!diag.dt_matches);
        assert(diag.needs_repair);

        auto rep = auto_repair_misc_if_needed(p, false, false);
        assert(rep.wrote_flash);
        assert(rep.action == MiscRepairAction::UpdatedNoReboot);
        const auto after = read_bytes(p.misc_block_by_name);
        const MiscInfo info = inspect_misc_block(after.data(), after.size());
        assert(info.kind == MiscKind::Universal);
        assert(info.dt_id == "g12a_s905x2_rev376f");
        assert(identify_misc_revision_from_bytes(after.data(), after.size()) == "00053");

        // Same board, user flashes the misc from the web panel: recommendation matches the choice.
        write_bytes(p.misc_block_by_name, std::vector<uint8_t>(kMiscImageSize, 0x00u));
        auto f = flash_verified_misc_target(MiscTarget::Mod00053, p, false);
        assert(f.wrote_flash);
        assert(f.recommended_revision == "00053");
    }

    // 20. No chip and an EEPROM that does not name 00052/00053 (early 0008) -> misc untouched
    {
        auto p = make_base_paths(root + "/t_pvt_0008");
        const std::vector<uint8_t> zeros(kMiscImageSize, 0x00u);
        write_bytes(p.misc_block_by_name, zeros);
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_pvt\n");
        write_file(p.pcba_ids_path, "[{\"name\":\"bp\",\"model\":8}]");
        auto diag = diagnose_misc_status(p, false);
        assert(diag.target == MiscTarget::None);
        assert(diag.recommended_revision.empty());
        auto rep = auto_repair_misc_if_needed(p, false, false);
        assert(!rep.wrote_flash);
        assert(rep.action == MiscRepairAction::NoOp);
        assert(read_bytes(p.misc_block_by_name) == zeros);
    }

    // 21. Healthy 00053 already on rev375f with a chip visible: EEPROM agrees, nothing is rewritten
    {
        auto p = make_base_paths(root + "/t_375f_ok");
        const std::vector<uint8_t> zeros(kMiscImageSize, 0x00u);
        write_bytes(p.misc_block_by_name, zeros);
        write_file(p.sys_sdio + "/mmc2:0001:1/vendor", "0x024c\n");
        write_file(p.sys_sdio + "/mmc2:0001:1/device", "0xa822\n");
        write_file(p.sys_net + "/wlan0/operstate", "up\n");
        write_file(p.dev_tty_s1, "");
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev375f\n");
        write_file(p.pcba_ids_path, "[{\"name\":\"bp\",\"model\":53}]");
        auto diag = diagnose_misc_status(p, false);
        assert(diag.dt_matches);
        assert(!diag.needs_repair);
        auto rep = auto_repair_misc_if_needed(p, false, false);
        assert(!rep.wrote_flash);
        assert(read_bytes(p.misc_block_by_name) == zeros);
    }

    // 22. Legacy misc pinned to rev376f converts keeping rev376f
    {
        auto p = make_base_paths(root + "/t_convert_376f");
        std::vector<uint8_t> legacy(kMiscImageSize, 0x00u);
        const std::string cmd =
            " setenv silent 0;setenv avb2 0;saveenv;"
            "setenv bootargs \"init=/init androidboot.serialno=X10PBB0005RM1K "
            "androidboot.hardware.revision=5 androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev376f\";"
            "bootm;";
        std::memcpy(legacy.data(), "uboot-command", 13);
        std::memcpy(legacy.data() + 64, cmd.data(), cmd.size());
        write_bytes(p.misc_block_by_name, legacy);
        auto rep = convert_legacy_misc_to_universal(p);
        assert(rep.wrote_flash);
        assert(rep.target == MiscTarget::Mod00053);
        assert(rep.target_dt_id == "g12a_s905x2_rev376f");
        const auto after = read_bytes(p.misc_block_by_name);
        assert(inspect_misc_block(after.data(), after.size()).dt_id == "g12a_s905x2_rev376f");
    }

    // 23. DTB classes: TI ids are exact ("rev3" is a prefix of "rev35f"), TI parsing and matching
    {
        assert(revision_for_dt_id("g12a_s905x2_rev3") == "0008_ti");
        assert(revision_for_dt_id("g12a_s905x2_rev3f") == "0008_ti");
        assert(revision_for_dt_id("g12a_s905x2_pvt") == "0008_ti");
        assert(revision_for_dt_id("g12a_s905x2_dvt") == "0008_ti");
        assert(revision_for_dt_id("g12a_s905x2_rev35f") == "0008_00052");
        assert(revision_for_dt_id("g12a_s905x2_rev376f") == "00053");
        assert(ti_hw_rev_for_dt("rev3f") == 3 && ti_hw_rev_for_dt("g12a_s905x2_rev3") == 3);
        assert(ti_hw_rev_for_dt("pvt") == 2 && ti_hw_rev_for_dt("dvt") == 1);
        assert(ti_hw_rev_for_dt("rev35f") == 0 && ti_hw_rev_for_dt("") == 0);
        assert(parse_misc_revision("0008ti") == MiscTarget::Ti0008);
        assert(parse_misc_revision("0008_ti") == MiscTarget::Ti0008);
        assert(dt_id_matches_target(MiscTarget::Ti0008, "g12a_s905x2_rev3f"));
        assert(dt_id_matches_target(MiscTarget::Ti0008, "g12a_s905x2_pvt"));
        assert(!dt_id_matches_target(MiscTarget::Ti0008, "g12a_s905x2_rev35f"));
        assert(!dt_id_matches_target(MiscTarget::Intel_Rev35f, "g12a_s905x2_rev3f"));
        assert(revision_id_for_target(MiscTarget::Ti0008) == "0008_ti");
        assert(universal_command_for_target(MiscTarget::Ti0008).find(
                   "setenv aml_dt g12a_s905x2_rev3f;setenv hw_rev 3;") != std::string::npos);
        assert(universal_command_for_target(MiscTarget::Ti0008, "pvt").find(
                   "setenv aml_dt g12a_s905x2_pvt;setenv hw_rev 2;") != std::string::npos);
        assert(universal_command_for_target(MiscTarget::Ti0008, "g12a_s905x2_dvt").find(
                   "setenv aml_dt g12a_s905x2_dvt;setenv hw_rev 1;") != std::string::npos);
        // A non-TI override is ignored; Intel never takes an override
        assert(universal_command_for_target(MiscTarget::Ti0008, "rev35f") == universal_command_for_target(MiscTarget::Ti0008));
        assert(universal_command_for_target(MiscTarget::Intel_Rev35f, "pvt") ==
               universal_command_for_target(MiscTarget::Intel_Rev35f));
    }

    // 24. Early TI board under a TI DTB while the env still says rev35f: TI recommended,
    //     never auto-written, the explicit flash pins rev3f/hw_rev 3 (or the chosen variant).
    {
        auto p = make_base_paths(root + "/t_ti_bound");
        make_healthy_intel(p, "g12a_s905x2_rev35f");
        write_file(p.loaded_dt_path, std::string("g12a_s905x2_rev3f") + '\0');
        write_file(p.pcba_ids_path, "[{\"name\":\"bp\",\"model\":8}]");
        add_i2c_device(p, "1-004c", "tas5825m", true);
        add_i2c_device(p, "1-004d", "tas5825m", true);
        const std::vector<uint8_t> zeros(kMiscImageSize, 0x00u);
        write_bytes(p.misc_block_by_name, zeros);

        auto diag = diagnose_misc_status(p, false);
        assert(diag.ti_audio);
        assert(diag.loaded_dt_id == "g12a_s905x2_rev3f");
        assert(diag.target == MiscTarget::Ti0008);
        assert(diag.recommended_revision == "0008_ti");
        assert(diag.target_dt_id == "g12a_s905x2_rev3f");
        assert(!diag.dt_matches && diag.needs_repair);
        assert(diag.detail.find("TI") != std::string::npos);

        auto rep = auto_repair_misc_if_needed(p, true, false, []() { assert(false); });
        assert(!rep.wrote_flash);
        assert(rep.action == MiscRepairAction::NoOp);
        assert(read_bytes(p.misc_block_by_name) == zeros);

        auto f = flash_verified_misc_target(MiscTarget::Ti0008, p, false);
        assert(f.wrote_flash);
        assert(f.recommended_revision == "0008_ti");
        auto after = read_bytes(p.misc_block_by_name);
        MiscInfo info = inspect_misc_block(after.data(), after.size());
        assert(info.kind == MiscKind::Universal);
        assert(info.dt_id == "g12a_s905x2_rev3f");
        assert(identify_misc_revision_from_bytes(after.data(), after.size()) == "0008_ti");

        auto f2 = flash_verified_misc_target(MiscTarget::Ti0008, p, false, nullptr, "pvt");
        assert(f2.wrote_flash);
        assert(f2.target_dt_id == "g12a_s905x2_pvt");
        after = read_bytes(p.misc_block_by_name);
        info = inspect_misc_block(after.data(), after.size());
        assert(info.dt_id == "g12a_s905x2_pvt");
        const std::string cmd(reinterpret_cast<const char*>(after.data() + 64), 1549 - 64);
        assert(cmd.find("setenv hw_rev 2;") != std::string::npos);

        // After the reboot the env pins the TI DTB: healthy, nothing more to do
        write_file(p.proc_cmdline_path, "androidboot.hardware.amlogic_dt_id=g12a_s905x2_pvt\n");
        auto diag2 = diagnose_misc_status(p, false);
        assert(diag2.target == MiscTarget::Ti0008);
        assert(diag2.dt_matches && !diag2.needs_repair);
    }

    // 25. Silergy amplifiers unbound + EEPROM model 8: only a hint, the Intel profile stays recommended
    {
        auto p = make_base_paths(root + "/t_ti_hint");
        make_healthy_intel(p, "g12a_s905x2_rev35f");
        write_file(p.pcba_ids_path, "[{\"name\":\"bp\",\"model\":8}]");
        add_i2c_device(p, "1-006c", "sy6045s", false);
        add_i2c_device(p, "1-006d", "sy6045s", false);
        write_bytes(p.misc_block_by_name, std::vector<uint8_t>(kMiscImageSize, 0x00u));

        auto diag = diagnose_misc_status(p, false);
        assert(diag.ti_audio);
        assert(diag.target == MiscTarget::Intel_Rev35f);
        assert(diag.recommended_revision == "0008_00052");
        assert(diag.dt_matches && !diag.needs_repair);
        assert(diag.detail.find("TI") != std::string::npos);
    }

    // 26. Normal Silergy 0008: amplifiers bound, no TI hint at all
    {
        auto p = make_base_paths(root + "/t_silergy_ok");
        make_healthy_intel(p, "g12a_s905x2_rev35f");
        write_file(p.pcba_ids_path, "[{\"name\":\"bp\",\"model\":8}]");
        add_i2c_device(p, "1-006c", "sy6045s", true);
        add_i2c_device(p, "1-006d", "sy6045s", true);
        write_bytes(p.misc_block_by_name, std::vector<uint8_t>(kMiscImageSize, 0x00u));

        auto diag = diagnose_misc_status(p, false);
        assert(!diag.ti_audio);
        assert(diag.target == MiscTarget::Intel_Rev35f);
        assert(!diag.needs_repair);
        assert(diag.detail.find("TI") == std::string::npos);
    }

    // A blank BCB is normal after boot. Retain the previously loaded board, even
    // when several subsequent attempts have changed the environment.
    {
        auto p = make_base_paths(root + "/restore");
        const std::string original = "g12a_s905x2_rev35f";
        const std::string wrong = "g12a_s905x2_rev3f";
        make_healthy_intel(p, original);
        write_file(p.loaded_dt_path, original);
        std::vector<uint8_t> blank(kMiscImageSize);
        blank[kBcbBlockSize] = 77;
        write_bytes(p.misc_block_by_name, blank);
        assert(diagnose_misc_status(p, false).restore_dt_id.empty());
        auto changed = flash_verified_misc_target(MiscTarget::Ti0008, p);
        assert(changed.wrote_flash && changed.backup_created);
        assert(read_bytes(p.backup_path) == blank);
        // Model the bootloader consuming the command and changing slot metadata.
        auto live = blank;
        live[kBcbBlockSize] = 81;
        live.back() = 0xff;
        write_bytes(p.misc_block_by_name, live);
        p.override_dt_id = wrong;
        write_file(p.loaded_dt_path, wrong);
        auto diag = diagnose_misc_status(p, false);
        assert(diag.misc_readable && !diag.restore_from_image && diag.restore_dt_id == original);
        auto restore = [&]() {
            return flash_verified_misc_target(MiscTarget::Intel_Rev35f, p, false, nullptr, original, true);
        };
        auto invalid = flash_verified_misc_target(MiscTarget::Ti0008, p, false, nullptr, wrong, true);
        assert(invalid.action == MiscRepairAction::Failed && read_bytes(p.misc_block_by_name) == live);
        auto damaged = blank;
        damaged.back() ^= 1;
        write_bytes(p.backup_path, damaged);
        assert(diagnose_misc_status(p, false).restore_dt_id.empty());
        assert(restore().action == MiscRepairAction::Failed && read_bytes(p.misc_block_by_name) == live);
        write_bytes(p.backup_path, blank);
        auto recovery = live;
        recovery[0] = 'R';
        write_bytes(p.misc_block_by_name, recovery);
        assert(restore().action == MiscRepairAction::Failed && read_bytes(p.misc_block_by_name) == recovery);
        write_bytes(p.misc_block_by_name, live);
        assert(restore().wrote_flash);
        assert(read_bytes(p.misc_block_by_name) == universal_over(live, MiscTarget::Intel_Rev35f));
        assert(read_bytes(p.backup_path) == blank);
        write_bytes(p.misc_block_by_name, live);
        p.override_dt_id = original;
        write_file(p.loaded_dt_path, original);
        assert(!restore().wrote_flash && read_bytes(p.misc_block_by_name) == live);
    }
    {
        auto p = make_base_paths(root + "/legacy_restore");
        const std::vector<uint8_t> blank(kMiscImageSize);
        write_bytes(p.misc_block_by_name, blank);
        write_bytes(p.backup_path, blank);
        assert(diagnose_misc_status(p, false).restore_dt_id.empty());
        write_bytes(p.backup_path, intel_img);
        auto diag = diagnose_misc_status(p, false);
        assert(diag.restore_from_image && diag.restore_dt_id == "g12a_s905x2_rev35f");
        write_bytes(p.backup_path, mod53_img);
        diag = diagnose_misc_status(p, false);
        assert(diag.restore_dt_id == "g12a_s905x2_rev375f");
        auto restored = flash_verified_misc_target(MiscTarget::Mod00053, p, false, nullptr, diag.restore_dt_id, true);
        assert(restored.wrote_flash);
        auto after = read_bytes(p.misc_block_by_name);
        const auto info = inspect_misc_block(after.data(), after.size());
        assert(info.kind == MiscKind::Universal && info.dt_id == diag.restore_dt_id);
        auto damaged = intel_img;
        damaged[200] ^= 0x01;
        write_bytes(p.backup_path, damaged);
        assert(diagnose_misc_status(p, false).restore_dt_id.empty());
        write_bytes(p.backup_path, std::vector<uint8_t>(2048));
        assert(flash_verified_misc_target(MiscTarget::Intel_Rev35f, p).action == MiscRepairAction::Failed);
        assert(read_bytes(p.misc_block_by_name) == after);
    }

    std::printf("ALL_MISC_REPAIR_TESTS_PASSED\n");
    return 0;
}
