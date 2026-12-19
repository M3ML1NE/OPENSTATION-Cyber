#pragma once

#include <algorithm>
#include <set>
#include <string>
#include <vector>

namespace openstation {

// Runtime ("dangerous") permissions that `pm grant` can hand out on Android 9, plus newer ones that
// apps targeting later SDKs request (pm simply rejects the ones this platform does not know).
inline const std::set<std::string>& runtime_grantable_permissions() {
    static const std::set<std::string> kPerms = {
        "android.permission.READ_CALENDAR",
        "android.permission.WRITE_CALENDAR",
        "android.permission.CAMERA",
        "android.permission.READ_CONTACTS",
        "android.permission.WRITE_CONTACTS",
        "android.permission.GET_ACCOUNTS",
        "android.permission.ACCESS_FINE_LOCATION",
        "android.permission.ACCESS_COARSE_LOCATION",
        "android.permission.ACCESS_BACKGROUND_LOCATION",
        "android.permission.ACCESS_MEDIA_LOCATION",
        "android.permission.RECORD_AUDIO",
        "android.permission.READ_PHONE_STATE",
        "android.permission.READ_PHONE_NUMBERS",
        "android.permission.CALL_PHONE",
        "android.permission.ANSWER_PHONE_CALLS",
        "android.permission.READ_CALL_LOG",
        "android.permission.WRITE_CALL_LOG",
        "android.permission.ADD_VOICEMAIL",
        "android.permission.USE_SIP",
        "android.permission.PROCESS_OUTGOING_CALLS",
        "android.permission.ACCEPT_HANDOVER",
        "android.permission.BODY_SENSORS",
        "android.permission.ACTIVITY_RECOGNITION",
        "android.permission.SEND_SMS",
        "android.permission.RECEIVE_SMS",
        "android.permission.READ_SMS",
        "android.permission.RECEIVE_WAP_PUSH",
        "android.permission.RECEIVE_MMS",
        "android.permission.READ_EXTERNAL_STORAGE",
        "android.permission.WRITE_EXTERNAL_STORAGE",
        "android.permission.READ_MEDIA_AUDIO",
        "android.permission.READ_MEDIA_VIDEO",
        "android.permission.READ_MEDIA_IMAGES",
        "android.permission.POST_NOTIFICATIONS",
        "android.permission.NEARBY_WIFI_DEVICES",
        "android.permission.BLUETOOTH_CONNECT",
        "android.permission.BLUETOOTH_SCAN",
        "android.permission.BLUETOOTH_ADVERTISE",
    };
    return kPerms;
}

inline std::string trim_perm_line(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

// Extracts the "requested permissions:" block of `dumpsys package <pkg>` (Android 9..14 formats,
// including the ": restricted=true" suffix newer releases append).
inline std::vector<std::string> parse_requested_permissions(const std::string& dump) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    size_t pos = dump.find("requested permissions:");
    if (pos == std::string::npos) return out;
    // Indentation of the header line; entries are indented deeper.
    size_t line_start = dump.rfind('\n', pos);
    line_start = (line_start == std::string::npos) ? 0 : line_start + 1;
    const size_t header_indent = pos - line_start;
    size_t cur = dump.find('\n', pos);
    while (cur != std::string::npos && cur + 1 < dump.size()) {
        const size_t next = dump.find('\n', cur + 1);
        const std::string line = dump.substr(cur + 1, (next == std::string::npos ? dump.size() : next) - cur - 1);
        size_t indent = 0;
        while (indent < line.size() && line[indent] == ' ') ++indent;
        std::string t = trim_perm_line(line);
        if (t.empty() || indent <= header_indent || t.back() == ':') break;
        const size_t colon = t.find(':');
        if (colon != std::string::npos) t = trim_perm_line(t.substr(0, colon));
        if (!t.empty() && t.find(' ') == std::string::npos && seen.insert(t).second) out.push_back(t);
        cur = next;
    }
    return out;
}

inline bool dump_declares_vpn_service(const std::string& dump) {
    return dump.find("android.permission.BIND_VPN_SERVICE") != std::string::npos ||
           dump.find("android.net.VpnService") != std::string::npos;
}

inline bool is_safe_shell_token(const std::string& s) {
    if (s.empty() || s.size() > 200) return false;
    for (char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '.' || c == '_';
        if (!ok) return false;
    }
    return true;
}

// Builds the root shell script that grants every permission a Market-installed app asks for:
// all requested runtime permissions, the special app-op permissions (overlay, install packages,
// write settings, usage stats), battery-optimization whitelist, DND access, background running and
// VPN consent for apps that ship a VpnService. Notification-listener/accessibility/device-admin
// bindings are intentionally not auto-enabled.
inline std::string build_grant_all_permissions_script(const std::string& pkg, const std::string& dump) {
    if (!is_safe_shell_token(pkg)) return "";
    const auto requested = parse_requested_permissions(dump);
    const auto& runtime = runtime_grantable_permissions();
    auto has = [&](const char* p) { return std::find(requested.begin(), requested.end(), p) != requested.end(); };

    std::string s = "P=" + pkg + "\n";
    for (const auto& perm : requested) {
        if (runtime.count(perm) && is_safe_shell_token(perm)) {
            s += "pm grant --user 0 $P " + perm + " >/dev/null 2>&1\n";
        }
    }
    if (has("android.permission.SYSTEM_ALERT_WINDOW")) s += "appops set $P SYSTEM_ALERT_WINDOW allow >/dev/null 2>&1\n";
    if (has("android.permission.REQUEST_INSTALL_PACKAGES")) s += "appops set $P REQUEST_INSTALL_PACKAGES allow >/dev/null 2>&1\n";
    if (has("android.permission.WRITE_SETTINGS")) s += "appops set $P WRITE_SETTINGS allow >/dev/null 2>&1\n";
    if (has("android.permission.PACKAGE_USAGE_STATS")) s += "appops set $P GET_USAGE_STATS allow >/dev/null 2>&1\n";
    if (has("android.permission.MANAGE_EXTERNAL_STORAGE")) s += "appops set $P MANAGE_EXTERNAL_STORAGE allow >/dev/null 2>&1\n";
    if (has("android.permission.ACCESS_NOTIFICATION_POLICY")) s += "cmd notification allow_dnd $P >/dev/null 2>&1\n";
    if (has("android.permission.REQUEST_IGNORE_BATTERY_OPTIMIZATIONS")) s += "dumpsys deviceidle whitelist +$P >/dev/null 2>&1\n";
    if (dump_declares_vpn_service(dump)) s += "appops set $P ACTIVATE_VPN allow >/dev/null 2>&1\n";
    s += "appops set $P RUN_IN_BACKGROUND allow >/dev/null 2>&1\n";
    s += "echo GRANT_DONE\n";
    return s;
}

} // namespace openstation
