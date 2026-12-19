#pragma once

namespace openstation {
inline constexpr char kTrialPath[] = "/data/local/openstation/ota_trial";

// This runs before stopping the old daemon. A failed backup leaves it serving requests.
inline constexpr char kTrialPrepare[] = R"SH(
D=/data/local/openstation
prepare_previous() {
  chmod 755 "$D/ota_tmp/openstationd" || return 1
  BOOT=$(cat /proc/sys/kernel/random/boot_id) || return 1
  [ -n "$BOOT" ] && [ -x "$D/openstationd" ] && [ -s "$D/openstationd" ] || return 1
  cp -f "$D/openstationd" "$D/openstationd.prev.tmp" &&
    chmod 755 "$D/openstationd.prev.tmp" &&
    mv -f "$D/openstationd.prev.tmp" "$D/openstationd.prev" || return 1
  rm -f "$D/firmware_manifest.json.prev" "$D/ota_committed" || return 1
  if [ -s "$D/firmware_manifest.json" ]; then
    cp -f "$D/firmware_manifest.json" "$D/firmware_manifest.json.prev" || return 1
  fi
  printf '%s %s\n' "$BOOT" "$TARGET_VER" > "$D/ota_trial.tmp" || return 1
  HAS_PREV=1
}
if ! prepare_previous; then
  echo 'Не удалось сохранить предыдущую версию перед OTA' > "$D/ota_last_error.txt"
  mv -f "$D/ota_apply.sh" "$D/ota_apply.failed.sh"
  rm -f "$D/pause_usb_guard" 2>/dev/null || true
  exit 1
fi
)SH";

// Launched independently at the beginning of the first real boot after an OTA.
// A stale .ready file, a PID reused across boots or a hung main loop cannot confirm it.
inline constexpr char kTrialGuard[] = R"SH(
D=/data/local/openstation
read old target < "$D/ota_trial" || exit 0
boot=$(cat /proc/sys/kernel/random/boot_id) || exit 0
[ -n "$boot" ] && [ "$boot" != "$old" ] && [ -n "$target" ] || exit 0
[ -s "$D/openstationd.prev" ] && [ -x "$D/openstationd.prev" ] || exit 0
# A ROM boot script can already have copied the fallback over an unreadable
# binary. Reconcile only an exact byte-for-byte match, never a different build.
if [ "$target" != "$1" ]; then
  cmp -s "$D/openstationd.prev" "$D/openstationd" || exit 0
fi
lock="$D/ota_guard.$boot"
mkdir "$lock" 2>/dev/null || exit 0
trap 'rmdir "$lock" 2>/dev/null || true' EXIT
# An interrupted apply cannot be running on the new boot.
if [ -e "$D/ota_apply.sh" ]; then
  mv -f "$D/ota_apply.sh" "$D/ota_apply.failed.sh" || exit 1
fi
same_trial() {
  [ "$(cat "$D/ota_trial" 2>/dev/null)" = "$old $target" ] &&
    [ ! -e "$D/ota_apply.sh" ] && [ -z "$(getprop sys.powerctl)" ]
}
restore_manifest() {
  if [ -s "$D/firmware_manifest.json.prev" ]; then
    mv -f "$D/firmware_manifest.json.prev" "$D/firmware_manifest.json"
  else
    rm -f "$D/firmware_manifest.json"
  fi
}
if [ "$target" != "$1" ]; then
  same_trial || exit 0
  restore_manifest || exit 1
  echo 'После прерванного обновления загружена предыдущая версия.' > "$D/ota_last_error.txt"
  rm -f "$D/ota_committed" "$D/ota_pulse" "$D/post_ota_wizard.ver" "$D/ota_trial"
  exit 0
fi
committed=
if [ -f "$D/ota_committed" ]; then read -r committed < "$D/ota_committed"; fi
n=0
seen=0
stable=0
last=
lastpid=
while [ "$n" -lt 96 ]; do
  sleep 5
  n=$((n+1))
  same_trial || exit 0
  [ "$(getprop sys.boot_completed)" = 1 ] || continue
  seen=$((seen+1))
  pid=; version=; source_boot=; source_pid=; tick=
  read pid version < "$D/openstationd.ready" 2>/dev/null || true
  read source_boot source_pid tick < "$D/ota_pulse" 2>/dev/null || true
  if [ "$committed" = "$old $target" ] && [ "$version" = "$target" ] && [ "$boot" = "$source_boot" ] &&
     [ -n "$pid" ] && [ "$source_pid" = "$pid" ] && [ -n "$tick" ] &&
     [ "$(readlink "/proc/$pid/exe")" = "$D/openstationd" ]; then
    if [ "$lastpid" != "$pid" ]; then stable=0; last=; fi
    if [ "$tick" != "$last" ]; then stable=$((stable+1)); fi
    lastpid=$pid
    last=$tick
    if [ "$stable" -ge 7 ]; then
      same_trial || exit 0
      rm -f "$D/ota_trial" || exit 1
      rm -f "$D/openstationd.prev" "$D/firmware_manifest.json.prev" "$D/ota_pulse" "$D/ota_committed"
      exit 0
    fi
  else
    stable=0
  fi
  [ "$seen" -lt 36 ] || break
done
# Android itself not booting is not evidence that the new daemon is broken.
[ "$seen" -ge 36 ] && same_trial || exit 0
export LD_LIBRARY_PATH=$D/lib:/vendor/lib64:/system/lib64
case "$(timeout 5 "$D/openstationd.prev" --version 2>/dev/null)" in
  "openstationd "*) ;;
  *) exit 1 ;;
esac
same_trial || exit 0
mv -f "$D/openstationd.prev" "$D/openstationd" || exit 1
restore_manifest || echo 'Не удалось восстановить манифест' >> "$D/boot.log"
echo 'Обновление не завершилось или служба не ответила после загрузки Android. Выполнен откат демона.' > "$D/ota_last_error.txt"
rm -f "$D/ota_committed" "$D/ota_pulse" "$D/openstationd.ready" "$D/post_ota_wizard.ver" "$D/ota_trial"
sync
for sig in TERM KILL; do
  for p in $(pidof openstationd 2>/dev/null); do
    if [ "$(readlink "/proc/$p/exe")" = "$D/openstationd (deleted)" ]; then kill -"$sig" "$p"; fi
  done
  sleep 2
done
if ! pidof openstationd >/dev/null 2>&1; then
  "$D/openstationd" --daemon </dev/null >>"$D/boot.log" 2>&1
fi
)SH";
} // namespace openstation
