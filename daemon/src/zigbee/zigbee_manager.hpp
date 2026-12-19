#pragma once

#include "config.hpp"
#include "utils/json_min.hpp"
#include "zigbee/zigbee_protocol.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace openstation {

struct ZigbeeDevice {
    uint64_t ieee = 0;
    uint16_t short_addr = 0;
    std::string name;
    std::string manufacturer;
    std::string model;
    std::string category = "unknown"; // light, switch, plug, thermostat, sensor, contact, motion, button, unknown
    bool rx_on_when_idle = false;
    bool is_ffd = false;
    bool interviewed = false;
    bool online = false;
    uint8_t lqi = 0;
    int8_t rssi = -100;
    int64_t last_seen_epoch = 0;
    std::vector<uint8_t> endpoints;
    std::vector<uint16_t> in_clusters;
    std::vector<uint16_t> out_clusters;
    std::array<uint8_t, 16> link_key = zigbee::kDefaultTrustCenterLinkKey;
    uint8_t nwk_seq = 1;
    uint32_t last_nwk_fc = 0;

    // Live attribute state map (persisted as JSON scalars)
    bool has_on = false;
    bool on_state = false;
    bool has_brightness = false;
    int brightness_pct = 100;
    bool has_color_temp = false;
    int color_temp_mireds = 370;
    bool has_temp = false;
    double temperature_c = 0.0;
    bool has_target_temp = false;
    double target_temp_c = 22.0;
    bool received_setpoint = false;
    bool ignore_trv_auto = false;
    bool has_hvac_mode = false;
    std::string hvac_mode = "heat";
    bool has_humidity = false;
    double humidity_pct = 0.0;
    bool has_pressure = false;
    double pressure_hpa = 0.0;
    bool has_illuminance = false;
    double illuminance_lux = 0.0;
    bool has_occupancy = false;
    bool occupancy = false;
    bool has_alarm = false;
    bool alarm = false;
    bool has_contact = false;
    bool contact = true;
    bool has_battery = false;
    int battery_pct = 100;
    bool has_power = false;
    double power_w = 0.0;
    bool has_voltage = false;
    double voltage_v = 0.0;
    // Keys reported by this inbound frame only, never optimistic control state.
    std::vector<std::string> reported;
    std::string last_action;
    int64_t last_action_epoch = 0;
    // Runtime only. A sleepy switch can retransmit a report until it gets an ACK.
    uint8_t last_action_tsn = 0;
    int64_t last_action_ms = -1;
    int64_t button_setup_ms = -1;
    bool button_event_mode = false;

    void set_target(double temp, bool report) {
        has_target_temp = true;
        target_temp_c = temp;
        if (report) received_setpoint = true;
    }

    void update_hvac(const std::string& mode, bool commanded) {
        // YNDX-00518 echoes Auto after a manual heat/off command. Its first
        // report is not a command, and other thermostats can really change mode.
        if (commanded) {
            ignore_trv_auto = (mode == "heat" || mode == "off") &&
                zigbee::is_yndx_00518_device(model, manufacturer, name);
        } else if (ignore_trv_auto && mode == "auto") {
            return;
        }
        has_hvac_mode = has_on = true;
        hvac_mode = mode;
        on_state = mode != "off";
    }

    bool has_cluster(uint16_t c) const;
};

struct ZigbeeCallbacks {
    std::function<void(const json::Value& evt)> broadcast_event;
    std::function<void(const std::string& ieee_hex, const ZigbeeDevice& dev)> on_device_updated;
};

class ZigbeeManager {
public:
    ZigbeeManager() = default;
    ~ZigbeeManager();

    ZigbeeManager(const ZigbeeManager&) = delete;
    ZigbeeManager& operator=(const ZigbeeManager&) = delete;

    void start(const ZigbeeConfig& cfg, ZigbeeCallbacks cb);
    void stop();
    void update_config(const ZigbeeConfig& cfg);

    bool is_hardware_present() const { return hw_present_.load(); }
    bool is_expected_by_hardware() const { return expected_by_hw_.load(); }
    bool is_ready() const { return ready_.load(); }
    bool is_permit_join_active() const;
    int permit_join_remaining_sec() const;

    bool set_permit_join(int seconds);
    bool set_channel(int channel);
    bool control_device(const std::string& id_or_name,
                        const std::string& command,
                        int value = -1,
                        std::string* error_out = nullptr);
    bool rename_device(const std::string& ieee_hex, const std::string& new_name);
    bool remove_device(const std::string& ieee_hex, bool send_leave = true);
    bool interview_device(const std::string& ieee_hex);
    bool reset_network();

    json::Value get_status_json() const;
    std::string get_assistant_summary() const;
    std::vector<ZigbeeDevice> list_devices() const;

private:
    struct PendingSpinel {
        uint8_t tid = 0;
        bool done = false;
        std::vector<uint8_t> resp;
    };

    struct IndirectTxEntry {
        uint64_t dst_ieee = 0;
        uint16_t dst_short = 0xFFFF;
        std::vector<uint8_t> mac_psdu;
        bool csma_enabled = false;
        int64_t expires_steady_ms = 0;
        bool is_assoc_rsp = false;
        int64_t queued_steady_ms = 0;
        zigbee::PendingWrite kind = zigbee::PendingWrite::Other;
    };

    struct QueuedTx {
        std::vector<uint8_t> psdu;
        bool csma_enabled = true;
        uint8_t retries = 2;
        uint8_t max_csma_backoffs = 4;
        int delay_before_ms = 0;
        bool urgent = false;
        std::vector<uint8_t> raw_spinel; // if non-empty, sends arbitrary Spinel cmd instead of STREAM_RAW
    };

    void worker_loop();
    void sleep_interruptible_ms(int ms);
    void close_uart();
    static bool write_sysfs_gpio(const char* path, const char* val);

    bool send_mux_spinel_wait(const std::vector<uint8_t>& spinel,
                              std::vector<uint8_t>& reply_out,
                              int timeout_ms = 700);
    bool send_raw_mac_frame(const std::vector<uint8_t>& psdu,
                            bool csma = true,
                            uint8_t retries = 2,
                            int delay_before_ms = 0,
                            bool urgent = false,
                            uint8_t max_csma_backoffs = 4);
    uint8_t alloc_tid();

    void handle_uart_bytes(const uint8_t* data, size_t len);
    void handle_spinel_frame(const std::vector<uint8_t>& sp);
    void handle_mac_frame(const zigbee::MacFrame& mac, int8_t rssi, uint8_t lqi);
    void handle_nwk_frame(const zigbee::MacFrame& mac, uint8_t rssi_lqi, int8_t rssi);
    void handle_aps_frame(ZigbeeDevice& dev, const zigbee::NwkFrame& nwk, const zigbee::ApsFrame& aps);
    void handle_aps_command(ZigbeeDevice& dev, const zigbee::ApsFrame& aps);
    void handle_zdo_message(ZigbeeDevice& dev, uint16_t cluster_id, const std::vector<uint8_t>& zdo_pay);
    void handle_zcl_message(ZigbeeDevice& dev, uint16_t cluster_id, uint8_t src_ep, const std::vector<uint8_t>& zcl_pay);
    void configure_button_locked(ZigbeeDevice& dev, bool force = false);
    friend struct ZigbeeButtonTest;

    void send_nwk_aps_to_device(uint64_t ieee,
                                const std::vector<uint8_t>& aps_payload,
                                bool nwk_secure = true,
                                bool force_indirect = false,
                                bool include_dst_ext = false,
                                int delay_before_ms = 0,
                                bool include_src_ext = false,
                                bool force_direct = false,
                                bool prioritize = false,
                                zigbee::PendingWrite kind = zigbee::PendingWrite::Other);
    void send_zdo_request(uint64_t ieee, uint16_t cluster_id, const std::vector<uint8_t>& zdo_body);
    void send_zdo_response(uint64_t ieee, uint16_t rsp_cluster_id, uint8_t tsn, const std::vector<uint8_t>& zdo_body);
    void send_zcl_frame(ZigbeeDevice& dev,
                        uint8_t dst_ep,
                        uint16_t cluster_id,
                        uint8_t fc,
                        uint8_t cmd_id,
                        const std::vector<uint8_t>& cmd_payload,
                        zigbee::PendingWrite kind = zigbee::PendingWrite::Other);
    void queue_interview_steps(uint64_t ieee);
    void queue_rejoin_response(uint64_t ieee, uint16_t destination,
                               std::vector<uint8_t> psdu, bool secured_button);
    void purge_indirect_for_locked(uint64_t ieee, bool keep_assoc_rsp, int64_t min_age_ms = 0);
    void flush_indirect_for(uint64_t src_ext, uint16_t src_short);
    void sync_src_match_locked(uint64_t ieee, uint16_t short_addr, bool urgent_spinel = false);
    bool has_pending_indirect_ext_locked(uint64_t ieee) const;
    bool has_pending_indirect_short_locked(uint16_t short_addr) const;

    uint16_t allocate_short_addr_locked();
    ZigbeeDevice* find_device_by_short_locked(uint16_t short_addr);
    ZigbeeDevice* find_device_by_query_locked(const std::string& q);
    static void update_device_category_locked(ZigbeeDevice& d);
    static std::string normalize_ascii_lower(const std::string& s);

    bool load_network_db();
    bool save_network_db(bool force = false);
    void mark_db_dirty();
    void emit_zigbee_event(const char* kind, const ZigbeeDevice* dev = nullptr);

    static int64_t steady_ms_now();
    static int64_t epoch_sec_now();

    ZigbeeConfig cfg_;
    mutable std::mutex cfg_mu_;
    std::atomic<bool> cfg_dirty_{false};
    ZigbeeCallbacks cb_;

    std::atomic<bool> running_{false};
    std::atomic<bool> hw_present_{false};
    std::atomic<bool> expected_by_hw_{false};
    std::atomic<bool> ready_{false};
    std::thread worker_;
    bool db_loaded_ = false;
    bool insmod_tried_ = false;

    int uart_fd_ = -1;
    std::mutex uart_write_mu_;
    std::mutex spinel_tx_mu_;
    std::mutex db_save_mu_;
    zigbee::MuxParser mux_parser_;
    zigbee::HdlcParser hdlc_parser_;
    std::atomic<uint8_t> next_tid_{1};

    std::mutex pending_mu_;
    std::condition_variable pending_cv_;
    PendingSpinel pending_;

    mutable std::mutex state_mu_;
    std::string db_path_ = "/data/local/openstation/zigbee_network.json";
    std::string uart_path_ = "/dev/zigbee_uart";
    std::string diag_error_;
    bool dt_present_ = false;
    bool pcba_has_zigbee_ = false;
    std::string ncp_version_;
    uint64_t coord_ieee_ = 0;
    uint16_t pan_id_ = 0x1A62;
    uint64_t ext_pan_id_ = 0;
    int channel_ = 15;
    std::array<uint8_t, 16> nwk_key_{};
    uint32_t nwk_frame_counter_ = 2000;
    uint32_t aps_frame_counter_ = 100;
    uint8_t mac_seq_ = 1;
    uint8_t nwk_seq_ = 1;
    uint8_t aps_seq_ = 1;
    uint8_t zdo_tsn_ = 1;
    uint8_t zcl_tsn_ = 1;

    int64_t permit_join_until_ms_ = 0;
    bool db_dirty_ = false;
    int64_t last_db_save_ms_ = 0;
    uint32_t tx_since_save_ = 0;

    std::unordered_map<uint64_t, ZigbeeDevice> devices_;
    std::unordered_map<uint64_t, bool> pending_transport_key_;
    std::unordered_map<uint64_t, bool> tclk_pending_;
    std::unordered_map<uint64_t, bool> src_matched_exts_;
    std::unordered_map<uint16_t, bool> src_matched_shorts_;
    std::unordered_map<uint64_t, int64_t> last_interview_ms_;
    int64_t last_beacon_log_ms_ = 0;
    int64_t last_decrypt_err_log_ms_ = 0;
    std::deque<IndirectTxEntry> indirect_queue_;
    std::deque<QueuedTx> tx_queue_;
    std::mutex tx_mu_;
    std::condition_variable tx_cv_;
};

} // namespace openstation
