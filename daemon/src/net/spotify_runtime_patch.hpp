#pragma once

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

namespace openstation {

inline bool is_usable_resolv_nameserver(const std::string& raw) {
    if (raw.empty() || raw.size() > 64) return false;
    for (unsigned char c : raw) {
        if (std::isspace(c) || c == '%' || c < 0x20 || c >= 0x7F) return false;
    }
    if (raw.rfind("127.", 0) == 0 || raw == "::1" || raw == "0.0.0.0") return false;
    std::string low = raw;
    for (char& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (low.rfind("fe80:", 0) == 0) return false;
    // Basic character whitelist for IPv4/IPv6 literals only
    bool has_dot = false;
    bool has_colon = false;
    for (char c : low) {
        if (c == '.') has_dot = true;
        else if (c == ':') has_colon = true;
        else if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    return has_dot || has_colon;
}

inline std::string build_resolv_conf_content(const std::vector<std::string>& dns_entries) {
    std::vector<std::string> servers;
    auto add_unique = [&](const std::string& ns) {
        if (!is_usable_resolv_nameserver(ns)) return;
        if (std::find(servers.begin(), servers.end(), ns) == servers.end()) {
            servers.push_back(ns);
        }
    };
    for (const auto& raw : dns_entries) {
        size_t b = 0;
        while (b < raw.size() && std::isspace(static_cast<unsigned char>(raw[b]))) ++b;
        size_t e = raw.size();
        while (e > b && std::isspace(static_cast<unsigned char>(raw[e - 1]))) --e;
        if (e > b) add_unique(raw.substr(b, e - b));
    }
    add_unique("1.1.1.1");
    add_unique("8.8.8.8");

    std::string out;
    const size_t cap = std::min<size_t>(servers.size(), 3);
    for (size_t i = 0; i < cap; ++i) {
        out += "nameserver " + servers[i] + "\n";
    }
    out += "options timeout:2 attempts:2\n";
    return out;
}

// musl-static librespot reads /etc/resolv.conf directly, which does not exist on Android
// (Android uses netd properties). Rewriting that 16-byte literal in-place to /tmp/resolv.conf
// keeps exact length/offsets intact while letting DNS queries reach the router/public DNS.
inline bool patch_librespot_resolv_path_bytes(std::string& bytes, bool* out_modified = nullptr) {
    static constexpr const char kOldPath[] = "/etc/resolv.conf";
    static constexpr const char kNewPath[] = "/tmp/resolv.conf";
    static constexpr size_t kPathWithNulLen = sizeof(kOldPath); // 17 bytes incl. NUL
    static_assert(sizeof(kOldPath) == sizeof(kNewPath), "path lengths must match");

    bool modified = false;
    bool has_patched = false;
    size_t pos = 0;
    while (pos + kPathWithNulLen <= bytes.size()) {
        size_t hit = bytes.find(std::string(kOldPath, kPathWithNulLen), pos);
        if (hit == std::string::npos) break;
        std::memcpy(&bytes[hit], kNewPath, kPathWithNulLen);
        modified = true;
        has_patched = true;
        pos = hit + kPathWithNulLen;
    }
    if (!has_patched) {
        has_patched = bytes.find(std::string(kNewPath, kPathWithNulLen)) != std::string::npos;
    }
    if (out_modified) *out_modified = modified;
    return has_patched;
}

inline const char* spotify_receiver_event_script() {
    return R"SH(#!/system/bin/sh
case "${PLAYER_EVENT:-}" in
    playing|started)
        (
            body='{"cmd":"music_action","action":"PAUSE_ALL"}'
            printf 'POST /api/music/command HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nContent-Type: application/json\r\nContent-Length: %s\r\nConnection: close\r\n\r\n%s' "${#body}" "$body" \
                | /system/bin/toybox nc -w 1 127.0.0.1 8080 >/dev/null 2>&1 || true
        ) >/dev/null 2>&1 &
        ;;
esac
exit 0
)SH";
}

inline const char* spotify_receiver_control_script() {
    return R"SH(#!/system/bin/sh
set -eu
umask 077

root=/data/local/openstation/receivers/spotify
[ "$(id -u)" = 0 ] || exit 77
[ -d "$root" ] && [ ! -L "$root" ] && [ "$(stat -c %u:%a "$root")" = "0:700" ] || exit 65
[ -x "$root/librespot" ] && [ -x "$root/audiosink" ] || exit 65

write_resolv_conf() {
    tmp_rc="/tmp/resolv.conf.tmp.$$"
    : > "$tmp_rc"
    for p in net.dns1 net.dns2 net.dns3 net.dns4; do
        v="$(/system/bin/getprop "$p" 2>/dev/null || true)"
        case "$v" in
            ''|127.*|fe80:*|fe80*|*%*|::1|0.0.0.0) ;;
            *) grep -qx "nameserver $v" "$tmp_rc" 2>/dev/null || printf 'nameserver %s\n' "$v" >> "$tmp_rc" ;;
        esac
    done
    grep -qx 'nameserver 1.1.1.1' "$tmp_rc" 2>/dev/null || printf 'nameserver 1.1.1.1\n' >> "$tmp_rc"
    grep -qx 'nameserver 8.8.8.8' "$tmp_rc" 2>/dev/null || printf 'nameserver 8.8.8.8\n' >> "$tmp_rc"
    printf 'options timeout:2 attempts:2\n' >> "$tmp_rc"
    chmod 0644 "$tmp_rc"
    mv -f "$tmp_rc" /tmp/resolv.conf
}

# A short kernel lock serializes starts and stops. The receiver closes it at launch.
active_pid() {
    [ -f "$root/receiver.pid" ] || return 1
    read -r pid < "$root/receiver.pid"
    case "$pid" in ''|*[!0-9]*) return 1;; esac
    [ "$(readlink "/proc/$pid/exe" 2>/dev/null)" = "$root/librespot" ]
}

{
flock -x 9
case "${1:-}" in
    status)
        if active_pid; then echo running; else echo stopped; fi
        ;;
    start)
        if active_pid; then echo running; exit 0; fi
        write_resolv_conf
        mkdir -p "$root/cache"
        if [ -f "$root/receiver.log" ] && [ "$(wc -c < "$root/receiver.log" 2>/dev/null || echo 0)" -gt 262144 ]; then
            : > "$root/receiver.log"
        fi
        event_args=""
        if [ -x "$root/event.sh" ]; then
            event_args="--onevent $root/event.sh"
        fi
        # shellcheck disable=SC2086
        setsid "$root/librespot" --name 'OpenStation Max' --device-type speaker \
            --backend subprocess --device "$root/audiosink" --format S16 \
            --cache "$root/cache" --disable-audio-cache $event_args \
            </dev/null >"$root/receiver.log" 2>&1 9>&- &
        pid=$!
        printf '%s\n' "$pid" > "$root/receiver.pid"
        sleep 1
        if active_pid; then
            echo running
        else
            rm -f "$root/receiver.pid"
            echo 'Spotify Connect не запустился. Журнал: /data/local/openstation/receivers/spotify/receiver.log' >&2
            exit 69
        fi
        ;;
    stop)
        if active_pid; then
            kill -TERM "$pid"
            tries=0
            while active_pid && [ "$tries" -lt 20 ]; do
                sleep 0.1
                tries=$((tries + 1))
            done
            if active_pid; then
                echo 'Spotify Connect ещё останавливается' >&2
                exit 75
            fi
        fi
        rm -f "$root/receiver.pid"
        echo stopped
        ;;
    *) exit 64;;
esac
} 9>"$root/control.lock"
)SH";
}

} // namespace openstation
