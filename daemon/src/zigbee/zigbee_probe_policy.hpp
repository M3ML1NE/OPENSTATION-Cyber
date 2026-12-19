#pragma once

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <functional>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace openstation::zigbee {

struct ZigbeeProbePaths {
    std::string dev_zigbee_uart = "/dev/zigbee_uart";
    std::string dev_lp_uart = "/dev/lp_uart";
    std::string dev_tty_s4 = "/dev/ttyS4";
    std::string dt_root = "/proc/device-tree";
    std::string sys_zigbee = "/sys/devices/platform/zigbee";
    std::string kernel_module = "/vendor/lib/modules/zigbee-control.ko";
    std::string pcba_ids_path = "/sys/devices/platform/pcba_ids/pcba_ids_drv/pcba_ids";
    std::string loaded_dt_path = "/proc/device-tree/amlogic-dt-id";
    bool try_repair_fs = true;
    std::function<bool(const std::string&)> insmod_hook;
};

struct ZigbeeProbeResult {
    bool hardware_present = false;
    bool expected_by_hw = false;
    bool dt_present = false;
    bool ctrl_present = false;
    bool pcba_has_zigbee = false;
    std::string loaded_dt_id;
    std::string uart_path;
    std::string diagnostic_error;
};

namespace probe_detail {

inline std::string read_small_clean(const std::string& path, size_t max_bytes = 4096) {
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) return {};
    std::string out(max_bytes, '\0');
    ssize_t n = ::read(fd, out.data(), max_bytes);
    ::close(fd);
    if (n <= 0) return {};
    out.resize(static_cast<size_t>(n));
    out.erase(std::remove(out.begin(), out.end(), '\0'), out.end());
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' ||
                            out.back() == ' ' || out.back() == '\t')) {
        out.pop_back();
    }
    size_t start = 0;
    while (start < out.size() && (out[start] == ' ' || out[start] == '\t' ||
                                  out[start] == '\r' || out[start] == '\n')) {
        ++start;
    }
    return out.substr(start);
}

inline bool write_small_text(const std::string& path, const char* text) {
    int fd = ::open(path.c_str(), O_WRONLY);
    if (fd < 0) return false;
    const ssize_t len = static_cast<ssize_t>(std::strlen(text));
    const ssize_t w = ::write(fd, text, static_cast<size_t>(len));
    ::close(fd);
    return w == len;
}

inline bool parse_pcba_has_zigbee(const std::string& text) {
    if (text.empty()) return false;
    std::string lower = text;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower.find("\"zigbee\"") != std::string::npos) return true;

    // Look for "name": "bp" object with "model": 53 (YNDX-00053 base board).
    size_t pos = 0;
    while ((pos = lower.find("\"name\"", pos)) != std::string::npos) {
        const size_t colon = lower.find(':', pos);
        const size_t q1 = (colon == std::string::npos) ? std::string::npos : lower.find('"', colon + 1);
        const size_t q2 = (q1 == std::string::npos) ? std::string::npos : lower.find('"', q1 + 1);
        if (q2 == std::string::npos) break;
        const std::string name = lower.substr(q1 + 1, q2 - q1 - 1);
        if (name == "bp") {
            const size_t obj_end = lower.find('}', q2);
            const std::string seg = (obj_end == std::string::npos)
                                        ? lower.substr(pos)
                                        : lower.substr(pos, obj_end - pos);
            const size_t mpos = seg.find("\"model\"");
            if (mpos != std::string::npos) {
                const size_t mc = seg.find(':', mpos);
                if (mc != std::string::npos) {
                    size_t i = mc + 1;
                    while (i < seg.size() && !std::isdigit(static_cast<unsigned char>(seg[i]))) ++i;
                    if (i < seg.size() && std::atoi(seg.c_str() + i) == 53) return true;
                }
            }
            return false;
        }
        pos = q2 + 1;
    }
    return false;
}

inline bool detect_dt_zigbee_node(const std::string& dt_root) {
    if (dt_root.empty()) return false;
    DIR* dir = ::opendir(dt_root.c_str());
    if (!dir) return false;
    bool found = false;
    while (struct dirent* ent = ::readdir(dir)) {
        if (ent->d_name[0] == '.') continue;
        const std::string name = ent->d_name;
        if (name == "zigbee" || name.rfind("zigbee@", 0) == 0 ||
            name.rfind("zigbee-", 0) == 0 || name.rfind("zigbee_", 0) == 0) {
            const std::string st = read_small_clean(dt_root + "/" + name + "/status", 128);
            if (st.empty() || st == "okay" || st == "ok") {
                found = true;
                break;
            }
        }
    }
    ::closedir(dir);
    return found;
}

inline bool path_exists_or_rw(const std::string& path, bool try_repair_fs, bool require_rw = true) {
    if (path.empty()) return false;
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) return false;
    if (!require_rw) return true;
    if (::access(path.c_str(), R_OK | W_OK) == 0) return true;
    if (try_repair_fs && ::geteuid() == 0) {
        ::chmod(path.c_str(), 0666);
        return ::access(path.c_str(), R_OK | W_OK) == 0;
    }
    return false;
}

} // namespace probe_detail

inline ZigbeeProbeResult probe_zigbee_hardware(const ZigbeeProbePaths& paths, bool* insmod_tried = nullptr) {
    ZigbeeProbeResult out;
    out.loaded_dt_id = probe_detail::read_small_clean(paths.loaded_dt_path, 128);
    out.dt_present = probe_detail::detect_dt_zigbee_node(paths.dt_root);
    out.pcba_has_zigbee = probe_detail::parse_pcba_has_zigbee(
        probe_detail::read_small_clean(paths.pcba_ids_path, 8192));

    auto has_sys_ctrl = [&]() {
        return !paths.sys_zigbee.empty() && ::access(paths.sys_zigbee.c_str(), F_OK) == 0;
    };
    out.ctrl_present = has_sys_ctrl();
    if (out.ctrl_present) out.dt_present = true;

    // If DTB or PCBA expects Zigbee but zigbee-control.ko hasn't registered platform sysfs yet, load it.
    if ((out.dt_present || out.pcba_has_zigbee) && !out.ctrl_present && paths.try_repair_fs &&
        (!insmod_tried || !*insmod_tried) && !paths.kernel_module.empty() &&
        ::access(paths.kernel_module.c_str(), R_OK) == 0) {
        if (insmod_tried) *insmod_tried = true;
        if (paths.insmod_hook) {
            (void)paths.insmod_hook(paths.kernel_module);
        } else {
            const std::string cmd = "/system/bin/insmod " + paths.kernel_module + " >/dev/null 2>&1";
            (void)std::system(cmd.c_str());
        }
        out.ctrl_present = has_sys_ctrl();
        if (out.ctrl_present) out.dt_present = true;
    }

    // Power on EFR32 module via zb-power if exposed by zigbee-control.ko and open permissions for GPIOs.
    if (!paths.sys_zigbee.empty() && ::access(paths.sys_zigbee.c_str(), F_OK) == 0) {
        const std::string pwr = paths.sys_zigbee + "/zb-power/value";
        const std::string rst = paths.sys_zigbee + "/zb-reset/value";
        const std::string bt  = paths.sys_zigbee + "/zb-boot/value";
        if (paths.try_repair_fs && ::geteuid() == 0) {
            if (::access(pwr.c_str(), F_OK) == 0) ::chmod(pwr.c_str(), 0666);
            if (::access(rst.c_str(), F_OK) == 0) ::chmod(rst.c_str(), 0666);
            if (::access(bt.c_str(), F_OK) == 0) ::chmod(bt.c_str(), 0666);
        }
        if (::access(pwr.c_str(), W_OK) == 0) {
            probe_detail::write_small_text(pwr, "1\n");
        }
    }

    // Search UART nodes in preference order: /dev/zigbee_uart -> /dev/lp_uart -> /dev/ttyS4.
    std::string chosen;
    if (probe_detail::path_exists_or_rw(paths.dev_zigbee_uart, paths.try_repair_fs, true)) {
        chosen = paths.dev_zigbee_uart;
    } else if (probe_detail::path_exists_or_rw(paths.dev_lp_uart, paths.try_repair_fs, true)) {
        chosen = paths.dev_lp_uart;
    } else if (probe_detail::path_exists_or_rw(paths.dev_tty_s4, paths.try_repair_fs, true)) {
        chosen = paths.dev_tty_s4;
    }

    // If a fallback UART node exists while /dev/zigbee_uart symlink is missing or dangling, recreate it.
    if (!chosen.empty() && chosen != paths.dev_zigbee_uart && paths.try_repair_fs && !paths.dev_zigbee_uart.empty()) {
        struct stat lst {};
        const bool broken_or_missing = (::lstat(paths.dev_zigbee_uart.c_str(), &lst) != 0) ||
                                       (S_ISLNK(lst.st_mode) && ::stat(paths.dev_zigbee_uart.c_str(), &lst) != 0);
        if (broken_or_missing) {
            ::unlink(paths.dev_zigbee_uart.c_str());
            if (::symlink(chosen.c_str(), paths.dev_zigbee_uart.c_str()) == 0) {
                chosen = paths.dev_zigbee_uart;
            }
        }
    }

    if (!chosen.empty()) {
        out.hardware_present = true;
        out.expected_by_hw = true;
        out.uart_path = chosen;
        return out;
    }

    out.expected_by_hw = out.dt_present || out.pcba_has_zigbee;
    if (out.pcba_has_zigbee && !out.dt_present) {
        out.diagnostic_error =
            "На плате YNDX-00053 есть Zigbee, но загружен DTB" +
            (out.loaded_dt_id.empty() ? std::string("") : (" (" + out.loaded_dt_id + ")")) +
            " без Zigbee UART — проверьте раздел «Авторемонт Wi-Fi / BT / misc».";
    } else if (out.dt_present) {
        out.diagnostic_error =
            "В DTB найден узел Zigbee, но порт UART (/dev/zigbee_uart, /dev/lp_uart, /dev/ttyS4) ещё не готов.";
    }
    return out;
}

} // namespace openstation::zigbee
