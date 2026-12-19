#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#if defined(__linux__)
#include <linux/fs.h>
#include <sys/ioctl.h>
#endif

#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

#include "hw/misc_universal.hpp"

namespace openstation::hw {

#include "misc_repair_data.inc"

enum class WirelessChip {
    Unknown,
    Intel,
    Realtek,
    Unisoc,
};

enum class MiscTarget {
    None,
    Intel_Rev35f,      // Boards 0008 / 00052 (Intel 7265) -> misc.img
    Mod00053,          // Boards 00053 (Realtek / Unisoc) -> misc_00053.img (factory DTB rev376f)
    Ti0008,            // Early 0008 with TI TAS5825M audio (Intel Wi-Fi) -> misc_0008_ti.img (DTB rev3f)
};

enum class MiscRepairAction {
    NoOp,
    UpdatedNoReboot,
    UpdatedAndReboot,
    Failed,
};

struct MiscPaths {
    std::string sys_pci = "/sys/bus/pci/devices";
    std::string sys_sdio = "/sys/bus/sdio/devices";
    std::string sys_usb = "/sys/bus/usb/devices";
    std::string sys_net = "/sys/class/net";
    std::string sys_bluetooth = "/sys/class/bluetooth";
    std::string dev_tty_bt0 = "/dev/ttyBT0";
    std::string dev_tty_s1 = "/dev/ttyS1";
    std::string misc_block_by_name = "/dev/block/platform/ffe07000.emmc/by-name/misc";
    std::string misc_block_by_name_alt = "/dev/block/by-name/misc";
    std::string misc_block_fallback = "/dev/block/misc";
    std::string backup_path = "/data/local/openstation/misc_backup.img";
    std::string guard_state_path = "/data/local/openstation/.misc_autofix_state";
    std::string lock_dir_path = "/data/local/openstation/.misc_autofix.lock";
    std::string wifi_power_bin = "/vendor/bin/wifi_power";
    std::string proc_cmdline_path = "/proc/cmdline";
    // Stock driver reading the board EEPROMs over I2C; independent of the booted DTB.
    std::string pcba_ids_path = "/sys/devices/platform/pcba_ids/pcba_ids_drv/pcba_ids";
    // I2C devices of the loaded device tree (audio codecs tell TI from Silergy boards).
    std::string sys_i2c = "/sys/bus/i2c/devices";
    // The DTB U-Boot really loaded (differs from the requested aml_dt when that one is missing).
    std::string loaded_dt_path = "/proc/device-tree/amlogic-dt-id";
    std::string override_dt_id;
    std::function<bool()> wifi_power_hook;
    std::function<std::string(const std::string&)> service_state_hook;
    bool check_hal_services = true;
};

struct MiscRepairReport {
    WirelessChip chip = WirelessChip::Unknown;
    MiscTarget target = MiscTarget::None;
    MiscRepairAction action = MiscRepairAction::NoOp;
    std::string current_dt_id;         // requested by the boot environment (aml_dt)
    std::string loaded_dt_id;          // actually loaded by U-Boot (/proc/device-tree)
    bool ti_audio = false;             // TI TAS5825M amplifiers found: an early 0008 board
    std::string target_dt_id;
    std::string current_revision;      // "0008_00052" | "00053" | "unknown"
    std::string recommended_revision;  // "0008_00052" | "00053" | ""
    std::string current_misc_revision; // "0008_00052" | "00053" | "universal" | "unknown"
    std::string misc_kind = "empty";   // empty | universal | legacy | other
    std::string restore_dt_id;         // Exact profile saved before a change, never inferred from model 8
    bool restore_from_image = false;
    bool misc_readable = false;
    std::string legacy_misc_serial;    // serial hard-coded by an old (legacy) misc image, if any
    bool wifi_ok = false;
    bool bt_ok = false;
    bool dt_matches = true;
    bool needs_repair = false;
    bool flash_matched_target = false;
    bool wrote_flash = false;
    bool backup_created = false;
    bool reboot_suppressed_by_guard = false;
    std::string block_device;
    std::string detail;
};

namespace detail {

inline std::string trim_ascii(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    if (start > 0) s.erase(0, start);
    return s;
}

inline std::string lower_hex_token(const std::string& raw) {
    std::string t = trim_ascii(raw);
    for (char& c : t) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (t.rfind("0x", 0) == 0) {
        t.erase(0, 2);
    }
    return t;
}

inline bool read_small_text(const std::string& path, std::string& out, size_t max_bytes = 4096) {
    out.clear();
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;
    char buf[512];
    while (out.size() < max_bytes) {
        const size_t want = std::min(sizeof(buf), max_bytes - out.size());
        const ssize_t n = ::read(fd, buf, want);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return false;
        }
        if (n == 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    return true;
}

inline bool path_exists_plain(const std::string& p) {
    struct stat st {};
    return !p.empty() && ::stat(p.c_str(), &st) == 0;
}

inline bool write_text_file(const std::string& path, const std::string& text) {
    const std::string tmp = path + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < text.size()) {
        const ssize_t n = ::write(fd, text.data() + off, text.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            ::unlink(tmp.c_str());
            return false;
        }
        off += static_cast<size_t>(n);
    }
    ::fsync(fd);
    ::close(fd);
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

inline void ensure_parent_dir(const std::string& file_path) {
    const auto slash = file_path.find_last_of('/');
    if (slash == std::string::npos || slash == 0) return;
    const std::string dir = file_path.substr(0, slash);
    size_t pos = 1;
    while (pos <= dir.size()) {
        const auto next = dir.find('/', pos);
        const std::string cur = (next == std::string::npos) ? dir : dir.substr(0, next);
        ::mkdir(cur.c_str(), 0755);
        if (next == std::string::npos) break;
        pos = next + 1;
    }
}

class Sha256 {
public:
    static std::string digest_hex(const uint8_t* data, size_t len) {
        Sha256 ctx;
        ctx.update(data, len);
        return ctx.final_hex();
    }

private:
    uint32_t state_[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    uint64_t bitlen_ = 0;
    uint8_t buf_[64] = {};
    size_t buflen_ = 0;

    static inline uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

    void transform(const uint8_t block[64]) {
        static constexpr uint32_t K[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16) |
                   (uint32_t(block[i * 4 + 2]) << 8) | uint32_t(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
        uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t t1 = h + S1 + ch + K[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
        state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
    }

    void update(const uint8_t* data, size_t len) {
        for (size_t i = 0; i < len; ++i) {
            buf_[buflen_++] = data[i];
            if (buflen_ == 64) {
                transform(buf_);
                bitlen_ += 512;
                buflen_ = 0;
            }
        }
    }

    std::string final_hex() {
        uint64_t total_bits = bitlen_ + buflen_ * 8u;
        buf_[buflen_++] = 0x80;
        if (buflen_ > 56) {
            while (buflen_ < 64) buf_[buflen_++] = 0x00;
            transform(buf_);
            buflen_ = 0;
        }
        while (buflen_ < 56) buf_[buflen_++] = 0x00;
        for (int i = 7; i >= 0; --i) {
            buf_[buflen_++] = static_cast<uint8_t>((total_bits >> (i * 8)) & 0xffu);
        }
        transform(buf_);

        static constexpr char hex[] = "0123456789abcdef";
        std::string out(64, '0');
        for (int i = 0; i < 8; ++i) {
            for (int j = 0; j < 4; ++j) {
                const uint8_t byte = static_cast<uint8_t>((state_[i] >> ((3 - j) * 8)) & 0xffu);
                out[(i * 4 + j) * 2] = hex[(byte >> 4) & 0x0f];
                out[(i * 4 + j) * 2 + 1] = hex[byte & 0x0f];
            }
        }
        return out;
    }
};

struct DirLockGuard {
    std::string dir;
    bool locked = false;

    explicit DirLockGuard(std::string d) : dir(std::move(d)) {
        if (dir.empty()) return;
        ensure_parent_dir(dir);
        for (int i = 0; i < 15; ++i) {
            if (::mkdir(dir.c_str(), 0700) == 0) {
                locked = true;
                return;
            }
            if (errno != EEXIST) return;
            ::usleep(100000);
        }
        // Clear stale lock directory left behind by an unclean power loss/reboot.
        struct stat st {};
        if (::stat(dir.c_str(), &st) == 0 && ::time(nullptr) - st.st_mtime > 30) {
            ::rmdir(dir.c_str());
            if (::mkdir(dir.c_str(), 0700) == 0) locked = true;
        }
    }

    ~DirLockGuard() {
        if (locked) ::rmdir(dir.c_str());
    }
};

inline bool read_exact_at(int fd, off_t offset, uint8_t* dst, size_t len) {
    if (::lseek(fd, offset, SEEK_SET) < 0) return false;
    size_t got = 0;
    while (got < len) {
        const ssize_t n = ::read(fd, dst + got, len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

inline bool write_exact_at(int fd, off_t offset, const uint8_t* src, size_t len) {
    if (::lseek(fd, offset, SEEK_SET) < 0) return false;
    size_t put = 0;
    while (put < len) {
        const ssize_t n = ::write(fd, src + put, len - put);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        put += static_cast<size_t>(n);
    }
    if (::fsync(fd) != 0 && errno != EINVAL) return false;
    return true;
}

inline WirelessChip scan_buses_once(const MiscPaths& paths) {
    // 1. Check SDIO first (Realtek 024c:a822 or Unisoc 0000:0000 on 00053 boards)
    if (DIR* d = ::opendir(paths.sys_sdio.c_str())) {
        struct dirent* ent = nullptr;
        while ((ent = ::readdir(d)) != nullptr) {
            if (ent->d_name[0] == '.') continue;
            std::string vendor, device;
            const std::string base = paths.sys_sdio + "/" + ent->d_name;
            if (!read_small_text(base + "/vendor", vendor, 64)) continue;
            if (!read_small_text(base + "/device", device, 64)) continue;
            const std::string v = lower_hex_token(vendor);
            const std::string dev = lower_hex_token(device);
            if (v == "024c" && dev == "a822") {
                ::closedir(d);
                return WirelessChip::Realtek;
            }
            if (v == "0000" && dev == "0000") {
                ::closedir(d);
                return WirelessChip::Unisoc;
            }
        }
        ::closedir(d);
    }

    // 2. Check PCIe (Intel 7265 0x8086:0x095a on 0008 / 00052 boards)
    if (DIR* d = ::opendir(paths.sys_pci.c_str())) {
        struct dirent* ent = nullptr;
        while ((ent = ::readdir(d)) != nullptr) {
            if (ent->d_name[0] == '.') continue;
            std::string vendor, device;
            const std::string base = paths.sys_pci + "/" + ent->d_name;
            if (!read_small_text(base + "/vendor", vendor, 64)) continue;
            if (lower_hex_token(vendor) == "8086") {
                if (read_small_text(base + "/device", device, 64)) {
                    if (lower_hex_token(device) != "095a") continue;
                }
                ::closedir(d);
                return WirelessChip::Intel;
            }
        }
        ::closedir(d);
    }

    // 3. Fallback: USB Bluetooth radio (Intel 7265 BT 8087:0a2a)
    if (DIR* d = ::opendir(paths.sys_usb.c_str())) {
        struct dirent* ent = nullptr;
        while ((ent = ::readdir(d)) != nullptr) {
            if (ent->d_name[0] == '.') continue;
            std::string idv, idp;
            const std::string base = paths.sys_usb + "/" + ent->d_name;
            if (!read_small_text(base + "/idVendor", idv, 64)) continue;
            if (!read_small_text(base + "/idProduct", idp, 64)) continue;
            if (lower_hex_token(idv) == "8087" && lower_hex_token(idp) == "0a2a") {
                ::closedir(d);
                return WirelessChip::Intel;
            }
        }
        ::closedir(d);
    }

    return WirelessChip::Unknown;
}

}  // namespace detail

inline const char* chip_name(WirelessChip chip) {
    switch (chip) {
        case WirelessChip::Intel: return "intel";
        case WirelessChip::Realtek: return "realtek";
        case WirelessChip::Unisoc: return "unisoc";
        case WirelessChip::Unknown: return "unknown";
    }
    return "unknown";
}

inline MiscTarget target_for_chip(WirelessChip chip) {
    switch (chip) {
        case WirelessChip::Intel: return MiscTarget::Intel_Rev35f;
        case WirelessChip::Realtek:
        case WirelessChip::Unisoc: return MiscTarget::Mod00053;
        case WirelessChip::Unknown: return MiscTarget::None;
    }
    return MiscTarget::None;
}

/**
 * Base-board ("bp") model number from the stock pcba_ids driver output, e.g.
 * `"name": "bp", "struct_version": 2, "model": 53, ...` -> 53. 0 when absent or unreadable.
 */
inline int parse_pcba_bp_model(const std::string& text) {
    size_t pos = 0;
    while ((pos = text.find("\"name\"", pos)) != std::string::npos) {
        const size_t colon = text.find(':', pos);
        const size_t q1 = colon == std::string::npos ? std::string::npos : text.find('"', colon + 1);
        const size_t q2 = q1 == std::string::npos ? std::string::npos : text.find('"', q1 + 1);
        if (q2 == std::string::npos) return 0;
        const std::string name = text.substr(q1 + 1, q2 - q1 - 1);
        const size_t next = text.find("\"name\"", q2);
        if (name == "bp") {
            const std::string block = text.substr(q2, next == std::string::npos ? std::string::npos : next - q2);
            const size_t m = block.find("\"model\"");
            if (m == std::string::npos) return 0;
            const size_t c = block.find(':', m);
            if (c == std::string::npos) return 0;
            const int model = std::atoi(block.c_str() + c + 1);
            return (model > 0 && model < 1000) ? model : 0;
        }
        pos = q2;
    }
    return 0;
}

// YNDX-00053 -> 00053 profile, YNDX-00052 -> Intel profile. Early 0008 boards include TI variants
// that must not get the Intel profile, so 0008 (and anything unknown) is never guessed.
inline MiscTarget target_for_bp_model(int model) {
    if (model == 53) return MiscTarget::Mod00053;
    if (model == 52) return MiscTarget::Intel_Rev35f;
    return MiscTarget::None;
}

/**
 * Board profile the station needs: from the detected Wi-Fi/BT chip, or, when no chip is visible
 * (a wrong DTB such as the U-Boot `pvt` fallback leaves SDIO unpowered), from the board EEPROM.
 */
inline bool ti_amps_bound(const MiscPaths& paths);
inline bool ti_audio_board_detected(const MiscPaths& paths);
inline int ti_hw_rev_for_dt(const std::string& dt_id);

inline MiscTarget board_target(const MiscPaths& paths, WirelessChip chip) {
    // Only bound TAS5825M amplifiers (they answered on I2C) prove a TI board. Unbound SY6045S
    // alone is just a hint: a Silergy board whose amplifiers failed to probe looks the same.
    if (chip != WirelessChip::Realtek && chip != WirelessChip::Unisoc && ti_amps_bound(paths)) {
        return MiscTarget::Ti0008;
    }
    const MiscTarget by_chip = target_for_chip(chip);
    if (by_chip != MiscTarget::None || paths.pcba_ids_path.empty()) return by_chip;
    std::string text;
    if (!detail::read_small_text(paths.pcba_ids_path, text, 8192)) return MiscTarget::None;
    return target_for_bp_model(parse_pcba_bp_model(text));
}

inline const char* target_dt_id(MiscTarget target) {
    switch (target) {
        case MiscTarget::Intel_Rev35f: return "g12a_s905x2_rev35f";
        // Factory 00053 DTB (seen in a stock 00053 env and in known-good 00053 images). Stations
        // already running rev375f are left alone: dt_id_matches_target() compares the board class.
        case MiscTarget::Mod00053: return "g12a_s905x2_rev376f";
        // Latest TI-audio 0008 board DTB; dvt/pvt/rev3 can be chosen explicitly.
        case MiscTarget::Ti0008: return "g12a_s905x2_rev3f";
        case MiscTarget::None: return "";
    }
    return "";
}

inline const char* expected_sha256_for_target(MiscTarget target) {
    switch (target) {
        case MiscTarget::Intel_Rev35f: return kMiscIntel1MSha256;
        case MiscTarget::Mod00053: return kMisc000531MSha256;
        case MiscTarget::Ti0008: return "";
        case MiscTarget::None: return "";
    }
    return "";
}

inline std::string revision_id_for_target(MiscTarget target) {
    switch (target) {
        case MiscTarget::Intel_Rev35f: return "0008_00052";
        case MiscTarget::Mod00053: return "00053";
        case MiscTarget::Ti0008: return "0008_ti";
        case MiscTarget::None: return "";
    }
    return "";
}

inline int hw_rev_for_target(MiscTarget target) {
    switch (target) {
        case MiscTarget::Intel_Rev35f: return 4;
        case MiscTarget::Mod00053: return 5;
        case MiscTarget::Ti0008: return 3;
        case MiscTarget::None: return 0;
    }
    return 0;
}

/** Universal env-only command pinning `target`'s board (or none: factory env stays in force).
 *  For TI boards `dt_override` may pick another TI DTB (dvt/pvt/rev3/rev3f). */
inline std::string universal_command_for_target(MiscTarget target, const std::string& dt_override = "") {
    if (target == MiscTarget::None) return build_universal_misc_command();
    if (target == MiscTarget::Ti0008 && ti_hw_rev_for_dt(dt_override) > 0) {
        const std::string dt = dt_override.rfind("g12a_s905x2_", 0) == 0 ? dt_override : "g12a_s905x2_" + dt_override;
        return build_universal_misc_command(dt, ti_hw_rev_for_dt(dt));
    }
    if (target == MiscTarget::Mod00053 && dt_override == "g12a_s905x2_rev375f")
        return build_universal_misc_command(dt_override, hw_rev_for_target(target));
    return build_universal_misc_command(target_dt_id(target), hw_rev_for_target(target));
}

// "g12a_s905x2_rev3f" -> "rev3f"
inline std::string dt_variant(const std::string& dt_id) {
    static constexpr const char* kPrefix = "g12a_s905x2_";
    return dt_id.rfind(kPrefix, 0) == 0 ? dt_id.substr(std::strlen(kPrefix)) : dt_id;
}

// TI-audio 0008 DTBs and the hw_rev that goes with each (audio HAL mixer selection).
inline int ti_hw_rev_for_dt(const std::string& dt_id) {
    const std::string v = dt_variant(dt_id);
    if (v == "rev3f" || v == "rev3") return 3;
    if (v == "pvt") return 2;
    if (v == "dvt") return 1;
    return 0;
}

inline std::string revision_for_dt_id(const std::string& dt_id) {
    if (dt_id.empty()) return "unknown";
    if (dt_id.find("rev375f") != std::string::npos || dt_id.find("rev376f") != std::string::npos) {
        return "00053";
    }
    // Exact ids: "rev3" is a prefix of "rev35f", so substring matching cannot tell them apart.
    if (ti_hw_rev_for_dt(dt_id) > 0) return "0008_ti";
    if (dt_id.find("rev35f") != std::string::npos || dt_id.find("rev3f") != std::string::npos ||
        dt_id.find("rev30") != std::string::npos || dt_id.find("rev31") != std::string::npos ||
        dt_id.find("rev32") != std::string::npos || dt_id.find("rev33") != std::string::npos ||
        dt_id.find("rev34") != std::string::npos || dt_id.find("rev36") != std::string::npos ||
        dt_id.find("dvt") != std::string::npos || dt_id.find("pvt") != std::string::npos) {
        return "0008_00052";
    }
    return "unknown";
}

inline MiscTarget parse_misc_revision(const std::string& raw) {
    const std::string t = detail::lower_hex_token(raw);
    if (t == "0008" || t == "00052" || t == "0008_00052" || t == "0008/00052" ||
        t == "intel" || t == "intel_rev35f" || t == "rev35f" || t == "g12a_s905x2_rev35f") {
        return MiscTarget::Intel_Rev35f;
    }
    if (t == "0008_ti" || t == "0008ti" || t == "ti" || t == "rev3f" || t == "g12a_s905x2_rev3f") {
        return MiscTarget::Ti0008;
    }
    if (t == "00053" || t == "realtek" || t == "unisoc" || t == "00053_rev375f" ||
        t == "rev375f" || t == "g12a_s905x2_rev375f" || t == "00053_rev376f" ||
        t == "rev376f" || t == "g12a_s905x2_rev376f") {
        return MiscTarget::Mod00053;
    }
    return MiscTarget::None;
}

/**
 * Builds the exact verified 1 MiB (1,048,576 byte) misc partition image for `target`
 * and validates its SHA-256 checksum against the known-good digest before returning.
 */
inline bool build_verified_misc_image(MiscTarget target, std::vector<uint8_t>& out_img) {
    if (target == MiscTarget::None) return false;
    out_img.assign(kMiscImageSize, 0x00u);
    std::memcpy(out_img.data(), kMiscIntelHeader, kMiscHeaderSize);
    if (target == MiscTarget::Mod00053) {
        for (size_t i = 0; i < kMisc00053PatchCount; ++i) {
            const auto& p = kMisc00053Patch[i];
            if (p.offset < kMiscHeaderSize) {
                out_img[p.offset] = p.value;
            }
        }
    }
    const std::string got = detail::Sha256::digest_hex(out_img.data(), out_img.size());
    return got == expected_sha256_for_target(target);
}

/**
 * Detects physical Wi-Fi/BT hardware without trusting U-Boot/DTB board revision properties
 * (which are falsified if a mismatched misc image was flashed).
 */
inline WirelessChip detect_wireless_chip(const MiscPaths& paths, bool try_wifi_power = true) {
    WirelessChip chip = detail::scan_buses_once(paths);
    if (chip != WirelessChip::Unknown || !try_wifi_power) return chip;

    // A 00053 board booted under rev35f DTB never executes `/vendor/bin/wifi_power 1`
    // in init.amlogic.board.rc, leaving SDIO unpowered until toggled here.
    bool powered = false;
    if (paths.wifi_power_hook) {
        powered = paths.wifi_power_hook();
    } else if (!paths.wifi_power_bin.empty() && ::access(paths.wifi_power_bin.c_str(), X_OK) == 0) {
        const std::string cmd = paths.wifi_power_bin + " 1 >/dev/null 2>&1";
        powered = (std::system(cmd.c_str()) == 0);
    }
    if (!powered) return WirelessChip::Unknown;

    for (int i = 0; i < 6; ++i) {
        ::usleep(paths.wifi_power_hook ? 1000 : 180000);
        chip = detail::scan_buses_once(paths);
        if (chip != WirelessChip::Unknown) return chip;
    }
    return WirelessChip::Unknown;
}

inline std::string read_current_dt_id(const MiscPaths& paths) {
    if (!paths.override_dt_id.empty()) return detail::trim_ascii(paths.override_dt_id);

    std::string cmdline;
    if (detail::read_small_text(paths.proc_cmdline_path, cmdline, 8192)) {
        static constexpr const char* kKey = "androidboot.hardware.amlogic_dt_id=";
        const auto pos = cmdline.find(kKey);
        if (pos != std::string::npos) {
            const size_t val_start = pos + std::strlen(kKey);
            size_t val_end = cmdline.find_first_of(" \t\r\n", val_start);
            if (val_end == std::string::npos) val_end = cmdline.size();
            const std::string v = detail::trim_ascii(cmdline.substr(val_start, val_end - val_start));
            if (!v.empty()) return v;
        }
    }

#if defined(__ANDROID__)
    char prop_buf[PROP_VALUE_MAX] = {0};
    if (__system_property_get("ro.boot.hardware.amlogic_dt_id", prop_buf) > 0) {
        return detail::trim_ascii(prop_buf);
    }
#endif
    return "";
}

inline std::string read_loaded_dt_id(const MiscPaths& paths) {
    if (paths.loaded_dt_path.empty()) return "";
    std::string v;
    if (!detail::read_small_text(paths.loaded_dt_path, v, 256)) return "";
    v.erase(std::remove(v.begin(), v.end(), '\0'), v.end());
    return detail::trim_ascii(v);
}

namespace detail {

struct I2cAudioScan {
    bool tas_bound = false;
    int tas_total = 0;
    int tas_online = 0;
    int sy_total = 0;
    int sy_bound = 0;
};

inline I2cAudioScan scan_i2c_audio(const MiscPaths& paths) {
    I2cAudioScan r;
    if (paths.sys_i2c.empty()) return r;
    DIR* d = ::opendir(paths.sys_i2c.c_str());
    if (!d) return r;
    struct dirent* ent = nullptr;
    while ((ent = ::readdir(d)) != nullptr) {
        if (ent->d_name[0] == '.') continue;
        const std::string base = paths.sys_i2c + "/" + ent->d_name;
        std::string name;
        if (!detail::read_small_text(base + "/name", name, 64)) continue;
        name = detail::trim_ascii(name);
        const bool bound = detail::path_exists_plain(base + "/driver");
        if (name.rfind("tas5825", 0) == 0) {
            ++r.tas_total;
            if (bound) { ++r.tas_online; r.tas_bound = true; }
        }
        if (name.rfind("sy6045", 0) == 0) {
            ++r.sy_total;
            if (bound) ++r.sy_bound;
        }
    }
    ::closedir(d);
    return r;
}

}  // namespace detail

/** Early YNDX-0008 boards carry TI TAS5825M amplifiers instead of Silergy SY6045S: bound tas5825m
 *  devices (a TI DTB is loaded and the chips answered) prove it. */
inline bool ti_amps_bound(const MiscPaths& paths) {
    return detail::scan_i2c_audio(paths).tas_bound;
}

/** Strong signal, or the hint: under a Silergy DTB (rev35f) the sy6045s devices of a TI board stay
 *  unbound while the board EEPROM still says model 8. */
inline bool ti_audio_board_detected(const MiscPaths& paths) {
    const auto s = detail::scan_i2c_audio(paths);
    if (s.tas_bound) return true;
    if (s.sy_total >= 2 && s.sy_bound == 0 && !paths.pcba_ids_path.empty()) {
        std::string text;
        if (detail::read_small_text(paths.pcba_ids_path, text, 8192) && parse_pcba_bp_model(text) == 8) return true;
    }
    return false;
}

inline bool is_bt_hci_present(const MiscPaths& paths) {
    DIR* d = ::opendir(paths.sys_bluetooth.c_str());
    if (!d) return false;
    struct dirent* ent = nullptr;
    bool found = false;
    while ((ent = ::readdir(d)) != nullptr) {
        if (std::strncmp(ent->d_name, "hci", 3) == 0) {
            found = true;
            break;
        }
    }
    ::closedir(d);
    return found;
}

inline std::string query_bt_service_state(const MiscPaths& paths, const char* service_name) {
    if (!service_name) return "";
    if (paths.service_state_hook) {
        return detail::trim_ascii(paths.service_state_hook(service_name));
    }
    if (!paths.check_hal_services) return "";
#if defined(__ANDROID__)
    char buf[PROP_VALUE_MAX] = {0};
    const std::string prop = std::string("init.svc.") + service_name;
    if (__system_property_get(prop.c_str(), buf) > 0) {
        return detail::trim_ascii(buf);
    }
#else
    (void)paths;
#endif
    return "";
}

/**
 * Checks whether Bluetooth hardware is present for the detected wireless chip.
 * Realtek (UART H5 on /dev/ttyS1) and Unisoc (char device /dev/ttyBT0 via sprdbt_tty)
 * use Android vendor BT HALs in userspace and never create /sys/class/bluetooth/hci*.
 */
inline bool is_bt_hardware_present(const MiscPaths& paths, WirelessChip chip, bool dt_matches) {
    const bool has_hci = is_bt_hci_present(paths);
    const std::string btlinux_state = query_bt_service_state(paths, "btlinux-1.0");
    const std::string vendor_bt_state = query_bt_service_state(paths, "vendor.bluetooth-1-0");

    switch (chip) {
        case WirelessChip::Intel:
            if (!has_hci) return false;
            if (vendor_bt_state == "running") return false;
            return true;
        case WirelessChip::Unisoc: {
            const bool has_tty_bt0 = detail::path_exists_plain(paths.dev_tty_bt0);
            if (!has_hci && !has_tty_bt0) return false;
            if (btlinux_state == "running") return false;
            return true;
        }
        case WirelessChip::Realtek: {
            const bool has_uart_h5 = dt_matches && detail::path_exists_plain(paths.dev_tty_s1);
            if (!has_hci && !has_uart_h5) return false;
            if (btlinux_state == "running") return false;
            return true;
        }
        case WirelessChip::Unknown:
        default:
            return has_hci;
    }
}

inline bool dt_id_matches_target(MiscTarget target, const std::string& dt_id) {
    if (dt_id.empty() || target == MiscTarget::None) return true;
    const std::string rev = revision_for_dt_id(dt_id);
    if (target == MiscTarget::Intel_Rev35f) {
        return rev == "0008_00052";
    }
    if (target == MiscTarget::Mod00053) {
        return rev == "00053";
    }
    if (target == MiscTarget::Ti0008) {
        return rev == "0008_ti";
    }
    return true;
}

inline std::string resolve_misc_block_device(const MiscPaths& paths) {
    if (detail::path_exists_plain(paths.misc_block_by_name)) return paths.misc_block_by_name;
    if (detail::path_exists_plain(paths.misc_block_by_name_alt)) return paths.misc_block_by_name_alt;
    if (detail::path_exists_plain(paths.misc_block_fallback)) return paths.misc_block_fallback;
    return "";
}

// A consumed bootloader message can be blank even though the board profile was
// changed. Only restore an exact known profile. Never replay a saved boot command.
inline MiscTarget saved_misc_target(const std::string& dt) {
    if (dt == target_dt_id(MiscTarget::Intel_Rev35f)) return MiscTarget::Intel_Rev35f;
    if (dt == target_dt_id(MiscTarget::Mod00053) || dt == "g12a_s905x2_rev375f")
        return MiscTarget::Mod00053;
    if (dt.rfind("g12a_s905x2_", 0) == 0 && ti_hw_rev_for_dt(dt) > 0) return MiscTarget::Ti0008;
    return MiscTarget::None;
}

namespace detail {
inline bool read_misc_backup(const std::string& path, std::vector<uint8_t>& data) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return false;
    struct stat st {};
    data.resize(kMiscImageSize);
    const bool ok = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
        st.st_size == static_cast<off_t>(data.size()) && read_exact_at(fd, 0, data.data(), data.size());
    ::close(fd);
    return ok;
}

inline std::string profile_record(const std::string& dt, const std::vector<uint8_t>& image) {
    const std::string binding = dt + ":" + Sha256::digest_hex(image.data(), image.size());
    return dt + "\n" + Sha256::digest_hex(reinterpret_cast<const uint8_t*>(binding.data()), binding.size()) + "\n";
}

inline std::string restore_profile(const MiscPaths& paths, bool& from_image) {
    from_image = false;
    std::vector<uint8_t> saved;
    if (!read_misc_backup(paths.backup_path, saved)) return {};
    const std::string side = paths.backup_path + ".profile";
    struct stat st {};
    if (::lstat(side.c_str(), &st) == 0) {
        if (!S_ISREG(st.st_mode) || st.st_size > 128) return {};
        std::string record;
        if (!read_small_text(side, record, 129)) return {};
        const auto dt = record.substr(0, record.find('\n'));
        if (saved_misc_target(dt) == MiscTarget::None || record != profile_record(dt, saved)) return {};
        return dt;
    }
    if (errno != ENOENT) return {};
    // Older builds stored no profile. Recognize only exact OpenStation templates.
    const auto info = inspect_misc_block(saved.data(), saved.size());
    const auto target = saved_misc_target(info.dt_id);
    if (target == MiscTarget::None) return {};
    std::vector<uint8_t> known(kBcbBlockSize);
    if (info.kind == MiscKind::Universal) {
        if (!write_bcb_command(known, universal_command_for_target(target, info.dt_id))) return {};
    } else if (info.kind == MiscKind::Legacy) {
        if (!build_verified_misc_image(target, known)) return {};
    } else return {};
    if (std::memcmp(known.data(), saved.data(), kBcbBlockSize) != 0) return {};
    from_image = true;
    return info.dt_id;
}

inline bool save_profile_once(const MiscPaths& paths, const MiscRepairReport& report,
                              const std::vector<uint8_t>& original) {
    if (!report.wifi_ok || saved_misc_target(report.loaded_dt_id) == MiscTarget::None ||
        report.loaded_dt_id != report.current_dt_id) return true;
    std::string link;
    if (!read_small_text(paths.sys_net + "/wlan0/operstate", link, 32) || trim_ascii(link) != "up")
        return true;
    const auto file = paths.backup_path + ".profile";
    if (!report.backup_created) {
        struct stat st {};
        if (::lstat(file.c_str(), &st) == 0) {
            bool from_image = false;
            return !restore_profile(paths, from_image).empty();
        }
        // Do not replace a historical snapshot that already identifies a board.
        if (errno != ENOENT || inspect_misc_block(original.data(), original.size()).kind != MiscKind::Empty)
            return true;
    }
    const auto record = profile_record(report.loaded_dt_id, original);
    const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    const bool ok = write_exact_at(fd, 0, reinterpret_cast<const uint8_t*>(record.data()), record.size());
    ::close(fd);
    bool from_image = false;
    if (ok && restore_profile(paths, from_image) == report.loaded_dt_id) return true;
    ::unlink(file.c_str());
    return false;
}
} // namespace detail

inline std::string identify_misc_revision_from_bytes(const uint8_t* data, size_t len) {
    if (!data || len < kMiscImageSize) return "unknown";
    const std::string sha = detail::Sha256::digest_hex(data, kMiscImageSize);
    if (sha == kMiscIntel1MSha256) return "0008_00052";
    if (sha == kMisc000531MSha256) return "00053";
    const MiscInfo info = inspect_misc_block(data, len);
    if (info.kind == MiscKind::Universal) {
        return info.dt_id.empty() ? "universal" : revision_for_dt_id(info.dt_id);
    }
    if (info.kind == MiscKind::Legacy && !info.dt_id.empty()) {
        return revision_for_dt_id(info.dt_id);
    }
    return "unknown";
}

/**
 * Strictly read-only diagnostic check for Wi-Fi, Bluetooth, DTB revision, and existing misc bytes.
 * Never opens /dev/block/.../misc for writing or triggers reboots.
 */
inline MiscRepairReport diagnose_misc_status(const MiscPaths& paths = MiscPaths{}, bool allow_power_up = false) {
    MiscRepairReport report;
    std::unique_ptr<detail::DirLockGuard> lock;
    if (allow_power_up) {
        lock = std::make_unique<detail::DirLockGuard>(paths.lock_dir_path);
    }
    report.wifi_ok = detail::path_exists_plain(paths.sys_net + "/wlan0");
    report.current_dt_id = read_current_dt_id(paths);
    report.loaded_dt_id = read_loaded_dt_id(paths);
    report.current_revision = revision_for_dt_id(report.current_dt_id);
    report.ti_audio = ti_audio_board_detected(paths);

    const WirelessChip initial_chip = detail::scan_buses_once(paths);
    const bool initial_dt_matches = dt_id_matches_target(board_target(paths, initial_chip), report.current_dt_id);
    const bool initial_bt_ok = is_bt_hardware_present(paths, initial_chip, initial_dt_matches);
    const bool probe_bus = allow_power_up && (initial_chip == WirelessChip::Unknown) &&
                           (!report.wifi_ok || !initial_bt_ok);
    report.chip = probe_bus ? detect_wireless_chip(paths, true) : initial_chip;
    report.target = board_target(paths, report.chip);
    report.target_dt_id = target_dt_id(report.target);
    report.recommended_revision = revision_id_for_target(report.target);
    report.dt_matches = dt_id_matches_target(report.target, report.current_dt_id);
    report.bt_ok = is_bt_hardware_present(paths, report.chip, report.dt_matches);
    report.block_device = resolve_misc_block_device(paths);

    report.restore_dt_id = detail::restore_profile(paths, report.restore_from_image);
    report.current_misc_revision = "unknown";
    if (!report.block_device.empty()) {
        int fd = ::open(report.block_device.c_str(), O_RDONLY);
        if (fd >= 0) {
            std::vector<uint8_t> cur(kMiscImageSize, 0x00u);
            if (detail::read_exact_at(fd, 0, cur.data(), cur.size())) {
                report.misc_readable = true;
                report.current_misc_revision = identify_misc_revision_from_bytes(cur.data(), cur.size());
                const MiscInfo info = inspect_misc_block(cur.data(), cur.size());
                report.misc_kind = misc_kind_name(info.kind);
                if (info.kind == MiscKind::Legacy) report.legacy_misc_serial = info.serial;
                if (report.target != MiscTarget::None) {
                    report.flash_matched_target = (report.current_misc_revision == report.recommended_revision);
                }
            }
            ::close(fd);
        }
    }

    report.needs_repair = (!report.wifi_ok || !report.bt_ok || !report.dt_matches);
    report.action = MiscRepairAction::NoOp;
    if (!report.wifi_ok && !report.bt_ok) {
        report.detail = "Wi-Fi и Bluetooth не работают";
    } else if (!report.wifi_ok) {
        report.detail = "Wi-Fi адаптер (wlan0) не найден";
    } else if (!report.bt_ok) {
        report.detail = "Bluetooth адаптер не обнаружен или конфликт BT HAL";
    } else if (!report.dt_matches && report.target == MiscTarget::Ti0008) {
        report.detail = "Плата ранней 0008 с усилителями TI, а профиль платы " + report.current_dt_id +
                        " — для Silergy: звука не будет. Нужен профиль «0008 (TI)»";
    } else if (!report.dt_matches) {
        report.detail = "Текущий DTB не совпадает с обнаруженным беспроводным чипом";
    } else if (report.ti_audio && report.target != MiscTarget::Ti0008) {
        report.detail = "Усилители Silergy не отвечают. Это не подтверждает наличие TI. Не меняйте профиль только из-за отсутствия звука.";
    } else {
        report.detail = "Wi-Fi, Bluetooth и DTB ревизии работают штатно";
    }
    return report;
}

namespace detail {

inline bool commit_misc_image_with_backup_and_verify(
    int fd,
    const MiscPaths& paths,
    const std::vector<uint8_t>& current_buf,
    const std::vector<uint8_t>& target_buf,
    const char* write_err,
    const char* verify_err,
    const char* rollback_err,
    MiscRepairReport& report) {
    // Preserve first-time backup of original misc before overwriting.
    struct stat backup_stat {};
    if (!paths.backup_path.empty() && ::lstat(paths.backup_path.c_str(), &backup_stat) != 0 && errno == ENOENT) {
        ensure_parent_dir(paths.backup_path);
        const std::string btmp = paths.backup_path + ".tmp." + std::to_string(::getpid());
        int bfd = ::open(btmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (bfd >= 0) {
            if (write_exact_at(bfd, 0, current_buf.data(), current_buf.size())) {
                ::close(bfd);
                if (::rename(btmp.c_str(), paths.backup_path.c_str()) == 0) {
                    report.backup_created = true;
                } else {
                    ::unlink(btmp.c_str());
                }
            } else {
                ::close(bfd);
                ::unlink(btmp.c_str());
            }
        }
    }

    if (!paths.backup_path.empty()) {
        std::vector<uint8_t> backup;
        if (!read_misc_backup(paths.backup_path, backup) ||
            (report.backup_created && backup != current_buf) || !save_profile_once(paths, report, backup)) {
            report.action = MiscRepairAction::Failed;
            report.detail = "Не удалось проверить резервную копию misc. Запись отменена.";
            return false;
        }
    }

    // Only the bootloader message changes. Preserve live slot metadata after it.
    std::array<uint8_t, kBcbBlockSize> before{};
    if (!read_exact_at(fd, 0, before.data(), before.size()) ||
        std::memcmp(before.data(), current_buf.data(), before.size()) != 0) {
        report.action = MiscRepairAction::Failed;
        report.detail = "Состояние misc изменилось. Запись отменена.";
        return false;
    }
    if (!write_exact_at(fd, 0, target_buf.data(), kBcbBlockSize)) {
        report.action = MiscRepairAction::Failed;
        std::vector<uint8_t> original(kBcbBlockSize);
        const bool restored = write_exact_at(fd, 0, current_buf.data(), original.size()) &&
            read_exact_at(fd, 0, original.data(), original.size()) &&
            !std::memcmp(original.data(), current_buf.data(), original.size());
        report.detail = restored ? write_err : rollback_err;
        return false;
    }

    std::vector<uint8_t> verify_buf(kBcbBlockSize, 0x00u);
    if (!read_exact_at(fd, 0, verify_buf.data(), verify_buf.size()) ||
        std::memcmp(verify_buf.data(), target_buf.data(), kBcbBlockSize) != 0) {
        const bool rb_ok = write_exact_at(fd, 0, current_buf.data(), kBcbBlockSize) &&
            read_exact_at(fd, 0, verify_buf.data(), kBcbBlockSize) &&
            !std::memcmp(verify_buf.data(), current_buf.data(), kBcbBlockSize);
        report.action = MiscRepairAction::Failed;
        report.detail = rb_ok ? verify_err : rollback_err;
        return false;
    }
    return true;
}

inline void write_verified_misc_image_internal(
    MiscTarget target,
    MiscRepairReport& report,
    const MiscPaths& paths,
    bool allow_reboot,
    bool use_reboot_guard,
    bool reboot_if_already_matching,
    const std::function<void()>& reboot_hook,
    const std::string& dt_override = "") {
    if (target == MiscTarget::None) {
        report.action = MiscRepairAction::Failed;
        report.detail = "Unsupported misc target";
        return;
    }

    report.block_device = resolve_misc_block_device(paths);
    if (report.block_device.empty()) {
        report.action = MiscRepairAction::Failed;
        report.detail = "misc block device not found";
        return;
    }

    int fd = ::open(report.block_device.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        report.action = MiscRepairAction::Failed;
        report.detail = "Failed to open misc block device for read/write";
        return;
    }

    struct stat bst {};
    if (::fstat(fd, &bst) == 0 && S_ISBLK(bst.st_mode)) {
#if defined(__linux__) && defined(BLKGETSIZE64)
        uint64_t blk_bytes = 0;
        if (::ioctl(fd, BLKGETSIZE64, &blk_bytes) == 0 && blk_bytes < kMiscImageSize) {
            ::close(fd);
            report.action = MiscRepairAction::Failed;
            report.detail = "misc block device is smaller than 1 MiB";
            return;
        }
#endif
    }

    std::vector<uint8_t> current_buf(kMiscImageSize, 0x00u);
    if (!read_exact_at(fd, 0, current_buf.data(), current_buf.size())) {
        ::close(fd);
        report.action = MiscRepairAction::Failed;
        report.detail = "Failed to read existing misc block";
        return;
    }

    if (inspect_misc_block(current_buf.data(), current_buf.size()).kind == MiscKind::Other) {
        ::close(fd);
        report.action = MiscRepairAction::Failed;
        report.detail = "В misc обнаружена служебная команда. Запись отменена.";
        return;
    }

    // Universal env-only command: U-Boot keeps the station's own serial/MAC (keyman) and boot
    // modes; only the 2 KiB bootloader message changes, the A/B control block after it is kept.
    std::vector<uint8_t> target_img = current_buf;
    if (!write_bcb_command(target_img, universal_command_for_target(target, dt_override))) {
        ::close(fd);
        report.action = MiscRepairAction::Failed;
        report.detail = "Failed to build universal misc command";
        return;
    }

    if (std::memcmp(current_buf.data(), target_img.data(), kMiscImageSize) == 0) {
        report.flash_matched_target = true;
        report.current_misc_revision = revision_id_for_target(target);
        ::close(fd);
        if (allow_reboot && reboot_if_already_matching) {
            report.action = MiscRepairAction::UpdatedAndReboot;
            report.detail = "misc already matches selected revision; scheduling reboot";
            if (reboot_hook) {
                reboot_hook();
            }
            return;
        }
        report.action = MiscRepairAction::NoOp;
        report.detail = "Existing misc already matches verified hardware target";
        return;
    }

    if (!detail::commit_misc_image_with_backup_and_verify(
            fd, paths, current_buf, target_img,
            "Failed writing target misc image",
            "misc write verification failed; rolled back",
            "misc write verification failed; rollback failed",
            report)) {
        ::close(fd);
        return;
    }
    ::close(fd);
    ::sync();
    report.wrote_flash = true;
    report.current_misc_revision = revision_id_for_target(target);

    if (!allow_reboot) {
        report.action = MiscRepairAction::UpdatedNoReboot;
        report.detail = "misc updated for " + revision_id_for_target(target) + " (reboot required)";
        return;
    }

    if (use_reboot_guard) {
        const std::string guard_key = std::string(chip_name(report.chip)) + ":" +
                                      (report.current_dt_id.empty() ? "unknown" : report.current_dt_id) +
                                      "->" + report.target_dt_id;
        std::string prev_guard;
        if (!paths.guard_state_path.empty()) {
            read_small_text(paths.guard_state_path, prev_guard, 512);
            prev_guard = trim_ascii(prev_guard);
        }
        if (!prev_guard.empty() && prev_guard == guard_key) {
            report.reboot_suppressed_by_guard = true;
            report.action = MiscRepairAction::UpdatedNoReboot;
            report.detail = "misc updated, but auto-reboot suppressed (already attempted for " + guard_key + ")";
            return;
        }
        if (!paths.guard_state_path.empty()) {
            ensure_parent_dir(paths.guard_state_path);
            write_text_file(paths.guard_state_path, guard_key + "\n");
        }
    } else if (!paths.guard_state_path.empty()) {
        ::unlink(paths.guard_state_path.c_str());
    }

    report.action = MiscRepairAction::UpdatedAndReboot;
    report.detail = "misc updated for " + revision_id_for_target(target) + "; scheduling reboot";
    if (reboot_hook) {
        reboot_hook();
    }
}

}  // namespace detail

/**
 * Flashes an explicitly user-selected misc revision (0008/00052 or 00053) with SHA-256
 * verification, backup, and byte-exact readback validation.
 */
inline MiscRepairReport flash_verified_misc_target(
    MiscTarget explicit_target,
    const MiscPaths& paths = MiscPaths{},
    bool allow_reboot = false,
    const std::function<void()>& reboot_hook = nullptr,
    const std::string& dt_override = "",
    bool restoring = false) {
    MiscRepairReport report;
    detail::DirLockGuard lock(paths.lock_dir_path);
    if (!paths.lock_dir_path.empty() && !lock.locked) {
        report.target = explicit_target;
        report.action = MiscRepairAction::Failed;
        report.detail = "Another misc repair operation is already in progress";
        return report;
    }

    report.loaded_dt_id = read_loaded_dt_id(paths);
    if (restoring) {
        const auto saved = detail::restore_profile(paths, report.restore_from_image);
        if (saved.empty() || saved != dt_override || saved_misc_target(saved) != explicit_target) {
            report.action = MiscRepairAction::Failed;
            report.detail = "Сохранённый профиль не найден или изменился. Обновите диагностику.";
            return report;
        }
        if (report.loaded_dt_id == saved && read_current_dt_id(paths) == saved) {
            report.detail = "Сохранённый профиль уже активен.";
            return report;
        }
    }
    report.chip = detect_wireless_chip(paths, false);
    report.target = explicit_target;
    report.target_dt_id = (explicit_target == MiscTarget::Ti0008 && ti_hw_rev_for_dt(dt_override) > 0)
                              ? (dt_override.rfind("g12a_s905x2_", 0) == 0 ? dt_override : "g12a_s905x2_" + dt_override)
                              : target_dt_id(explicit_target);
    if (restoring) report.target_dt_id = dt_override;
    const MiscTarget board = board_target(paths, report.chip);
    report.recommended_revision = revision_id_for_target(board);
    report.current_dt_id = read_current_dt_id(paths);
    report.current_revision = revision_for_dt_id(report.current_dt_id);
    report.wifi_ok = detail::path_exists_plain(paths.sys_net + "/wlan0");
    report.dt_matches = dt_id_matches_target(explicit_target, report.current_dt_id);
    const bool chip_dt_matches = dt_id_matches_target(board, report.current_dt_id);
    report.bt_ok = is_bt_hardware_present(paths, report.chip, chip_dt_matches);
    report.needs_repair = (!report.wifi_ok || !report.bt_ok || !report.dt_matches);

    detail::write_verified_misc_image_internal(
        explicit_target, report, paths, allow_reboot,
        /*use_reboot_guard=*/false,
        /*reboot_if_already_matching=*/allow_reboot,
        reboot_hook, dt_override);
    return report;
}

/**
 * Replaces an old (legacy) misc image — hard-coded `setenv bootargs` with a template serial —
 * by the universal env-only command, keeping the board the legacy image pinned. Only acts on a
 * legacy block; empty/universal/other misc is left untouched. Never reboots on its own.
 */
inline MiscRepairReport convert_legacy_misc_to_universal(const MiscPaths& paths = MiscPaths{}) {
    MiscRepairReport report;
    detail::DirLockGuard lock(paths.lock_dir_path);
    if (!paths.lock_dir_path.empty() && !lock.locked) {
        report.action = MiscRepairAction::Failed;
        report.detail = "Another misc repair operation is already in progress";
        return report;
    }
    report.block_device = resolve_misc_block_device(paths);
    if (report.block_device.empty()) {
        report.action = MiscRepairAction::Failed;
        report.detail = "misc block device not found";
        return report;
    }
    int fd = ::open(report.block_device.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        report.action = MiscRepairAction::Failed;
        report.detail = "Failed to open misc block device for read/write";
        return report;
    }
    std::vector<uint8_t> current_buf(kMiscImageSize, 0x00u);
    if (!detail::read_exact_at(fd, 0, current_buf.data(), current_buf.size())) {
        ::close(fd);
        report.action = MiscRepairAction::Failed;
        report.detail = "Failed to read existing misc block";
        return report;
    }
    const MiscInfo info = inspect_misc_block(current_buf.data(), current_buf.size());
    report.misc_kind = misc_kind_name(info.kind);
    if (info.kind != MiscKind::Legacy) {
        ::close(fd);
        report.action = MiscRepairAction::NoOp;
        report.detail = "misc is not a legacy image; untouched";
        return report;
    }
    report.legacy_misc_serial = info.serial;
    const std::string rev = revision_for_dt_id(info.dt_id);
    report.target = (rev == "0008_00052") ? MiscTarget::Intel_Rev35f
                  : (rev == "00053") ? MiscTarget::Mod00053 : MiscTarget::None;
    // Keep the exact DTB the legacy image booted (e.g. rev375f vs rev376f), only the format changes.
    if (report.target != MiscTarget::None) {
        report.target_dt_id = is_safe_dt_token(info.dt_id) ? info.dt_id : target_dt_id(report.target);
    }
    const std::string keep_cmd = report.target == MiscTarget::None
        ? build_universal_misc_command()
        : build_universal_misc_command(report.target_dt_id, hw_rev_for_target(report.target));

    std::vector<uint8_t> target_img = current_buf;
    if (!write_bcb_command(target_img, keep_cmd) ||
        !detail::commit_misc_image_with_backup_and_verify(
            fd, paths, current_buf, target_img,
            "Failed writing universal misc",
            "misc write verification failed; rolled back",
            "misc write verification failed; rollback failed",
            report)) {
        ::close(fd);
        if (report.action != MiscRepairAction::Failed) {
            report.action = MiscRepairAction::Failed;
            report.detail = "Failed to build universal misc command";
        }
        return report;
    }
    ::close(fd);
    ::sync();
    report.wrote_flash = true;
    report.misc_kind = "universal";
    report.current_misc_revision = report.target == MiscTarget::None ? "universal" : revision_id_for_target(report.target);
    report.action = MiscRepairAction::UpdatedNoReboot;
    report.detail = "Legacy misc replaced by universal command (applied on next reboot)";
    return report;
}

/**
 * Inspects physical Wi-Fi/BT buses, runtime wlan0/hci state, and kernel DT ID; if a wrong
 * misc partition is preventing wireless hardware from initializing cleanly, backs up existing
 * misc (first 1 MiB) and writes + readback-verifies the exact hardware-matched 1 MiB image.
 */
inline MiscRepairReport auto_repair_misc_if_needed(
    const MiscPaths& paths = MiscPaths{},
    bool allow_reboot = false,
    bool force = false,
    const std::function<void()>& reboot_hook = nullptr) {
    MiscRepairReport report;
    detail::DirLockGuard lock(paths.lock_dir_path);
    if (!paths.lock_dir_path.empty() && !lock.locked) {
        report.action = MiscRepairAction::Failed;
        report.detail = "Another misc repair operation is already in progress";
        return report;
    }

    report.chip = detect_wireless_chip(paths, true);
    report.target = board_target(paths, report.chip);
    report.target_dt_id = target_dt_id(report.target);
    report.recommended_revision = revision_id_for_target(report.target);
    report.current_dt_id = read_current_dt_id(paths);
    report.current_revision = revision_for_dt_id(report.current_dt_id);
    report.wifi_ok = detail::path_exists_plain(paths.sys_net + "/wlan0");
    report.dt_matches = dt_id_matches_target(report.target, report.current_dt_id);
    report.bt_ok = is_bt_hardware_present(paths, report.chip, report.dt_matches);
    report.needs_repair = (!report.wifi_ok || !report.bt_ok || !report.dt_matches);

    if (report.target == MiscTarget::None) {
        report.action = MiscRepairAction::NoOp;
        report.detail = "Board not identified (no Wi-Fi/BT chip, no EEPROM model); misc untouched";
        return report;
    }
    // The TI profile changes the audio board, not Wi-Fi: only the user applies it (web panel/flasher).
    if (report.target == MiscTarget::Ti0008) {
        report.action = MiscRepairAction::NoOp;
        report.detail = "TI audio board: misc left for the user to confirm";
        return report;
    }

    if (!force && report.dt_matches) {
        if (!paths.guard_state_path.empty() && report.wifi_ok && report.bt_ok) {
            ::unlink(paths.guard_state_path.c_str());
        }
        report.action = MiscRepairAction::NoOp;
        report.detail = (report.wifi_ok && report.bt_ok)
                            ? "Wi-Fi, Bluetooth, and kernel DTB match detected hardware"
                            : "Kernel DTB already matches detected hardware; misc untouched";
        return report;
    }

    detail::write_verified_misc_image_internal(
        report.target, report, paths, allow_reboot,
        /*use_reboot_guard=*/true,
        /*reboot_if_already_matching=*/false,
        reboot_hook);
    return report;
}

/**
 * Ensures an existing `uboot-command` block in misc specifies `jtag=disable` in its
 * `bootargs` so U-Boot keeps `/jtag/status = "disabled"` and kernel `jtag` (`apao`)
 * cannot claim `gpio-503` (SY6045S `reset-gpios`). Blank/non-uboot misc partitions
 * are left untouched. Never triggers an automatic reboot.
 */
inline MiscRepairReport ensure_misc_jtag_disabled(const MiscPaths& paths = MiscPaths{}) {
    MiscRepairReport report;
    detail::DirLockGuard lock(paths.lock_dir_path);
    if (!paths.lock_dir_path.empty() && !lock.locked) {
        report.action = MiscRepairAction::Failed;
        report.detail = "Another misc repair operation is already in progress";
        return report;
    }

    report.block_device = resolve_misc_block_device(paths);
    if (report.block_device.empty()) {
        report.action = MiscRepairAction::NoOp;
        report.detail = "misc block device not found";
        return report;
    }

    int fd = ::open(report.block_device.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        report.action = MiscRepairAction::Failed;
        report.detail = "Failed to open misc block device for read/write";
        return report;
    }

    struct stat bst {};
    if (::fstat(fd, &bst) == 0 && S_ISBLK(bst.st_mode)) {
#if defined(__linux__) && defined(BLKGETSIZE64)
        uint64_t blk_bytes = 0;
        if (::ioctl(fd, BLKGETSIZE64, &blk_bytes) == 0 && blk_bytes < kMiscImageSize) {
            ::close(fd);
            report.action = MiscRepairAction::Failed;
            report.detail = "misc block device is smaller than 1 MiB";
            return report;
        }
#endif
    }

    std::vector<uint8_t> hdr(kMiscHeaderSize, 0x00u);
    if (!detail::read_exact_at(fd, 0, hdr.data(), hdr.size())) {
        ::close(fd);
        report.action = MiscRepairAction::Failed;
        report.detail = "Failed to read misc header";
        return report;
    }

    if (std::memcmp(hdr.data(), "uboot-command\0", 14) != 0) {
        ::close(fd);
        report.action = MiscRepairAction::NoOp;
        report.detail = "misc does not contain uboot-command; untouched";
        return report;
    }

    std::string cmd(reinterpret_cast<const char*>(hdr.data() + 64), 1549u - 64u);
    size_t nul = cmd.find('\0');
    if (nul != std::string::npos) cmd.resize(nul);
    if (cmd.empty()) {
        ::close(fd);
        report.action = MiscRepairAction::NoOp;
        report.detail = "misc uboot-command is empty; untouched";
        return report;
    }

    auto has_jtag_param = [&]() -> bool {
        size_t pos = 0;
        while ((pos = cmd.find("jtag=", pos)) != std::string::npos) {
            if (pos == 0 || cmd[pos - 1] == ' ' || cmd[pos - 1] == '"' || cmd[pos - 1] == ';') {
                return true;
            }
            pos += 5;
        }
        return false;
    };
    if (has_jtag_param()) {
        ::close(fd);
        report.flash_matched_target = true;
        report.action = MiscRepairAction::NoOp;
        report.detail = "misc bootargs already contains jtag parameter";
        return report;
    }

    static constexpr const char* kSetBootargsPrefix = "setenv bootargs \"";
    const size_t ba_pos = cmd.find(kSetBootargsPrefix);
    if (ba_pos == std::string::npos) {
        ::close(fd);
        report.action = MiscRepairAction::NoOp;
        report.detail = "misc uboot-command lacks setenv bootargs quotes; untouched";
        return report;
    }
    const size_t ba_content = ba_pos + std::strlen(kSetBootargsPrefix);
    const size_t ba_end = cmd.find('"', ba_content);
    const size_t hw_pos = cmd.find("androidboot.hardware=amlogic", ba_content);
    const size_t insert_pos =
        (hw_pos != std::string::npos && (ba_end == std::string::npos || hw_pos < ba_end))
            ? hw_pos
            : ba_content;
    cmd.insert(insert_pos, "jtag=disable ");
    if (cmd.size() + 1 > (1549u - 64u)) {
        ::close(fd);
        report.action = MiscRepairAction::Failed;
        report.detail = "Patched uboot-command exceeds 1484-byte slot";
        return report;
    }

    std::vector<uint8_t> current_buf(kMiscImageSize, 0x00u);
    if (!detail::read_exact_at(fd, 0, current_buf.data(), current_buf.size())) {
        ::close(fd);
        report.action = MiscRepairAction::Failed;
        report.detail = "Failed to read full misc block before patching";
        return report;
    }

    std::vector<uint8_t> patched_buf = current_buf;
    std::memset(patched_buf.data() + 64, 0, 1549u - 64u);
    std::memcpy(patched_buf.data() + 64, cmd.data(), cmd.size());

    if (!detail::commit_misc_image_with_backup_and_verify(
            fd, paths, current_buf, patched_buf,
            "Failed writing jtag=disable misc image",
            "misc jtag patch verification failed; rolled back",
            "misc jtag patch verification failed; rollback failed",
            report)) {
        ::close(fd);
        return report;
    }

    ::close(fd);
    ::sync();
    report.wrote_flash = true;
    report.action = MiscRepairAction::UpdatedNoReboot;
    report.detail = "Injected jtag=disable into misc bootargs (takes effect on next reboot)";
    return report;
}

}  // namespace openstation::hw
