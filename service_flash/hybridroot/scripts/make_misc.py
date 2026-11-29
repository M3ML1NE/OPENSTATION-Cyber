#!/usr/bin/env python3
"""Generate a personalized 1 MiB BCB uboot-command misc.img for Yandex Station Max (S905X2)."""
import argparse
import hashlib
import re
import sys

DT_MAP = {
    3: "g12a_s905x2_rev3f",
    4: "g12a_s905x2_rev35f",
    5: "g12a_s905x2_rev375f",
}

def main():
    ap = argparse.ArgumentParser(description="Build personalized misc.img for in-system OpenStation flash")
    ap.add_argument("--serial", required=True, help="Native station serial (from: adb shell getprop ro.serialno)")
    ap.add_argument("--hw-rev", type=int, choices=[3, 4, 5], required=True, help="Board hardware revision (3 for 0008, 4 for 0008/00052, 5 for 00053)")
    ap.add_argument("--dt-id", default="", help="Optional explicit amlogic_dt_id (default auto from --hw-rev)")
    ap.add_argument("--out", default="misc.img", help="Output misc.img path (default: misc.img)")
    args = ap.parse_args()

    serial = args.serial.strip()
    if not re.fullmatch(r"[A-Za-z0-9_-]{6,32}", serial):
        sys.exit(f"Invalid serial format: {serial!r}")

    dt_id = args.dt_id.strip() or DT_MAP[args.hw_rev]
    cmd = (
        'setenv silent 0;setenv lock 10000000;setenv avb2 0;saveenv;'
        'setenv bootargs "init=/init root=/dev/mmcblk0p18 rootfstype=ext4 ro rootwait '
        'console=ttyS0,115200 earlyprintk=aml-uart,0xff803000 logo=osd0,loaded,0x3d800000 '
        'vout=1080p60hz,enable panel_type=lcd_1 hdmitx=,444,8bit hdmimode=1080p60hz '
        'frac_rate_policy=1 cvbsmode=576cvbs osd_reverse=0 video_reverse=0 '
        'androidboot.selinux=permissive androidboot.verifiedbootstate=orange '
        f'androidboot.vbmeta.skip=1 androidboot.serialno={serial} androidboot.deviceid={serial} '
        f'androidboot.localization=RU.RU androidboot.hardware=amlogic '
        f'androidboot.hardware.revision={args.hw_rev} androidboot.hardware.amlogic_dt_id={dt_id}";'
        'imgread kernel ${boot_part} ${loadaddr};bootm ${loadaddr};'
    ).encode("ascii")

    buf = bytearray(1024 * 1024)
    hdr = b"uboot-command"
    buf[0:len(hdr)] = hdr
    buf[64:64 + len(cmd)] = cmd

    with open(args.out, "wb") as f:
        f.write(buf)

    sha = hashlib.sha256(buf).hexdigest()
    print(f"Wrote {args.out} ({len(buf)} bytes)")
    print(f"  serial={serial} hw_rev={args.hw_rev} dt_id={dt_id}")
    print(f"  sha256={sha}")

if __name__ == "__main__":
    main()
