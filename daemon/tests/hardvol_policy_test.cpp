#include "hw/hardvol_curves.hpp"

#include <cassert>
#include <string>

int main() {
    using namespace openstation;

    // Ergonomic speaker curve endpoints and midpoints
    assert(curve_base_speaker_reg(0) == 3);
    assert(curve_base_speaker_reg(1) == 124);
    assert(curve_base_speaker_reg(10) == 173);
    assert(curve_base_speaker_reg(20) == 185);
    assert(curve_base_speaker_reg(50) == 215);
    assert(curve_base_speaker_reg(100) == 255);

    // Out-of-bounds clamping & monotonic non-decreasing behavior across 0..100%
    assert(curve_base_speaker_reg(-10) == 3);
    assert(curve_base_speaker_reg(150) == 255);
    assert(curve_base_headphone_reg(0) == 0);
    assert(curve_base_headphone_reg(100) == 196);
    for (int p = 1; p <= 100; ++p) {
        assert(curve_base_speaker_reg(p) >= curve_base_speaker_reg(p - 1));
        assert(curve_base_headphone_reg(p) >= curve_base_headphone_reg(p - 1));
    }
    // Smooth progression after 10%: each 1% step stays within <= 2 register steps (1.0 dB).
    for (int p = 11; p <= 100; ++p) {
        assert(curve_base_speaker_reg(p) - curve_base_speaker_reg(p - 1) <= 2);
    }

    // Channel unity / AudioFlinger -4.25 dB compensation constants
    assert(kSy6045sChannelUnityReg == 159);
    assert(kSy6045sAfCompChannelReg == 167);
    assert(kTas5825mAnalogUnityReg == 31);
    assert(kTas5825mDigitalUnityReg == 207);

    // Trim computation and saturation clamping
    int woo = -1, twe = -1, hp = -1;
    compute_amp_curve_regs(0, 12, -8, 15, woo, twe, hp);
    assert(woo == 3 && twe == 3 && hp == 0);

    compute_amp_curve_regs(50, 0, 0, 0, woo, twe, hp);
    assert(woo == 215 && twe == 215 && hp == 166);

    compute_amp_curve_regs(100, 40, -40, 40, woo, twe, hp);
    assert(woo == 255 && twe == 215 && hp == 236);

    compute_amp_curve_regs(1, -100, 100, -100, woo, twe, hp);
    assert(woo == 84 && twe == 164 && hp == 46);

    // Flat Android device_volume_tables.xml marker and curves
    const std::string flat_xml = openstation_flat_volume_tables_xml();
    assert(is_openstation_flat_volume_tables(flat_xml));
    assert(flat_xml.find("SPEAKER_VOLUME_CURVE_DEFAULT") != std::string::npos);
    assert(flat_xml.find("SPEAKER_VOLUME_CURVE_WITH_EQ_HEADROOM") != std::string::npos);
    assert(flat_xml.find("HEADSET_VOLUME_CURVE_DEFAULT") != std::string::npos);
    assert(flat_xml.find("HEADSET_VOLUME_CURVE_WITH_EQ_HEADROOM") != std::string::npos);
    assert(flat_xml.find("<point>1,0</point>") != std::string::npos);
    assert(flat_xml.find("<point>100,0</point>") != std::string::npos);

    const std::string stock_xml =
        "<volumes><reference name=\"SPEAKER_VOLUME_CURVE_DEFAULT\">"
        "<point>20,-4125</point><point>100,-425</point></reference></volumes>";
    assert(!is_openstation_flat_volume_tables(stock_xml));

    return 0;
}
