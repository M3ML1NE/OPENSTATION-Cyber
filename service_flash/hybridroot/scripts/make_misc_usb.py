#!/usr/bin/env python3
"""Generate universal 1 MiB BCB uboot-command misc images for AMLogic WorldCup Burn Mode & Fastboot."""
import hashlib
import os

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
MISC_DIR = os.path.normpath(os.path.join(SCRIPT_DIR, "..", "misc"))

def make_bcb_misc(cmd_str: str, out_path: str):
    buf = bytearray(1024 * 1024)
    hdr = b"uboot-command"
    cmd = cmd_str.encode("ascii")
    buf[0:len(hdr)] = hdr
    buf[64:64 + len(cmd)] = cmd
    with open(out_path, "wb") as f:
        f.write(buf)
    sha = hashlib.sha256(buf).hexdigest()
    print(f"Wrote {out_path} ({len(buf)} bytes) sha256={sha}")
    print(f"  cmd: {cmd_str}")

def main():
    os.makedirs(MISC_DIR, exist_ok=True)
    make_bcb_misc(
        "setenv silent 0;setenv lock 10000000;setenv avb2 0;setenv rabbit_hole_debug 1;saveenv;update 60000;",
        os.path.join(MISC_DIR, "misc_update_unlocked.img"),
    )
    make_bcb_misc(
        "setenv silent 0;setenv lock 10000000;setenv avb2 0;setenv rabbit_hole_debug 1;saveenv;fastboot;",
        os.path.join(MISC_DIR, "misc_fastboot.img"),
    )

if __name__ == "__main__":
    main()
