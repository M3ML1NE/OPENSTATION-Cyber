#include "config.hpp"
#include <cassert>

int main() {
    using openstation::AudioConfig;
    AudioConfig a;
    for (bool enabled : {false, true}) {
        AudioConfig::hdmi_max = enabled;
        for (bool on : {false, true}) {
            AudioConfig::tv_on.store(on);
            a.output_route = "auto";
            assert(a.effective_route() == (!enabled ? "auto" : on ? "hdmi" : "speakers"));
            assert(a.output_route == "auto");
            for (auto r : {"hdmi", "speakers", "headphones", "both"}) {
                a.output_route = r;
                assert(a.effective_route() == r);
            }
        }
    }
}
