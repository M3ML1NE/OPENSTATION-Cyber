#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

/**
 * Universal misc for Yandex Station Max (g12a / S905X2 U-Boot).
 *
 * The stock U-Boot builds the full kernel cmdline itself (`storeargs` + `cmdline_keys`): the real
 * serial/MAC come from the keyman store, board revision and DTB from env `hw_rev` / `aml_dt`.
 * `preboot` runs `bcb uboot-command` once and the bootloader clears misc afterwards, so misc only
 * needs to adjust env and `saveenv` — never a hard-coded `setenv bootargs` (that leaked one
 * template serial to every station, dropped the MAC, forced a board revision and bypassed the
 * recovery / factory-reset boot modes).
 *
 * `avb2 1` + `lock 10000000` (unlocked) is the verified combination: with the OpenStation vbmeta
 * (flags=2, verification disabled) U-Boot passes the AVB args and the device boots "orange".
 */
namespace openstation::hw {

constexpr size_t kBcbBlockSize = 2048;     // only this block is rewritten; A/B control lives at 2048+
constexpr size_t kBcbCommandOffset = 64;   // "recovery" field of the bootloader message
constexpr size_t kBcbCommandMax = 768 - 1; // stock field size minus terminator

constexpr const char* kUniversalMiscPrefix =
    "setenv silent 0;setenv lock 10000000;setenv avb2 1;setenv jtag disable;";

inline bool is_safe_dt_token(const std::string& s) {
    if (s.empty() || s.size() > 48) return false;
    for (char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

/**
 * Builds the U-Boot command. Without a board override the factory `aml_dt`/`hw_rev` stay in force
 * (safe for every revision incl. early TI 0008); with one, both the kernel DTB and Android's
 * `ro.boot.hardware.*` follow the given board.
 */
inline std::string build_universal_misc_command(const std::string& aml_dt = "", int hw_rev = 0) {
    std::string cmd = kUniversalMiscPrefix;
    if (is_safe_dt_token(aml_dt) && hw_rev > 0 && hw_rev < 100) {
        cmd += "setenv aml_dt " + aml_dt + ";setenv hw_rev " + std::to_string(hw_rev) + ";";
    }
    cmd += "saveenv;";
    return cmd;
}

/** Writes "uboot-command" + `cmd` into the first 2 KiB of `buf` (rest of `buf` untouched). */
inline bool write_bcb_command(std::vector<uint8_t>& buf, const std::string& cmd) {
    if (buf.size() < kBcbBlockSize || cmd.empty() || cmd.size() > kBcbCommandMax) return false;
    std::memset(buf.data(), 0, kBcbBlockSize);
    static constexpr char kTag[] = "uboot-command";
    std::memcpy(buf.data(), kTag, sizeof(kTag) - 1);
    std::memcpy(buf.data() + kBcbCommandOffset, cmd.data(), cmd.size());
    return true;
}

enum class MiscKind {
    Empty,      // no pending uboot-command (normal state after the bootloader consumed it)
    Universal,  // env-only command (this module)
    Legacy,     // old image: hard-coded `setenv bootargs "..."` + bootm
    Other,      // something else (recovery/fastboot BCB etc.) — never touched
};

struct MiscInfo {
    MiscKind kind = MiscKind::Empty;
    std::string command;
    std::string dt_id;    // board the command pins (aml_dt or legacy amlogic_dt_id), if any
    std::string serial;   // legacy only: serial hard-coded into bootargs
};

inline std::string extract_token_after(const std::string& s, const std::string& key) {
    const size_t p = s.find(key);
    if (p == std::string::npos) return "";
    const size_t v = p + key.size();
    const size_t e = s.find_first_of(" \t\r\n\";", v);
    return s.substr(v, (e == std::string::npos ? s.size() : e) - v);
}

inline MiscInfo inspect_misc_block(const uint8_t* data, size_t len) {
    MiscInfo info;
    if (!data || len < kBcbBlockSize) return info;
    bool any = false;
    for (size_t i = 0; i < kBcbBlockSize; ++i) {
        if (data[i]) { any = true; break; }
    }
    if (!any) return info;
    if (std::memcmp(data, "uboot-command", 13) != 0 || data[13] != 0) {
        info.kind = MiscKind::Other;
        return info;
    }
    // Legacy images put their command up to offset 1549; read the whole window.
    std::string cmd(reinterpret_cast<const char*>(data + kBcbCommandOffset), 1549 - kBcbCommandOffset);
    const size_t nul = cmd.find('\0');
    if (nul != std::string::npos) cmd.resize(nul);
    info.command = cmd;
    if (cmd.empty()) {
        info.kind = MiscKind::Empty;
    } else if (cmd.find("setenv bootargs") != std::string::npos) {
        info.kind = MiscKind::Legacy;
        info.dt_id = extract_token_after(cmd, "androidboot.hardware.amlogic_dt_id=");
        info.serial = extract_token_after(cmd, "androidboot.serialno=");
    } else if (cmd.rfind(kUniversalMiscPrefix, 0) == 0) {
        info.kind = MiscKind::Universal;
        info.dt_id = extract_token_after(cmd, "setenv aml_dt ");
    } else {
        info.kind = MiscKind::Other;
    }
    return info;
}

inline const char* misc_kind_name(MiscKind k) {
    switch (k) {
        case MiscKind::Empty: return "empty";
        case MiscKind::Universal: return "universal";
        case MiscKind::Legacy: return "legacy";
        case MiscKind::Other: return "other";
    }
    return "other";
}

} // namespace openstation::hw
