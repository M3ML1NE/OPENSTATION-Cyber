#include "zigbee/zigbee_manager.hpp"
#include "zigbee/zigbee_protocol.hpp"

#include <cassert>
#include <cstdint>
#include <vector>

namespace openstation {

struct ZigbeeButtonTest {
    static void run() {
        using namespace zigbee;

        // Model matching and frame/action helpers
        assert(is_aqara_t1_button("lumi.remote.b1acn02"));
        assert(is_aqara_t1_button("WXKG13LM"));
        assert(!is_aqara_t1_button("lumi.remote.b1acn01"));
        assert(!is_aqara_t1_button("Button"));
        assert(!is_aqara_t1_button(""));

        const std::vector<uint8_t> expected_write{0x14, 0x5F, 0x11, 0x42, 0x02, 0x09, 0x00, 0x20, 0x01};
        assert(aqara_event_mode_write(0x42) == expected_write);

        assert(std::string(aqara_button_action(0)) == "hold");
        assert(std::string(aqara_button_action(1)) == "single");
        assert(std::string(aqara_button_action(2)) == "double");
        assert(std::string(aqara_button_action(3)) == "triple");
        assert(std::string(aqara_button_action(4)) == "quadruple");
        assert(std::string(aqara_button_action(5)) == "quintuple");
        assert(std::string(aqara_button_action(6)) == "many");
        assert(aqara_button_action(7) == nullptr);
        assert(aqara_button_action(254) == nullptr);
        assert(std::string(aqara_button_action(255)) == "release");
        assert(aqara_button_action(256) == nullptr);

        // Live 0x0012 PresentValue report decoding
        uint8_t cmd_id = 0, tsn = 0;
        bool cluster_spec = false;
        const std::vector<uint8_t> live_uint8{0x08, 0x11, 0x0A, 0x55, 0x00, 0x20, 0x01};
        assert(decode_zcl_frame(0x0012, 1, live_uint8, cmd_id, tsn, cluster_spec, false).empty());
        auto parsed = decode_zcl_frame(0x0012, 1, live_uint8, cmd_id, tsn, cluster_spec, true);
        assert(parsed.size() == 1 && parsed[0].key == "action" && parsed[0].str_val == "single");
        assert(cmd_id == 0x0A && tsn == 0x11 && !cluster_spec);

        const std::vector<uint8_t> live_uint16_release{0x18, 0x12, 0x0A, 0x55, 0x00, 0x21, 0xFF, 0x00};
        parsed = decode_zcl_frame(0x0012, 1, live_uint16_release, cmd_id, tsn, cluster_spec, true);
        assert(parsed.size() == 1 && parsed[0].str_val == "release");

        const std::vector<uint8_t> live_enum8_double{0x18, 0x13, 0x0A, 0x55, 0x00, 0x30, 0x02};
        parsed = decode_zcl_frame(0x0012, 1, live_enum8_double, cmd_id, tsn, cluster_spec, true);
        assert(parsed.size() == 1 && parsed[0].str_val == "double");

        const std::vector<uint8_t> live_enum16_hold{0x18, 0x14, 0x0A, 0x55, 0x00, 0x31, 0x00, 0x00};
        parsed = decode_zcl_frame(0x0012, 1, live_enum16_hold, cmd_id, tsn, cluster_spec, true);
        assert(parsed.size() == 1 && parsed[0].str_val == "hold");

        // Reject Read Attributes response, wrong endpoint, cluster-specific frame, and unknown value
        const std::vector<uint8_t> read_rsp{0x18, 0x15, 0x01, 0x55, 0x00, 0x00, 0x20, 0x01};
        assert(decode_zcl_frame(0x0012, 1, read_rsp, cmd_id, tsn, cluster_spec, true).empty());
        assert(decode_zcl_frame(0x0012, 2, live_uint8, cmd_id, tsn, cluster_spec, true).empty());
        const std::vector<uint8_t> specific{0x19, 0x16, 0x0A, 0x55, 0x00, 0x20, 0x01};
        assert(decode_zcl_frame(0x0012, 1, specific, cmd_id, tsn, cluster_spec, true).empty());
        const std::vector<uint8_t> invalid_val{0x18, 0x17, 0x0A, 0x55, 0x00, 0x20, 0x07};
        assert(decode_zcl_frame(0x0012, 1, invalid_val, cmd_id, tsn, cluster_spec, true).empty());

        // Manager behavior: 0x0006 suppression, live 0x0012 dedup, event mode config, rejoin ordering
        ZigbeeManager mgr;
        mgr.pan_id_ = 0x1A62;
        mgr.coord_ieee_ = 0x00124B0000000001ULL;
        for (size_t i = 0; i < mgr.nwk_key_.size(); ++i) mgr.nwk_key_[i] = static_cast<uint8_t>(i + 1);

        const uint64_t btn_ieee = 0x54EF4410006F30ACULL;
        ZigbeeDevice btn;
        btn.ieee = btn_ieee;
        btn.short_addr = 0x2CFF;
        btn.model = "lumi.remote.b1acn02";
        btn.manufacturer = "LUMI";
        btn.endpoints = {1};
        btn.in_clusters = {0x0000, 0x0003, 0x0001};
        btn.out_clusters = {0x0003, 0x0019, 0x0006};
        btn.rx_on_when_idle = false;
        mgr.devices_[btn_ieee] = btn;

        auto& dev = mgr.devices_.at(btn_ieee);
        mgr.update_device_category_locked(dev);
        assert(dev.category == "button");

        // Waiting for TCLK prevents premature event-mode write
        mgr.tclk_pending_[btn_ieee] = true;
        mgr.configure_button_locked(dev, false);
        assert(mgr.indirect_queue_.empty());
        mgr.tclk_pending_.erase(btn_ieee);

        // First configure queues one AqaraEventMode indirect write
        mgr.configure_button_locked(dev, false);
        assert(mgr.indirect_queue_.size() == 1);
        assert(mgr.indirect_queue_.front().kind == PendingWrite::AqaraEventMode);
        assert(mgr.indirect_queue_.front().dst_short == 0x2CFF);
        const uint8_t first_tsn = mgr.zcl_tsn_;

        // Throttled without force
        mgr.configure_button_locked(dev, false);
        assert(mgr.indirect_queue_.size() == 1);
        assert(mgr.zcl_tsn_ == first_tsn);

        // Forced configure replaces old pending AqaraEventMode instead of stacking
        mgr.configure_button_locked(dev, true);
        assert(mgr.indirect_queue_.size() == 1);
        assert(mgr.indirect_queue_.front().kind == PendingWrite::AqaraEventMode);
        assert(mgr.zcl_tsn_ == static_cast<uint8_t>(first_tsn + 1));

        // 0x0006 on/off report and toggle command must not become switch state or fake click
        const std::vector<uint8_t> on_report{0x18, 0x20, 0x0A, 0x00, 0x00, 0x10, 0x01};
        dev.button_event_mode = true;
        dev.reported.clear();
        mgr.handle_zcl_message(dev, 0x0006, 1, on_report);
        assert(!dev.has_cluster(0x0006));
        assert(!dev.has_on);
        assert(dev.reported.empty());
        assert(dev.category == "button");

        const std::vector<uint8_t> toggle_cmd{0x11, 0x21, 0x02};
        dev.button_event_mode = true;
        dev.reported.clear();
        mgr.handle_zcl_message(dev, 0x0006, 1, toggle_cmd);
        assert(!dev.button_event_mode);
        assert(dev.last_action.empty());
        assert(dev.reported.empty());

        // Live 0x0012 report marks event mode active and deduplicates retransmits by (tsn, action)
        dev.reported.clear();
        mgr.handle_zcl_message(dev, 0x0012, 1, live_uint8);
        assert(dev.button_event_mode);
        assert(dev.last_action == "single");
        assert(dev.reported.size() == 1 && dev.reported[0] == "action");

        // Same TSN + same action within 3s is suppressed
        dev.reported.clear();
        mgr.handle_zcl_message(dev, 0x0012, 1, live_uint8);
        assert(dev.reported.empty());

        // Same action with a new TSN is a genuine second press and must NOT be suppressed
        const std::vector<uint8_t> second_single{0x18, 0x19, 0x0A, 0x55, 0x00, 0x20, 0x01};
        dev.reported.clear();
        mgr.handle_zcl_message(dev, 0x0012, 1, second_single);
        assert(dev.reported.size() == 1 && dev.reported[0] == "action");
        assert(dev.last_action == "single");

        // Once button_event_mode is true, non-forced configure does nothing
        mgr.indirect_queue_.clear();
        mgr.configure_button_locked(dev, false);
        assert(mgr.indirect_queue_.empty());

        // Non-T1 devices still record cluster 0x0006 and on_state
        const uint64_t plug_ieee = 0x00158D0000009999ULL;
        ZigbeeDevice plug;
        plug.ieee = plug_ieee;
        plug.short_addr = 0x3344;
        plug.model = "TS011F";
        plug.rx_on_when_idle = true;
        mgr.devices_[plug_ieee] = plug;
        auto& plug_dev = mgr.devices_.at(plug_ieee);
        mgr.handle_zcl_message(plug_dev, 0x0006, 1, on_report);
        assert(plug_dev.has_cluster(0x0006) && plug_dev.has_on && plug_dev.on_state);

        // End-to-end encrypted NWK Rejoin Request from old short address 0x1234
        dev.button_event_mode = false;
        mgr.indirect_queue_.clear();
        mgr.configure_button_locked(dev, true);
        assert(mgr.indirect_queue_.size() == 1);
        assert(mgr.indirect_queue_.front().kind == PendingWrite::AqaraEventMode);

        // Stale event-mode write must be replaced behind the Rejoin Response
        const std::vector<uint8_t> rejoin_req_pay{0x06, 0x80}; // cap: sleepy (rx_on=0)
        const auto rejoin_nwk = build_nwk_frame(
            1, 0x0000, 0x1234, 0x05, rejoin_req_pay, true, mgr.nwk_key_, 10, btn_ieee, true, 0, false);
        const auto rejoin_mac_psdu = build_mac_data_short(0x07, mgr.pan_id_, 0x0000, 0x1234, true, rejoin_nwk);
        MacFrame mac;
        assert(parse_mac_frame(rejoin_mac_psdu, mac));
        mgr.handle_nwk_frame(mac, 180, -55);

        assert(mgr.indirect_queue_.size() == 2);
        const auto& first = mgr.indirect_queue_[0];
        const auto& second = mgr.indirect_queue_[1];
        assert(first.kind == PendingWrite::RejoinResponse);
        assert(first.dst_ieee == btn_ieee);
        assert(first.dst_short == 0x1234); // Replies to address button still polls with
        assert(second.kind == PendingWrite::AqaraEventMode);
        assert(second.dst_ieee == btn_ieee);
        assert(second.dst_short == 0x2CFF); // Subsequent write targets assigned short address

        MacFrame rsp_mac;
        assert(parse_mac_frame(first.mac_psdu, rsp_mac));
        assert(rsp_mac.dst_short == 0x1234);
        NwkFrame rsp_nwk;
        assert(parse_nwk_frame(rsp_mac.payload, mgr.nwk_key_, mgr.coord_ieee_, rsp_nwk));
        assert(rsp_nwk.frame_type == 1 && rsp_nwk.payload.size() == 4);
        assert(rsp_nwk.payload[0] == 0x07); // Rejoin Response
        assert(read_le16(rsp_nwk.payload.data() + 1) == 0x2CFF); // Assigned address
        assert(rsp_nwk.payload[3] == 0x00); // Success

        // A second rejoin replaces both prior RejoinResponse and AqaraEventMode without duplication
        mgr.handle_nwk_frame(mac, 180, -55);
        assert(mgr.indirect_queue_.size() == 2);
        assert(mgr.indirect_queue_[0].kind == PendingWrite::RejoinResponse);
        assert(mgr.indirect_queue_[1].kind == PendingWrite::AqaraEventMode);
    }
};

} // namespace openstation

int main() {
    openstation::ZigbeeButtonTest::run();
    return 0;
}
