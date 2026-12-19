#!/system/bin/sh

BASE=/data/local/openstation/nsz-hdmi-boost
PKG=local.nsz.hdmiboost
SERVICE=$PKG/.BoostService
LAST=""
GAIN=1000
while [ ! -f "$BASE/enabled" ]; do sleep 5; done
# AutoTV is supervised by the same init process group as HDMI boost.
TVPID=""
RPID=""
DPID=""
watch_tv() {
    if grep -Eq '"outputRoute"[[:space:]]*:[[:space:]]*"both"' /data/local/openstation/config.json; then
        if [ -z "$DPID" ] || ! kill -0 "$DPID" 2>/dev/null; then
            CLASSPATH="$BASE/Dual.dex" app_process /system/bin Dual >"$BASE/Dual.log" 2>&1 &
            DPID=$!
        fi
    fi
    if [ -z "$RPID" ] || ! kill -0 "$RPID" 2>/dev/null; then
        CLASSPATH="$BASE/RemoteVol.dex" app_process /system/bin RemoteVol >"$BASE/RemoteVol.log" 2>&1 &
        RPID=$!
    fi
    if [ -z "$TVPID" ] || ! kill -0 "$TVPID" 2>/dev/null; then
        CLASSPATH="$BASE/AutoTV.dex" app_process /system/bin AutoTV >"$BASE/AutoTV.log" 2>&1 &
        TVPID=$!
    fi
}
trap 'if [ -n "$DPID" ]; then kill "$DPID" 2>/dev/null; fi; if [ -n "$RPID" ]; then kill "$RPID" 2>/dev/null; fi; if [ -n "$TVPID" ]; then kill "$TVPID" 2>/dev/null; fi' EXIT

am force-stop "$PKG"

while [ ! -f "$BASE/stop" ]; do
    watch_tv
    SESSION=""

    if grep -Eq '"outputRoute"[[:space:]]*:[[:space:]]*"(auto|hdmi)"' /data/local/openstation/config.json; then
        SESSION=$(dumpsys media.audio_flinger | /vendor/xbin/busybox awk '
            /Output thread/ { hdmi=0; tracks=0; output=1 }
            /Input thread/  { hdmi=0; tracks=0; output=0 }
            /Output device:/ {
                hdmi=(output && $0 ~ /0x400([[:space:]]|$)/)
            }
            /Tracks of which/ { tracks=1 }
            /Effect Chains/ { tracks=0 }
            hdmi && tracks && $2=="yes" && $4>0 && $10==3 {
                if (!found) { print $4; found=1 }

            }
        ')
    fi

    if [ "$SESSION" != "$LAST" ]; then
        if [ -n "$SESSION" ]; then
            am startservice -n "$SERVICE" --ei session "$SESSION" --ei gain "$GAIN"
            echo "HDMI session $SESSION: +10 dB"
        else
            am force-stop "$PKG"
            echo "Boost disabled"
        fi
        LAST="$SESSION"
    fi

    sleep 1
done

am force-stop "$PKG"
