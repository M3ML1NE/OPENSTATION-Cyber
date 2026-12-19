#include "hw/alsa_card_discovery.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

int main() {
    using namespace openstation::hw;

    // 1. Healthy Station Max: card 0 = AMLAUGESOUND, card 1 = Loopback
    {
        const std::string cards_txt =
            " 0 [AMLAUGESOUND   ]: AML-AUGESOUND - AML-AUGESOUND\n"
            "                      AML-AUGESOUND\n"
            " 1 [Loopback       ]: Loopback - Loopback\n"
            "                      Loopback 1\n";
        const auto cards = parse_asound_cards(cards_txt);
        assert(cards.size() == 2);
        assert(cards[0].index == 0 && cards[0].id == "AMLAUGESOUND");
        assert(cards[1].index == 1 && cards[1].id == "Loopback");
        const auto hw = find_primary_hw_card(cards);
        assert(hw.has_value());
        assert(hw->index == 0);
        assert(format_cards_summary(cards) == "0:AMLAUGESOUND,1:Loopback");
    }

    // 2. Boot race: Loopback registered as card 0, AMLAUGESOUND landed on card 1
    {
        const std::string cards_txt =
            " 0 [Loopback       ]: Loopback - Loopback\n"
            "                      Loopback 1\n"
            " 1 [AMLAUGESOUND   ]: AML-AUGESOUND - AML-AUGESOUND\n"
            "                      AML-AUGESOUND\n";
        const auto cards = parse_asound_cards(cards_txt);
        const auto hw = find_primary_hw_card(cards);
        assert(hw.has_value());
        assert(hw->index == 1);
        assert(hw->id == "AMLAUGESOUND");
        assert(format_cards_summary(cards) == "0:Loopback,1:AMLAUGESOUND");

        const std::string pcm_txt =
            "00-00: Loopback PCM : Loopback PCM : playback 8 : capture 8\n"
            "00-01: Loopback PCM : Loopback PCM : playback 8 : capture 8\n"
            "01-00: TDM-A-sy6045s-hifi-alsaPORT-i2s multicodec-0 :  : playback 1 : capture 1\n"
            "01-01: PDM-dummy-alsaPORT-pdm dummy-1 :  : capture 1\n"
            "01-02: SPDIF-B-dummy-alsaPORT-spdif dummy-2 :  : playback 1\n"
            "01-03: TDM-C-dummy-alsaPORT-i2s2hdmi dummy-3 :  : playback 1 : capture 1\n";
        const auto pcms = parse_asound_pcm(pcm_txt);
        const auto cap = select_capture_pcm_candidates(pcms, hw->index);
        assert(!cap.empty());
        assert(cap[0].dev_path == "/dev/snd/pcmC1D1c");
        assert(cap[1].dev_path == "/dev/snd/pcmC1D0c");
        for (const auto& c : cap) {
            assert(c.dev_path.find("pcmC0") == std::string::npos);
        }

        const std::string pcms_rev =
            "01-00: TDM-A-tlv320-alsaPORT-i2s multicodec-0 :  : playback 1 : capture 1\n"
            "01-01: DAI-1-dummy :  : capture 1\n";
        const auto parsed_rev = parse_asound_pcm(pcms_rev);
        const auto forced_d1 = select_capture_pcm_candidates(parsed_rev, 1, 1);
        assert(!forced_d1.empty());
        assert(forced_d1[0].dev_path == "/dev/snd/pcmC1D1c");

        const auto play_spk = select_playback_pcm_candidates(pcms, hw->index, false);
        assert(!play_spk.empty());
        assert(play_spk[0].dev_path == "/dev/snd/pcmC1D0p");
        const auto play_hdmi = select_playback_pcm_candidates(pcms, hw->index, true);
        assert(!play_hdmi.empty());
        assert(play_hdmi[0].dev_path == "/dev/snd/pcmC1D3p");
    }

    // 3. Hardware missing / wrong DTB: ONLY Loopback exists at card 0
    {
        const std::string cards_txt =
            " 0 [Loopback       ]: Loopback - Loopback\n"
            "                      Loopback 1\n";
        const auto cards = parse_asound_cards(cards_txt);
        const auto hw = find_primary_hw_card(cards);
        assert(!hw.has_value());
        assert(format_cards_summary(cards) == "0:Loopback");

        const std::string pcm_txt =
            "00-00: Loopback PCM : Loopback PCM : playback 8 : capture 8\n"
            "00-01: Loopback PCM : Loopback PCM : playback 8 : capture 8\n";
        const auto pcms = parse_asound_pcm(pcm_txt);
        assert(select_capture_pcm_candidates(pcms, -1).empty());
        assert(select_playback_pcm_candidates(pcms, -1, false).empty());
    }

    // 4. Empty or missing /proc/asound/cards
    {
        assert(!find_primary_hw_card(parse_asound_cards("")).has_value());
        assert(format_cards_summary({}) == "none");
    }

    // 5. Bootloader DT id extraction from misc backup blob + i2c modalias parsing
    {
        static constexpr char kBlob[] =
            "uboot-command\0\0\0setenv bootargs \"init=/init androidboot.hardware.revision=3 androidboot.hardware.amlogic_dt_id=g12a_s905x2_rev3\"";
        const std::string blob(kBlob, sizeof(kBlob) - 1);
        assert(extract_amlogic_dt_id_from_blob(blob) == "g12a_s905x2_rev3");
        assert(parse_i2c_audio_codec_tag("i2c:tas5825m") == "tas5825m");
        assert(parse_i2c_audio_codec_tag("i2c:es7210_2ch") == "es7210");
        assert(parse_i2c_audio_codec_tag("i2c:ltr308").empty());
    }

    // 6. sysfs I2C codec scan differentiates bound drivers from unbound DTB nodes
#if !defined(_WIN32)
    {
        const char* base_tmp = (::access("/tmp", W_OK | X_OK) == 0) ? "/tmp" : "/data/local/tmp";
        std::string tmpl_str = std::string(base_tmp) + "/os_i2c_test_XXXXXX";
        std::string tmpl_buf = tmpl_str;
        char* root = ::mkdtemp(&tmpl_buf[0]);
        assert(root != nullptr);
        std::string rdir(root);
        std::string d_bound = rdir + "/2-002a";
        std::string d_unbound = rdir + "/0-0008";
        assert(::mkdir(d_bound.c_str(), 0755) == 0);
        assert(::mkdir(d_unbound.c_str(), 0755) == 0);
        if (FILE* f = std::fopen((d_bound + "/modalias").c_str(), "wb")) {
            std::fputs("i2c:sy6045s\n", f);
            std::fclose(f);
        }
        if (FILE* f = std::fopen((d_unbound + "/modalias").c_str(), "wb")) {
            std::fputs("i2c:es8156\n", f);
            std::fclose(f);
        }
        assert(::symlink("/sys/bus/i2c/drivers/sy6045s", (d_bound + "/driver").c_str()) == 0);

        const std::string got = scan_sysfs_i2c_audio_codecs(rdir.c_str());
        assert(got == "0-0008:es8156(no-drv),2-002a:sy6045s");

        ::unlink((d_bound + "/driver").c_str());
        ::unlink((d_bound + "/modalias").c_str());
        ::unlink((d_unbound + "/modalias").c_str());
        ::rmdir(d_bound.c_str());
        ::rmdir(d_unbound.c_str());
        ::rmdir(rdir.c_str());
    }
#endif

    return 0;
}
