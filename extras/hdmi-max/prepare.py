"""Generate two device-specific files from the target firmware, without editing it."""
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

if len(sys.argv) != 3:
    raise SystemExit("Usage: python3 prepare.py audio_policy_volumes.xml Generic.kl")
xml, keys = (Path(arg).read_bytes() for arg in sys.argv[1:])
pat = (rb'(<volume\s+stream="AUDIO_STREAM_MUSIC"\s+'
       rb'deviceCategory="DEVICE_CATEGORY_EXT_MEDIA"\s+ref=")DEFAULT_MEDIA_VOLUME_CURVE"')
xml, count = re.subn(pat, rb'\g<1>FULL_SCALE_VOLUME_CURVE"', xml)
if count != 1:
    raise SystemExit("Expected one stock MUSIC / EXT_MEDIA curve. Check XML manually.")
ET.fromstring(xml)
for code, name in [(114, "DOWN"), (115, "UP")]:
    pat = rf'(?m)^key[ \t]+{code}[ \t]+VOLUME_{name}[ \t]*\r?$'.encode()
    keys, count = re.subn(pat, b'# Volume handled by RemoteVol', keys)
    if count != 1:
        raise SystemExit(f"Unexpected layout for key {code}. Check Generic.kl manually.")
out = Path("out")
out.mkdir(exist_ok=True)
(out / "audio_policy_volumes.xml").write_bytes(xml)
(out / "Vendor_057a_Product_0058.kl").write_bytes(keys)
