#include "zigbee/zigbee_protocol.hpp"
#include "zigbee/zigbee_manager.hpp"
#include "net/zigbee_mqtt.hpp"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

int main() {
    using namespace openstation::zigbee;
    {
        openstation::ZigbeeDevice trv;
        trv.model = "YNDX-00518";
        trv.in_clusters = {0x0006, 0x0201};
        trv.update_hvac("heat", false);
        trv.update_hvac("auto", false);
        assert(trv.hvac_mode == "auto");
        for (auto mode : {"heat", "auto", "off", "auto"}) {
            trv.update_hvac(mode, true);
            trv.update_hvac("auto", false);
            assert(trv.has_hvac_mode && trv.hvac_mode == mode);
            assert(trv.has_on && trv.on_state == (trv.hvac_mode != "off"));
        }
        trv.set_target(22.5, false);
        assert(trv.has_target_temp && trv.target_temp_c == 22.5 && !trv.received_setpoint);
        trv.set_target(21.0, true);
        assert(trv.target_temp_c == 21.0 && trv.received_setpoint);
        openstation::ZigbeeDevice other;
        other.in_clusters = trv.in_clusters;
        other.update_hvac("off", true);
        other.update_hvac("auto", false);
        assert(other.hvac_mode == "auto" && other.on_state);
    }
    {
        struct Radio {
            std::vector<std::string> events;
            void control_device(const std::string& id, const std::string& command, int n = -1) {
                assert(id == "abcd");
                events.push_back(command + ":" + std::to_string(n));
            }
        } radio;
        handle_mqtt_command("zigbee/abcd/set_mode", "cool", radio);
        handle_mqtt_command("zigbee/abcd/set_mode", "off", radio);
        handle_mqtt_command("zigbee/abcd/set_mode", "OFF", radio);
        handle_mqtt_command("zigbee/abcd/set_mode", "heat", radio);
        handle_mqtt_command("zigbee/abcd/set_temp", "22.5", radio);
        handle_mqtt_command("zigbee/abcd/set", R"({"temperature":5,"hvac_mode":"auto"})", radio);
        handle_mqtt_command("zigbee/abcd/set", R"({"state":"ON","brightness":254})", radio);
        handle_mqtt_command("zigbee/abcd/set", "OFF", radio);
        handle_mqtt_command("zigbee/abcd/set", R"({"temperature":100,"hvac_mode":"bad"})", radio);
        handle_mqtt_command("zigbee/abcd/set_temp", "22C", radio);
        handle_mqtt_command("zigbee/abcd/set_mode", "unknown", radio);
        handle_mqtt_command("zigbee/abcd/other/set", "ON", radio);
        assert((radio.events == std::vector<std::string>{"hvac_mode:3", "hvac_mode:0", "hvac_mode:0",
                "hvac_mode:4", "target_temp:225", "target_temp:50", "hvac_mode:1", "on:-1",
                "brightness:100", "off:-1"}));
    }

    {
        struct Item { uint64_t dst_ieee; bool is_assoc_rsp; PendingWrite kind; };
        using K = PendingWrite;
        std::vector<Item> queue{{1,false,K::Mode}, {1,false,K::Setpoint}, {1,false,K::Setpoint},
                                {2,false,K::Setpoint}, {1,true,K::Other}};
        replace_pending_write(queue, 1, K::Setpoint);
        assert(queue.size() == 3 && queue[0].kind == K::Mode && queue[1].dst_ieee == 2);
        queue.push_back({1,false,K::Setpoint});
        replace_pending_write(queue, 1, K::Mode);
        assert(queue.size() == 3 && queue[1].is_assoc_rsp && queue.back().kind == K::Setpoint);
        assert(!valid_hvac_mode(-1) && !valid_hvac_mode(2) && valid_hvac_mode(4));
        assert(pairing_seconds("ON") == 60 && pairing_seconds("1") == 60);
        assert(pairing_seconds("OFF") == 0 && pairing_seconds("120") == 120);
        for (auto bad : {"", "5s", "-1", "255", "nan", "unknown"}) assert(pairing_seconds(bad) == -1);
    }
    {
        openstation::ZigbeeDevice valve;
        valve.ieee = 0xaa;
        valve.name = "Valve";
        valve.model = "yndx00518";
        valve.category = "thermostat";
        valve.has_battery = true;
        const auto id = ieee_to_hex(valve.ieee);
        openstation::MqttConfig cfg;
        cfg.base_topic = "house/a";
        auto topics = make_topics(cfg, {valve}, false);
        assert(topics.size() == 3);
        const auto discovery = "homeassistant/climate/openstation_zb_" + id + "/config";
        openstation::json::Value data;
        assert(openstation::json::Parser::parse(topics.at(discovery), data));
        assert(data.get("max_temp")->as_int() == 30);
        assert(data.get("mode_cmd_t")->as_str() == "house/a/zigbee/" + id + "/set_mode");
        cfg.zigbee_mirror = cfg.zigbee_pairing = true;
        topics = make_topics(cfg, {valve}, true);
        assert(topics.at("house/a/zigbee/permit_join/state") == "ON");
        assert(topics.count("zigbee2mqtt/Valve") == 1);
        assert(mirror_command("zigbee2mqtt/Valve/set_temp", {valve}) == "zigbee/" + id + "/set_temp");
        assert(mirror_command("zigbee2mqtt/Valve/set", {valve, valve}).empty());
        assert(!make_topics(cfg, {valve, valve}, false).count("zigbee2mqtt/Valve"));

        RetainedTopics cache;
        Topics broker;
        bool fail = true;
        int writes = 0;
        auto send = [&](const std::string& topic, const std::string& value) {
            ++writes;
            if (fail && topic == discovery) return false;
            if (value.empty()) broker.erase(topic);
            else broker[topic] = value;
            return true;
        };
        cache.sync("host", 1883, topics, true, send);
        assert(broker.size() == topics.size() - 1);
        writes = 0;
        fail = false;
        cache.sync("host", 1883, topics, false, send);
        assert(writes == 1 && broker == topics);
        broker.clear();
        cache.sync("host", 1883, topics, true, send);
        assert(broker == topics);
        valve.name = "New";
        cfg.base_topic = "house/b";
        cfg.discovery = false;
        topics = make_topics(cfg, {valve}, false);
        fail = true;
        cache.sync("host", 1883, topics, true, send);
        assert(broker.count(discovery) && !broker.count("zigbee2mqtt/Valve"));
        fail = false;
        cache.sync("host", 1883, topics, false, send);
        assert(broker == topics && topics.size() == 3 && topics.count("zigbee2mqtt/New"));
        cache.sync("host", 1883, {}, false, send);
        assert(broker.empty());
    }

    // 1. Verify Yandex 55..AA mux codec matches real captured station packets byte-for-byte
    {
        const std::vector<uint8_t> real_boot_spinel{0x55, 0x90, 0x08, 0x00, 0x08, 0xFC,
                                                    0x7E, 0x80, 0x06, 0x00, 0x70, 0xEE, 0x74, 0x7E, 0xAA};
        const std::vector<uint8_t> sp{0x80, 0x06, 0x00, 0x70};
        const auto hdlc = hdlc_encode(sp);
        assert(hdlc == (std::vector<uint8_t>{0x7E, 0x80, 0x06, 0x00, 0x70, 0xEE, 0x74, 0x7E}));
        const auto mux = encode_mux_spinel(hdlc);
        assert(mux == real_boot_spinel);

        MuxParser mp;
        std::vector<MuxFrame> frames;
        // Feed fragmented chunks + junk byte 0xFF
        const uint8_t junk = 0xFF;
        mp.feed(&junk, 1, frames);
        mp.feed(mux.data(), 5, frames);
        assert(frames.empty());
        mp.feed(mux.data() + 5, mux.size() - 5, frames);
        assert(frames.size() == 1);
        assert(frames[0].cmd == 0x90);
        assert(frames[0].payload == hdlc);

        HdlcParser hp;
        std::vector<std::vector<uint8_t>> spinels;
        hp.feed(frames[0].payload.data(), frames[0].payload.size(), spinels);
        assert(spinels.size() == 1);
        assert(spinels[0] == sp);
    }

    // 2. Verify HDLC escaping for reserved bytes (0x7E, 0x7D, 0x11, 0x13, 0xF8)
    {
        const std::vector<uint8_t> tricky{0x81, 0x7E, 0x7D, 0x11, 0x13, 0xF8, 0x42};
        const auto encoded = hdlc_encode(tricky);
        for (size_t i = 1; i + 1 < encoded.size(); ++i) {
            assert(encoded[i] != 0x7E);
        }
        HdlcParser hp;
        std::vector<std::vector<uint8_t>> out;
        hp.feed(encoded.data(), encoded.size(), out);
        assert(out.size() == 1 && out[0] == tricky);
    }

    // 3. Verify Zigbee AES-128-MMO known test vectors (Zigbee Specification B.6)
    {
        // "C0" (1 byte 0xC0) -> standard B.6 vector: ae 3a 10 2a ... let's also verify non-zero & consistency
        const uint8_t sample1[] = {0xC0};
        const auto h1 = zigbee_aes_mmo_hash(sample1, sizeof(sample1));
        const std::array<uint8_t, 16> zero{};
        assert(h1 != zero);
        const uint8_t sample2[] = {0xC1};
        assert(zigbee_aes_mmo_hash(sample2, sizeof(sample2)) != h1);

        const uint8_t tag0 = 0x00;
        const auto kt = zigbee_hmac_mmo(kDefaultTrustCenterLinkKey, &tag0, 1);
        assert(kt != kDefaultTrustCenterLinkKey);
    }

    // 4. NWK encryption & decryption roundtrip (CCM* ENC-MIC32) + tampering rejection
    {
        const std::array<uint8_t, 16> nwk_key = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
        const uint64_t coord_ieee = 0x0000738800000008ULL;
        const std::vector<uint8_t> aps_plain = build_aps_data(1, 0x0006, 0x0104, 1, 0x2A, true, {0x01, 0x05, 0x01});

        auto nwk_pkt = build_nwk_frame(0, 0x1234, 0x0000, 0x11, aps_plain, true, nwk_key, 42, coord_ieee);
        NwkFrame parsed{};
        assert(parse_nwk_frame(nwk_pkt, nwk_key, 0, parsed));
        assert(parsed.security);
        assert(parsed.frame_counter == 42);
        assert(parsed.payload == aps_plain);

        // Tamper 1 bit in payload -> MIC check must reject!
        nwk_pkt[nwk_pkt.size() - 5] ^= 0x01;
        NwkFrame bad{};
        assert(!parse_nwk_frame(nwk_pkt, nwk_key, 0, bad));

        ApsFrame aps{};
        assert(parse_aps_frame(parsed.payload, kDefaultTrustCenterLinkKey, coord_ieee, aps));
        assert(aps.cluster_id == 0x0006);
        assert(aps.profile_id == 0x0104);
        assert(aps.src_ep == 1);
        assert(aps.dst_ep == 1);
        assert(aps.aps_counter == 0x2A);
        assert(aps.payload == (std::vector<uint8_t>{0x01, 0x05, 0x01}));
    }

    // 5. APS Transport Key encryption & decryption using Trust Center Link Key ("ZigBeeAlliance09")
    {
        const std::array<uint8_t, 16> nwk_key = {0xAA,0xBB,0xCC,0xDD,1,2,3,4,5,6,7,8,9,10,11,12};
        const uint64_t coord_ieee = 0x0000738800000008ULL;
        const uint64_t dev_ieee = 0x00158D0001234567ULL;
        const auto apdu = build_aps_transport_network_key(7, dev_ieee, coord_ieee, nwk_key, kDefaultTrustCenterLinkKey, 1, 0);
        ApsFrame aps{};
        assert(parse_aps_frame(apdu, kDefaultTrustCenterLinkKey, coord_ieee, aps));
        assert(aps.frame_type == 1); // Command
        assert(aps.payload.size() == 35);
        assert(aps.payload[0] == 0x05); // Transport Key
        assert(aps.payload[1] == 0x01); // Std Network Key
        assert(std::memcmp(aps.payload.data() + 2, nwk_key.data(), 16) == 0);
    }

    // 6. MAC Beacon, Assoc Response & Data parse
    {
        const auto beacon = build_mac_zigbee_beacon(3, 0x1A62, 0x1122334455667788ULL, true, 0);
        MacFrame mf{};
        assert(parse_mac_frame(beacon, mf));
        assert(mf.frame_type == 0);
        assert(mf.src_pan == 0x1A62);
        assert(mf.src_short == 0x0000);
        assert(mf.payload.size() == 19); // 4B MAC SF/GTS/Pend + 15B Zigbee Beacon payload
        assert((mf.payload[1] & 0x80) != 0); // AssocPermit set

        const auto assoc = build_mac_assoc_response(9, 0x1A62, 0x00158D0001234567ULL, 0x0000738800000008ULL, 0x4201, 0);
        assert(parse_mac_frame(assoc, mf));
        assert(mf.frame_type == 3);
        assert(mf.dst_ext == 0x00158D0001234567ULL);
        assert(mf.payload.size() == 4 && mf.payload[0] == 0x02 && read_le16(&mf.payload[1]) == 0x4201);
    }

    // 7. ZCL Attribute decoders (Temp, Humidity, OnOff, Battery, IAS Zone)
    {
        uint8_t cmd = 0, tsn = 0;
        bool cls = false;
        // Temp 23.45C (2345 = 0x0929, int16=0x29)
        const std::vector<uint8_t> temp_rep{0x18, 0x05, 0x0A, 0x00, 0x00, 0x29, 0x29, 0x09};
        auto u1 = decode_zcl_frame(0x0402, 1, temp_rep, cmd, tsn, cls);
        assert(!cls && u1.size() == 1 && u1[0].key == "temperature" && std::fabs(u1[0].num_val - 23.45) < 1e-6);

        // OnOff attribute ReadRsp (status=0, bool=1)
        const std::vector<uint8_t> on_rsp{0x18, 0x06, 0x01, 0x00, 0x00, 0x00, 0x10, 0x01};
        auto u2 = decode_zcl_frame(0x0006, 1, on_rsp, cmd, tsn, cls);
        assert(u2.size() == 1 && u2[0].key == "on" && u2[0].bool_val);

        // IAS Zone status change (alarm1 = bit0)
        const std::vector<uint8_t> ias_chg{0x19, 0x07, 0x00, 0x01, 0x00, 0x00};
        auto u3 = decode_zcl_frame(0x0500, 1, ias_chg, cmd, tsn, cls);
        assert(cls && u3.size() >= 2 && u3[0].key == "alarm" && u3[0].bool_val);
    }

    // 8. Spinel RAW TX + RX roundtrip
    {
        const std::vector<uint8_t> psdu{0x03, 0x08, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0x07};
        const auto tx = build_spinel_raw_tx(3, psdu, 15);
        assert(tx[0] == 0x83 && tx[1] == 0x03 && tx[2] == 0x71);
        assert(read_le16(tx.data() + 3) == psdu.size() + 2);

        std::vector<uint8_t> rx_sp{0x80, 0x06, 0x71};
        write_le16(rx_sp, static_cast<uint16_t>(psdu.size() + 2));
        rx_sp.insert(rx_sp.end(), psdu.begin(), psdu.end());
        rx_sp.push_back(0xAA);
        rx_sp.push_back(0xBB); // 2B FCS
        rx_sp.push_back(static_cast<uint8_t>(static_cast<int8_t>(-45))); // rssi
        rx_sp.push_back(0x9C); // noise
        rx_sp.push_back(0x00); // flags
        rx_sp.push_back(15);   // channel
        rx_sp.push_back(220);  // lqi
        std::vector<uint8_t> out_psdu;
        int8_t rssi = 0;
        uint8_t lqi = 0;
        assert(parse_spinel_raw_rx(rx_sp.data(), rx_sp.size(), out_psdu, rssi, lqi));
        assert(out_psdu == psdu);
        assert(rssi == -45);
        assert(lqi == 220);
    }

    // 7. Official Zigbee Annex B.6 AES-MMO & TransportKey key derivation vectors + Spinel Insert/Remove
    {
        const uint8_t m1 = 0xC0;
        const auto h1 = zigbee_aes_mmo_hash(&m1, 1);
        const std::array<uint8_t, 16> exp1{
            0xAE,0x3A,0x10,0x2A,0x28,0xD4,0x3E,0xE0,
            0xD4,0xA0,0x9E,0x22,0x78,0x8B,0x20,0x6C
        };
        assert(h1 == exp1);

        const uint8_t tag0 = 0x00;
        const auto kt = zigbee_hmac_mmo(kDefaultTrustCenterLinkKey, &tag0, 1);
        const std::array<uint8_t, 16> exp_kt{
            0x4B,0xAB,0x0F,0x17,0x3E,0x14,0x34,0xA2,
            0xD5,0x72,0xE1,0xC1,0xEF,0x47,0x87,0x82
        };
        assert(kt == exp_kt);

        // Confirm-Key is unencrypted at APS layer (FCF=0x01) under NWK security
        const uint64_t dev_ieee = 0xA4C1381122D4DD2EULL;
        const auto confirm = build_aps_verify_key_confirm(7, dev_ieee, kDefaultTrustCenterLinkKey, kDefaultTrustCenterLinkKey, 1);
        assert(confirm.size() == 13);
        assert(confirm[0] == 0x01 && confirm[1] == 7 && confirm[2] == 0x10 && confirm[3] == 0x00 && confirm[4] == 0x04);
        assert(read_le64(confirm.data() + 5) == dev_ieee);

        const uint8_t tag3 = 0x03;
        const auto hash3 = zigbee_hmac_mmo(kDefaultTrustCenterLinkKey, &tag3, 1);
        assert(verify_aps_key_hash(kDefaultTrustCenterLinkKey, hash3.data()));

        std::vector<uint8_t> be8;
        write_be64(be8, dev_ieee);
        assert(be8[0] == 0xA4 && be8[7] == 0x2E);
        assert(read_be64(be8.data()) == dev_ieee);
        const auto ins = build_spinel_prop_insert(5, 0x1305, be8);
        assert(ins[0] == 0x85 && ins[1] == 0x04 && ins[2] == 0x85 && ins[3] == 0x26);
        const auto rem = build_spinel_prop_remove(6, 0x1304, {0xC6, 0x53});
        assert(rem[0] == 0x86 && rem[1] == 0x05 && rem[2] == 0x84 && rem[3] == 0x26);
    }

    // 8. Zigbee Thermostat (0x0201) & Tuya MCU (0xEF00) ZCL decoding
    {
        // ZCL ReportAttributes on 0x0201: LocalTemp=23.50C (2350=0x092E), HeatingSetpoint=25.00C (2500=0x09C4), SystemMode=4(heat)
        const std::vector<uint8_t> th_zcl{
            0x18, 0x01, 0x0A,
            0x00, 0x00, 0x29, 0x2E, 0x09,
            0x12, 0x00, 0x29, 0xC4, 0x09,
            0x1C, 0x00, 0x30, 0x04
        };
        uint8_t cmd = 0, tsn = 0;
        bool cspec = false;
        const auto u1 = decode_zcl_frame(0x0201, 1, th_zcl, cmd, tsn, cspec);
        assert(!cspec && u1.size() == 3);
        assert(u1[0].key == "temperature" && std::abs(u1[0].num_val - 23.5) < 0.01);
        assert(u1[1].key == "target_temp" && std::abs(u1[1].num_val - 25.0) < 0.01);
        assert(u1[2].key == "hvac_mode" && u1[2].str_val == "heat");

        // Tuya EF00 cmd=0x02 Report DP24=241 (24.1C), DP16=260 (26.0C)
        const std::vector<uint8_t> tuya_zcl{
            0x19, 0x05, 0x02,
            0x00, 0x01,
            24, 0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 241,
            16, 0x02, 0x00, 0x04, 0x00, 0x00, 0x01, 0x04
        };
        const auto u2 = decode_zcl_frame(0xEF00, 1, tuya_zcl, cmd, tsn, cspec);
        assert(cspec && u2.size() == 2);
        assert(u2[0].key == "temperature" && std::abs(u2[0].num_val - 24.1) < 0.01);
        assert(u2[1].key == "target_temp" && std::abs(u2[1].num_val - 26.0) < 0.01);
    }

    // 9. YNDX-00518 Thermostat Helpers, TCLK TransportKey & Short-Addr Validation
    {
        assert(!is_valid_device_short_addr(0x0000));
        assert(is_valid_device_short_addr(0x0001));
        assert(is_valid_device_short_addr(0xFFF7));
        assert(!is_valid_device_short_addr(0xFFF8));
        assert(!is_valid_device_short_addr(0xFFFC));
        assert(!is_valid_device_short_addr(0xFFFF));

        assert(is_yndx_00518_device("YNDX-00518", "Yandex", ""));
        assert(is_yndx_00518_device("yndx-00518", "", ""));
        assert(is_yndx_00518_device("", "", "Термостат YNDX-00518"));
        assert(!is_yndx_00518_device("TS0601", "_TZE200", "Thermostat"));

        assert(std::abs(normalize_thermostat_target_temp(25, true) - 25.0) < 1e-6);
        assert(std::abs(normalize_thermostat_target_temp(255, true) - 25.5) < 1e-6);
        assert(std::abs(normalize_thermostat_target_temp(35, true) - 30.0) < 1e-6);
        assert(std::abs(normalize_thermostat_target_temp(350, true) - 30.0) < 1e-6);
        assert(std::abs(normalize_thermostat_target_temp(2, true) - 5.0) < 1e-6);
        assert(std::abs(normalize_thermostat_target_temp(35, false) - 35.0) < 1e-6);

        const auto limits = build_zcl_write_thermostat_limits_payload(500, 3000);
        assert(limits.size() == 10);
        assert(read_le16(limits.data()) == 0x0015 && limits[2] == 0x29 && read_le16(limits.data() + 3) == 500);
        assert(read_le16(limits.data() + 5) == 0x0016 && limits[7] == 0x29 && read_le16(limits.data() + 8) == 3000);

        const auto sp = build_zcl_write_thermostat_setpoint_payload(23.5);
        assert(sp.size() == 5);
        assert(read_le16(sp.data()) == 0x0012 && sp[2] == 0x29 && read_le16(sp.data() + 3) == 2350);

        const auto cr = build_zcl_configure_reporting_thermostat_payload();
        assert(cr.size() == 10 + 10 + 8);
        assert(cr[0] == 0x00 && read_le16(cr.data() + 1) == 0x0000 && cr[3] == 0x29);
        assert(cr[10] == 0x00 && read_le16(cr.data() + 11) == 0x0012 && cr[13] == 0x29);
        assert(cr[20] == 0x00 && read_le16(cr.data() + 21) == 0x001C && cr[23] == 0x30);

        const uint64_t coord = 0x08000000D8730000ULL;
        const uint64_t dev = 0xA4C1381122D4DD2EULL;
        const std::array<uint8_t, 16> new_tclk{
            0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,
            0x18,0x19,0x1A,0x1B,0x1C,0x1D,0x1E,0x1F
        };
        const auto tlk = build_aps_transport_link_key(9, dev, coord, new_tclk, kDefaultTrustCenterLinkKey, 42);
        ApsFrame aps_out;
        assert(parse_aps_frame(tlk, kDefaultTrustCenterLinkKey, coord, aps_out));
        assert(aps_out.frame_type == 1 && aps_out.security);
        assert(aps_out.payload.size() == 34);
        assert(aps_out.payload[0] == 0x05 && aps_out.payload[1] == 0x04);
        assert(std::memcmp(aps_out.payload.data() + 2, new_tclk.data(), 16) == 0);
        assert(read_le64(aps_out.payload.data() + 18) == dev);
        assert(read_le64(aps_out.payload.data() + 26) == coord);
    }

    std::printf("ZIGBEE_PROTOCOL_TEST_OK\n");
    return 0;
}
