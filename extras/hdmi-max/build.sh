#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
: "${ANDROID_JAR:?set ANDROID_JAR to an absolute path to android.jar}"
: "${BT:?set BT to an Android SDK build-tools directory}"
mkdir -p out
for unit in AutoTV RemoteVol Dual BoostService; do
    work=$(mktemp -d)
    javac --release 8 -cp "$ANDROID_JAR" -d "$work" "$unit.java"
    find "$work" -name '*.class' -print0 | xargs -0 "$BT/d8" --min-api 28 --lib "$ANDROID_JAR" --output "$work"
    if [[ $unit == BoostService ]]; then
        "$BT/aapt" package -f -M AndroidManifest.xml -I "$ANDROID_JAR" -F "$work/boost.apk"
        (cd "$work" && zip -q boost.apk classes.dex)
        "$BT/zipalign" -f 4 "$work/boost.apk" out/boost-unsigned.apk
    else
        cp "$work/classes.dex" "out/$unit.dex"
    fi
    rm -rf -- "$work"
done
