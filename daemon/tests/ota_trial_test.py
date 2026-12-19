"""Run the embedded OTA shell scripts in an isolated, simulated boot directory."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


HEADER = (Path(__file__).parents[1] / "src/ota/ota_trial.hpp").read_text(encoding="utf-8")
PREPARE, GUARD = re.findall(r'R"SH\((.*?)\)SH"', HEADER, re.DOTALL)
BASH = os.environ.get("OPENSTATION_TEST_BASH", "bash")
MOCK = r"""
TARGET_VER=1.6.78
boot=boot-B
ticks=0
cat() { local row; while IFS= read -r row || [ -n "$row" ]; do printf '%s\n' "$row"; done < "$1"; }
pidof() { return 1; }
kill() { exit 91; }
sync() { :; }
timeout() { shift; "$@"; }
readlink() { echo "$D/openstationd"; }
getprop() {
  case "$1" in
    sys.boot_completed) if [ "$scenario" = early ]; then echo 0; else echo 1; fi ;;
    sys.powerctl) if [ "$scenario" = stopping ]; then echo reboot; fi ;;
  esac
}
sleep() {
  ticks=$((ticks+1))
  case "$scenario" in
    good) echo "boot-B 123 $ticks" > ota_pulse ;;
    stale) echo "boot-A 123 $ticks" > ota_pulse ;;
    changing) echo "boot-B 321 $ticks" > ota_pulse ;;
    replaced) echo "boot-A 1.6.80" > ota_trial ;;
  esac
}
"""


def simulate(directory, script, scenario, version="1.6.78"):
    script = script.replace("D=/data/local/openstation", 'D="$PWD"')
    script = script.replace("/proc/sys/kernel/random/boot_id", "mock_boot_id")
    if os.name == "nt":  # Limit slow Git Bash process creation.
        script = script.replace('"$n" -lt 96', '"$n" -lt 12').replace('"$seen" -lt 36', '"$seen" -lt 10').replace('"$seen" -ge 36', '"$seen" -ge 10')
    assert "/data/local/openstation" not in script
    subprocess.run([BASH, "-c", MOCK + script, "ota-test", version],
                   cwd=directory, env=dict(os.environ, scenario=scenario),
                   check=True, timeout=30, capture_output=True)


class TrialTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.write("mock_boot_id", "boot-A\n")
        self.write("firmware_manifest.json", "old manifest")
        self.write("openstationd", '#!/bin/sh\nif [ "$1" = --version ]; then echo "openstationd 1.6.77"; else echo restarted > restarted; fi\n')
        (self.root / "openstationd").chmod(0o755)
        (self.root / "ota_tmp").mkdir()
        self.write("ota_tmp/openstationd", "candidate")
        self.write("ota_apply.sh", "in progress")

    def write(self, name, text):
        (self.root / name).write_bytes(text.encode())

    def stage(self):
        simulate(self.root, PREPARE, "")
        (self.root / "ota_trial.tmp").rename(self.root / "ota_trial")
        self.write("ota_committed", "boot-A 1.6.78\n")
        (self.root / "ota_apply.sh").unlink()
        self.write("openstationd", "candidate")
        self.write("firmware_manifest.json", "new manifest")
        self.write("openstationd.ready", "123 1.6.78\n")
        self.write("ota_pulse", "boot-B 123 1\n")
        self.write("mock_boot_id", "boot-B\n")

    def test_confirm_new_boot(self):
        self.stage()
        simulate(self.root, GUARD, "good")
        self.assertFalse((self.root / "openstationd.prev").exists())
        self.assertFalse((self.root / "ota_trial").exists())
        self.assertEqual((self.root / "openstationd").read_text(), "candidate")

    def test_no_confirmation_in_same_boot_or_during_shutdown(self):
        self.stage()
        self.write("mock_boot_id", "boot-A\n")
        simulate(self.root, GUARD, "good")
        self.write("mock_boot_id", "boot-B\n")
        for mode in ("early", "stopping", "replaced"):
            simulate(self.root, GUARD, mode)
            self.assertTrue((self.root / "ota_trial").exists())
            self.assertTrue((self.root / "openstationd.prev").exists())
            self.assertEqual((self.root / "openstationd").read_text(), "candidate")

    def test_no_swap_without_backup(self):
        (self.root / "openstationd").unlink()
        with self.assertRaises(subprocess.CalledProcessError):
            simulate(self.root, PREPARE, "")
        self.assertFalse((self.root / "ota_trial.tmp").exists())
        self.assertTrue((self.root / "ota_last_error.txt").exists())

    def test_power_loss_during_install_even_if_next_daemon_is_alive(self):
        self.stage()
        (self.root / "ota_committed").unlink()
        self.write("ota_apply.sh", "in progress")
        simulate(self.root, GUARD, "good")
        self.assertTrue((self.root / "ota_apply.failed.sh").exists())
        self.assertTrue((self.root / "restarted").exists())
        self.assertEqual((self.root / "firmware_manifest.json").read_text(), "old manifest")

    def test_rom_fallback_only_for_exact_previous_binary(self):
        self.stage()
        simulate(self.root, GUARD, "good", "1.6.77")
        self.assertTrue((self.root / "ota_trial").exists())
        self.write("openstationd", (self.root / "openstationd.prev").read_text())
        simulate(self.root, GUARD, "good", "1.6.77")
        self.assertFalse((self.root / "ota_trial").exists())
        self.assertFalse((self.root / "restarted").exists())
        self.assertEqual((self.root / "firmware_manifest.json").read_text(), "old manifest")

    def test_stalled_daemon(self):
        self.rollback("stalled")

    def test_previous_boot_pulse(self):
        self.rollback("stale")

    def test_wrong_pid(self):
        self.rollback("changing")

    def rollback(self, scenario):
        self.stage()
        simulate(self.root, GUARD, scenario)
        self.assertTrue((self.root / "restarted").exists())
        self.assertTrue((self.root / "ota_last_error.txt").exists())
        self.assertFalse((self.root / "ota_committed").exists())
        self.assertFalse((self.root / "ota_trial").exists())
        self.assertEqual((self.root / "firmware_manifest.json").read_text(), "old manifest")


if __name__ == "__main__":
    unittest.main()
