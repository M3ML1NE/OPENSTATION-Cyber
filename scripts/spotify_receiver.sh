#!/system/bin/sh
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
