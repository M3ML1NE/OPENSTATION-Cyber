#!/system/bin/sh
# Restore openstationd from a manual backup on the station (see docs/PLUGIN_HOST_V3.md).
# Usage: sh rollback_openstationd.sh [/data/local/openstation/backup/<ts> | <ts>]
# Restores the binary and plugin state; config.json is restored only with --with-config,
# because an old config would silently undo every setting changed since the backup.
set -eu
BASE=/data/local/openstation
BACKUPS="$BASE/backup"
WITH_CONFIG=0
TS=""
for arg in "$@"; do
    case "$arg" in
        --with-config) WITH_CONFIG=1 ;;
        *) TS="$arg" ;;
    esac
done

if [ -z "$TS" ]; then
    # Newest backup directory that actually contains a daemon binary (backup/ also holds
    # unrelated files such as hardvol_sy.xml or rc_local.sh).
    for d in $(ls -1 "$BACKUPS" 2>/dev/null | sort -r); do
        if [ -f "$BACKUPS/$d/openstationd" ]; then
            TS="$BACKUPS/$d"
            break
        fi
    done
elif [ "${TS#/}" = "$TS" ]; then
    TS="$BACKUPS/$TS"
fi

if [ -z "$TS" ] || [ ! -f "$TS/openstationd" ]; then
    echo "No usable backup found (need <backup>/openstationd under $BACKUPS)" >&2
    exit 1
fi

if [ -f "$BASE/openstationd" ]; then
    cp "$BASE/openstationd" "$BASE/openstationd.prev"
fi
cp "$TS/openstationd" "$BASE/openstationd.new"
chmod 755 "$BASE/openstationd.new"
sync
mv "$BASE/openstationd.new" "$BASE/openstationd"

if [ "$WITH_CONFIG" = 1 ] && [ -f "$TS/config.json" ]; then
    cp "$BASE/config.json" "$BASE/config.json.prev" 2>/dev/null || true
    cp "$TS/config.json" "$BASE/config.json"
fi
if [ -d "$TS/plugins" ]; then
    rm -rf "$BASE/plugins.rollback"
    if [ -d "$BASE/plugins" ]; then
        cp -a "$BASE/plugins" "$BASE/plugins.rollback"
    fi
    mkdir -p "$BASE/plugins"
    cp -a "$TS/plugins/." "$BASE/plugins/"
fi
sync
echo "Restored $TS (binary$( [ "$WITH_CONFIG" = 1 ] && echo ', config' ), plugins); restart openstationd to apply."
