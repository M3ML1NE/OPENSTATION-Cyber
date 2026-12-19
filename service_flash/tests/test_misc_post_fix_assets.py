import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SF = ROOT / "service_flash"
POST_SH = ROOT / "scripts" / "post_fix_misc.sh"
MISC_INC = ROOT / "daemon" / "src" / "hw" / "misc_repair_data.inc"
MISC_HPP = ROOT / "daemon" / "src" / "hw" / "misc_universal.hpp"

PREFIX = b"setenv silent 0;setenv lock 10000000;setenv avb2 1;setenv jtag disable;"


class MiscUniversalAssetsTests(unittest.TestCase):
    def test_service_flash_contains_no_misc_images(self):
        self.assertEqual(list(SF.glob("misc*.img")), [])
        self.assertEqual(list((SF / "legacy").glob("misc*.img")) if (SF / "legacy").exists() else [], [])

    def test_prefix_matches_daemon_header(self):
        hpp = MISC_HPP.read_text(encoding="utf-8")
        self.assertIn(PREFIX.decode(), hpp)

    def test_post_fix_misc_sh_builds_universal_command(self):
        raw = POST_SH.read_bytes()
        self.assertNotIn(b"\r\n", raw, "post_fix_misc.sh must use LF line endings for mksh")
        text = raw.decode("utf-8")
        self.assertNotIn("B64_", text)
        self.assertIn(PREFIX.decode() + "setenv aml_dt $TARGET_DT;setenv hw_rev $TARGET_REV;saveenv;", text)
        self.assertRegex(text, r'dd if="\$TARGET_IMG" of="\$MISC_DEV" bs=2048 count=1')

    def test_daemon_repair_data_still_keeps_legacy_headers(self):
        inc = MISC_INC.read_text(encoding="utf-8")
        self.assertIn("kMiscIntel1MSha256 =", inc)
        self.assertIn("kMisc000531MSha256 =", inc)
        self.assertRegex(inc, r"kMiscIntel1MSha256 = \"[0-9a-f]{64}\"")
        self.assertRegex(inc, r"kMisc000531MSha256 = \"[0-9a-f]{64}\"")
        self.assertIn("kMiscIntelHeader", inc)
        self.assertIn("kMisc00053Patch", inc)

    def test_windows_wrapper_and_ps1_exist(self):
        bat = (ROOT / "POST_FIX_MISC.bat").read_text(encoding="utf-8")
        ps1 = (ROOT / "scripts" / "post_fix_misc.ps1").read_text(encoding="utf-8")
        self.assertIn("post_fix_misc.ps1", bat)
        self.assertIn("post_fix_misc.sh", ps1)


if __name__ == "__main__":
    unittest.main()
