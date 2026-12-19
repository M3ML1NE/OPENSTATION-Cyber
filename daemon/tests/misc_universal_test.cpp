#include "hw/misc_universal.hpp"

#include <cassert>
#include <string>
#include <vector>

int main() {
    using namespace openstation::hw;

    // Without a board: factory aml_dt/hw_rev stay in force (safe for every revision incl. TI 0008)
    const std::string plain = build_universal_misc_command();
    assert(plain == "setenv silent 0;setenv lock 10000000;setenv avb2 1;setenv jtag disable;saveenv;");
    assert(plain.find("bootargs") == std::string::npos);
    assert(plain.find("bootm") == std::string::npos);

    const std::string intel = build_universal_misc_command("g12a_s905x2_rev35f", 4);
    assert(intel.find("setenv aml_dt g12a_s905x2_rev35f;setenv hw_rev 4;saveenv;") != std::string::npos);
    // Unsafe tokens are dropped instead of being injected into the U-Boot shell
    assert(build_universal_misc_command("rev;reset", 4) == plain);
    assert(build_universal_misc_command("g12a_s905x2_rev35f", 0) == plain);

    // BCB block: tag at 0, command at 64, bytes after 2 KiB untouched
    std::vector<uint8_t> buf(4096, 0xAB);
    assert(write_bcb_command(buf, intel));
    assert(std::string(reinterpret_cast<char*>(buf.data())) == "uboot-command");
    assert(std::string(reinterpret_cast<char*>(buf.data() + 64)) == intel);
    assert(buf[2047] == 0 && buf[2048] == 0xAB && buf[4095] == 0xAB);
    assert(!write_bcb_command(buf, std::string(800, 'x')));

    MiscInfo u = inspect_misc_block(buf.data(), buf.size());
    assert(u.kind == MiscKind::Universal && u.dt_id == "g12a_s905x2_rev35f");

    std::vector<uint8_t> legacy(2048, 0);
    const std::string lcmd = "setenv silent 0;saveenv;setenv bootargs \"init=/init androidboot.serialno=X10PBB0005RM1K "
                             "androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev375f\";bootm ${loadaddr};";
    assert(write_bcb_command(legacy, lcmd));
    MiscInfo l = inspect_misc_block(legacy.data(), legacy.size());
    assert(l.kind == MiscKind::Legacy);
    assert(l.serial == "X10PBB0005RM1K");
    assert(l.dt_id == "g12a_s905x2_rev375f");

    std::vector<uint8_t> zeros(2048, 0);
    assert(inspect_misc_block(zeros.data(), zeros.size()).kind == MiscKind::Empty);
    std::vector<uint8_t> rec(2048, 0);
    std::string tag = "boot-recovery";
    std::copy(tag.begin(), tag.end(), rec.begin());
    assert(inspect_misc_block(rec.data(), rec.size()).kind == MiscKind::Other);
    return 0;
}
