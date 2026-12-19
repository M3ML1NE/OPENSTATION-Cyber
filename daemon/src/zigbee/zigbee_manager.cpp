#include "zigbee/zigbee_manager.hpp"
#include "zigbee/zigbee_probe_policy.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

namespace openstation {

namespace {

constexpr const char* kZigbeeUartPath = "/dev/zigbee_uart";
constexpr const char* kZigbeePowerGpio = "/sys/devices/platform/zigbee/zb-power/value";
constexpr const char* kZigbeeBootGpio = "/sys/devices/platform/zigbee/zb-boot/value";
constexpr const char* kZigbeeResetGpio = "/sys/devices/platform/zigbee/zb-reset/value";

constexpr uint32_t kPropNcpVersion = 0x0002;
constexpr uint32_t kPropHwAddr = 0x0008;
constexpr uint32_t kPropPhyEnabled = 0x0020;
constexpr uint32_t kPropPhyChan = 0x0021;
constexpr uint32_t kPropPhyTxPower = 0x0025;
constexpr uint32_t kPropMacLaddr = 0x0034;
constexpr uint32_t kPropMacSaddr = 0x0035;
constexpr uint32_t kPropMacPanId = 0x0036;
constexpr uint32_t kPropMacRawEn = 0x0037;
constexpr uint32_t kPropStreamRaw = 0x0071;
constexpr uint32_t kPropSrcMatchEn = 0x1303;
constexpr uint32_t kPropSrcMatchShort = 0x1304;
constexpr uint32_t kPropSrcMatchExt = 0x1305;

constexpr int64_t kZigbeeEpochOffsetSec = 946684800LL; // 2000-01-01T00:00:00Z - 1970-01-01T00:00:00Z

bool read_urandom(uint8_t* out, size_t n) {
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return false;
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, out + got, n - got);
        if (r <= 0) break;
        got += static_cast<size_t>(r);
    }
    close(fd);
    return got == n;
}

std::string bytes_to_hex(const uint8_t* data, size_t len) {
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[data[i] >> 4]);
        out.push_back(kHex[data[i] & 0x0F]);
    }
    return out;
}

bool hex_to_bytes(const std::string& hex, uint8_t* out, size_t expected_len) {
    if (hex.size() != expected_len * 2) return false;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    for (size_t i = 0; i < expected_len; ++i) {
        int hi = nib(hex[i * 2]);
        int lo = nib(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string sanitize_ascii_str(const std::string& raw, size_t max_len = 64) {
    std::string out;
    out.reserve(std::min(raw.size(), max_len));
    for (unsigned char c : raw) {
        if (c >= 0x20 && c < 0x7F) out.push_back(static_cast<char>(c));
        else if ((c & 0x80) != 0) out.push_back(static_cast<char>(c));
        if (out.size() >= max_len) break;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    return out;
}

} // namespace

bool ZigbeeDevice::has_cluster(uint16_t c) const {
    for (uint16_t v : in_clusters) {
        if (v == c) return true;
    }
    return false;
}

ZigbeeManager::~ZigbeeManager() {
    stop();
}

int64_t ZigbeeManager::steady_ms_now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

int64_t ZigbeeManager::epoch_sec_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string ZigbeeManager::normalize_ascii_lower(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool ZigbeeManager::write_sysfs_gpio(const char* path, const char* val) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return false;
    ssize_t w = write(fd, val, strlen(val));
    close(fd);
    return w > 0;
}

void ZigbeeManager::start(const ZigbeeConfig& cfg, ZigbeeCallbacks cb) {
    if (running_.load()) return;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cfg_ = cfg;
    }
    cb_ = std::move(cb);

    const auto probe = zigbee::probe_zigbee_hardware(zigbee::ZigbeeProbePaths{}, &insmod_tried_);
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        dt_present_ = probe.dt_present;
        pcba_has_zigbee_ = probe.pcba_has_zigbee;
        diag_error_ = probe.diagnostic_error;
        if (!probe.uart_path.empty()) uart_path_ = probe.uart_path;
    }
    expected_by_hw_.store(probe.expected_by_hw);
    if (probe.hardware_present) {
        hw_present_.store(true);
        db_loaded_ = load_network_db();
        LOGI("Zigbee", "Hardware detected at %s (dt=%d, pcba53=%d)",
             probe.uart_path.c_str(), probe.dt_present ? 1 : 0, probe.pcba_has_zigbee ? 1 : 0);
    } else {
        hw_present_.store(false);
        ready_.store(false);
        LOGI("Zigbee", "Zigbee UART not ready yet at startup (expected=%d, dt=%d, pcba53=%d)%s%s",
             probe.expected_by_hw ? 1 : 0, probe.dt_present ? 1 : 0, probe.pcba_has_zigbee ? 1 : 0,
             probe.diagnostic_error.empty() ? "" : ": ", probe.diagnostic_error.c_str());
    }

    // Always run the background worker so late init/hotplug, zb-power sequencing, and diagnostics work.
    running_.store(true);
    worker_ = std::thread(&ZigbeeManager::worker_loop, this);
}

void ZigbeeManager::stop() {
    if (!running_.exchange(false)) {
        close_uart();
        return;
    }
    {
        std::lock_guard<std::mutex> lk(pending_mu_);
        pending_cv_.notify_all();
    }
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        tx_cv_.notify_all();
    }
    if (worker_.joinable()) worker_.join();
    save_network_db(true);
    close_uart();
    ready_.store(false);
}

void ZigbeeManager::update_config(const ZigbeeConfig& cfg) {
    bool ch_changed = false;
    bool en_changed = false;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        ch_changed = (cfg_.channel != cfg.channel);
        en_changed = (cfg_.enabled != cfg.enabled);
        cfg_ = cfg;
    }
    if (!hw_present_.load()) return;
    if (ch_changed && ready_.load() && !en_changed) {
        set_channel(cfg.channel);
    }
    if (en_changed) {
        cfg_dirty_.store(true);
    }
}

void ZigbeeManager::close_uart() {
    std::lock_guard<std::mutex> lk(uart_write_mu_);
    if (uart_fd_ >= 0) {
        close(uart_fd_);
        uart_fd_ = -1;
    }
}

uint8_t ZigbeeManager::alloc_tid() {
    uint8_t t = static_cast<uint8_t>((next_tid_.fetch_add(1) % 15u) + 1u);
    return t;
}

bool ZigbeeManager::send_mux_spinel_wait(const std::vector<uint8_t>& spinel,
                                         std::vector<uint8_t>& reply_out,
                                         int timeout_ms) {
    if (spinel.empty()) return false;
    // Serialize request+response waiters across threads since pending_ is single-slot.
    std::lock_guard<std::mutex> tx_lk(spinel_tx_mu_);
    const uint8_t tid = static_cast<uint8_t>(spinel[0] & 0x0F);

    {
        std::lock_guard<std::mutex> wlk(uart_write_mu_);
        if (uart_fd_ < 0) return false;
    }

    {
        std::lock_guard<std::mutex> plk(pending_mu_);
        pending_.tid = tid;
        pending_.done = false;
        pending_.resp.clear();
    }

    const auto mux = zigbee::encode_mux_spinel(zigbee::hdlc_encode(spinel));
    {
        std::lock_guard<std::mutex> wlk(uart_write_mu_);
        if (uart_fd_ < 0) {
            std::lock_guard<std::mutex> plk(pending_mu_);
            pending_.tid = 0;
            return false;
        }
        size_t off = 0;
        const auto tx_deadline = std::chrono::steady_clock::now() +
                                 std::chrono::milliseconds(std::max(timeout_ms, 500));
        while (off < mux.size()) {
            if (!running_.load() || std::chrono::steady_clock::now() >= tx_deadline) {
                std::lock_guard<std::mutex> plk(pending_mu_);
                pending_.tid = 0;
                return false;
            }
            ssize_t w = write(uart_fd_, mux.data() + off, mux.size() - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    usleep(1000);
                    continue;
                }
                std::lock_guard<std::mutex> plk(pending_mu_);
                pending_.tid = 0;
                return false;
            }
            if (w == 0) {
                usleep(1000);
                continue;
            }
            off += static_cast<size_t>(w);
        }
    }

    std::unique_lock<std::mutex> plk(pending_mu_);
    pending_cv_.wait_for(plk, std::chrono::milliseconds(timeout_ms), [&]() {
        return pending_.done || !running_.load();
    });
    if (!pending_.done) {
        pending_.tid = 0;
        return false;
    }
    reply_out = std::move(pending_.resp);
    pending_.tid = 0;
    return true;
}

bool ZigbeeManager::send_raw_mac_frame(const std::vector<uint8_t>& psdu,
                                         bool csma,
                                         uint8_t retries,
                                         int delay_before_ms,
                                         bool urgent,
                                         uint8_t max_csma_backoffs) {
    if (!ready_.load() || psdu.empty()) return false;
    {
        std::lock_guard<std::mutex> wlk(uart_write_mu_);
        if (uart_fd_ < 0) return false;
    }
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        if (tx_queue_.size() > 64) tx_queue_.pop_front();
        QueuedTx item;
        item.psdu = psdu;
        item.csma_enabled = csma;
        item.retries = retries;
        item.max_csma_backoffs = max_csma_backoffs;
        item.delay_before_ms = delay_before_ms;
        item.urgent = urgent;
        if (urgent) tx_queue_.push_front(std::move(item));
        else tx_queue_.push_back(std::move(item));
    }
    tx_cv_.notify_one();
    return true;
}

void ZigbeeManager::sleep_interruptible_ms(int ms) {
    const int steps = std::max(1, ms / 50);
    for (int i = 0; i < steps && running_.load() && !cfg_dirty_.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

void ZigbeeManager::worker_loop() {
    LOGI("Zigbee", "Starting Zigbee coordinator worker");

    std::thread tx_thread;
    auto start_tx_thread = [&]() {
        if (tx_thread.joinable()) return;
        tx_thread = std::thread([&]() {
            while (running_.load()) {
                QueuedTx item;
                {
                    std::unique_lock<std::mutex> lk(tx_mu_);
                    tx_cv_.wait_for(lk, std::chrono::milliseconds(100), [&]() {
                        return !tx_queue_.empty() || !running_.load();
                    });
                    if (!running_.load()) break;
                    if (tx_queue_.empty()) continue;
                    item = std::move(tx_queue_.front());
                    tx_queue_.pop_front();
                }
                if (item.delay_before_ms > 0) {
                    usleep(static_cast<useconds_t>(item.delay_before_ms) * 1000);
                    if (!running_.load()) break;
                }
                std::vector<uint8_t> reply;
                if (!item.raw_spinel.empty()) {
                    send_mux_spinel_wait(item.raw_spinel, reply, 250);
                    continue;
                }
                int ch = 15;
                {
                    std::lock_guard<std::mutex> slk(state_mu_);
                    ch = channel_;
                }
                auto sp = zigbee::build_spinel_raw_tx(
                    alloc_tid(), item.psdu, static_cast<uint8_t>(ch),
                    item.max_csma_backoffs, item.retries, item.csma_enabled);
                send_mux_spinel_wait(sp, reply, 350);
            }
        });
    };

    start_tx_thread();

    int probe_attempts = 0;
    int spinel_timeouts = 0;
    int reset_attempt = 0;

    while (running_.load()) {
        if (!hw_present_.load()) {
            const auto probe = zigbee::probe_zigbee_hardware(zigbee::ZigbeeProbePaths{}, &insmod_tried_);
            bool should_emit = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                dt_present_ = probe.dt_present;
                pcba_has_zigbee_ = probe.pcba_has_zigbee;
                if (probe.diagnostic_error != diag_error_) {
                    diag_error_ = probe.diagnostic_error;
                    should_emit = true;
                }
                if (!probe.uart_path.empty()) uart_path_ = probe.uart_path;
            }
            expected_by_hw_.store(probe.expected_by_hw);
            if (probe.hardware_present) {
                if (!db_loaded_) db_loaded_ = load_network_db();
                hw_present_.store(true);
                LOGI("Zigbee", "Hotplug detected Zigbee UART at %s", probe.uart_path.c_str());
                emit_zigbee_event("hardware_detected");
            } else {
                ready_.store(false);
                if (should_emit) emit_zigbee_event("status_changed");
                // Fast scan during the first ~90s of boot so late init scripts are caught immediately,
                // then calm background polling.
                ++probe_attempts;
                const int wait_ms = (probe_attempts <= 36) ? 2500 : (probe.expected_by_hw ? 12000 : 30000);
                sleep_interruptible_ms(wait_ms);
                continue;
            }
        }

        ZigbeeConfig cfg_snap;
        {
            std::lock_guard<std::mutex> lk(cfg_mu_);
            cfg_snap = cfg_;
        }
        cfg_dirty_.store(false);

        if (!cfg_snap.enabled) {
            ready_.store(false);
            close_uart();
            sleep_interruptible_ms(500);
            continue;
        }

        // Open UART cleanly and sequence EFR32 power + reset GPIOs
        close_uart();
        mux_parser_.reset();
        hdlc_parser_.reset();

        std::string active_uart;
        bool known_hw = false;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            active_uart = uart_path_.empty() ? std::string(kZigbeeUartPath) : uart_path_;
            known_hw = dt_present_ || pcba_has_zigbee_;
        }

        int fd = open(active_uart.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
        if (fd < 0) {
            const int err_no = errno;
            LOGW("Zigbee", "open %s failed: %s; re-probing in 2.5s", active_uart.c_str(), strerror(err_no));
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                diag_error_ = std::string("Ошибка открытия ") + active_uart + ": " + strerror(err_no);
            }
            if (err_no == ENOENT || err_no == ENODEV) {
                hw_present_.store(false);
            }
            sleep_interruptible_ms(2500);
            continue;
        }
        struct ZigbeeBaudCandidate {
            speed_t speed;
            int rate;
        };
        static constexpr ZigbeeBaudCandidate kZigbeeBauds[] = {
            {B115200, 115200},
            {B460800, 460800},
            {B230400, 230400},
            {B57600, 57600},
        };
        // Try both reset polarities at 115200 first (attempts 0..1), then cycle bauds cleanly.
        const size_t baud_idx = (reset_attempt < 2)
            ? 0
            : (static_cast<size_t>((reset_attempt - 2) / 2) % 4);
        const int reset_mode = reset_attempt % 3;
        const auto& active_baud = kZigbeeBauds[baud_idx];

        struct termios tio{};
        if (tcgetattr(fd, &tio) == 0) {
            cfmakeraw(&tio);
            cfsetispeed(&tio, active_baud.speed);
            cfsetospeed(&tio, active_baud.speed);
            tio.c_cflag |= (CLOCAL | CREAD);
            tio.c_cflag &= ~CRTSCTS;
            tcsetattr(fd, TCSANOW, &tio);
        }
        {
            std::lock_guard<std::mutex> wlk(uart_write_mu_);
            uart_fd_ = fd;
        }

        // Ensure radio power rail is enabled (some revisions gate VCC behind zb-power).
        write_sysfs_gpio(kZigbeePowerGpio, "1\n");
        write_sysfs_gpio(kZigbeeBootGpio, "0\n");
        usleep(45000);
        if (reset_mode == 0) {
            // Active-high reset pulse -> release at 0
            write_sysfs_gpio(kZigbeeResetGpio, "1\n");
            usleep(60000);
            write_sysfs_gpio(kZigbeeResetGpio, "0\n");
        } else if (reset_mode == 1) {
            // Active-low reset pulse -> release at 1 (do NOT leave held at 0!)
            write_sysfs_gpio(kZigbeeResetGpio, "0\n");
            usleep(60000);
            write_sysfs_gpio(kZigbeeResetGpio, "1\n");
        } else {
            // Soft/idle-high without toggling polarity first
            write_sysfs_gpio(kZigbeeResetGpio, "1\n");
        }
        tcflush(fd, TCIOFLUSH);

        // Spawn reader loop locally in this function? Wait: send_mux_spinel_wait needs reader running!
        // Launch temporary reader or read directly via a dedicated rx thread so init commands use send_mux_spinel_wait cleanly!
        std::atomic<bool> session_alive{true};
        std::thread rx_thread([&]() {
            struct pollfd pfd{fd, POLLIN, 0};
            uint8_t buf[1024];
            while (running_.load() && session_alive.load()) {
                int pr = poll(&pfd, 1, 50);
                if (pr > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
                    LOGW("Zigbee", "UART poll error/hangup (revents=0x%x)", pfd.revents);
                    session_alive.store(false);
                    break;
                }
                if (pr > 0 && (pfd.revents & POLLIN)) {
                    ssize_t n = read(fd, buf, sizeof(buf));
                    if (n > 0) {
                        handle_uart_bytes(buf, static_cast<size_t>(n));
                    } else if (n == 0) {
                        LOGW("Zigbee", "UART EOF");
                        session_alive.store(false);
                        break;
                    } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                        LOGW("Zigbee", "UART read error: %s", strerror(errno));
                        session_alive.store(false);
                        break;
                    }
                } else if (pr < 0 && errno != EINTR) {
                    session_alive.store(false);
                    break;
                }
            }
        });

        usleep(350000); // Wait for boot Spinel frame

        bool init_ok = true;
        std::vector<uint8_t> reply;
        bool ncp_ok = send_mux_spinel_wait(zigbee::build_spinel_prop_get(alloc_tid(), kPropNcpVersion), reply, 800);
        if (!ncp_ok && session_alive.load()) {
            // Soft Spinel CMD_RESET (0x01) for adapters that ignored GPIO reset or were already running.
            send_mux_spinel_wait(std::vector<uint8_t>{0x80, 0x01}, reply, 350);
            usleep(180000);
            ncp_ok = send_mux_spinel_wait(zigbee::build_spinel_prop_get(alloc_tid(), kPropNcpVersion), reply, 900);
        }
        if (!ncp_ok) {
            ++spinel_timeouts;
            ++reset_attempt;
            LOGW("Zigbee", "Spinel NCP_VERSION query timed out on %s (baud=%d, reset_mode=%d, attempt=%d)",
                 active_uart.c_str(), active_baud.rate, reset_mode, spinel_timeouts);
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                diag_error_ = std::string("Нет ответа Spinel от ") + active_uart +
                              " (" + std::to_string(active_baud.rate) + " бод, попытка " +
                              std::to_string(spinel_timeouts) + ")";
            }
            if (!known_hw && active_uart == "/dev/ttyS4" && spinel_timeouts >= 6) {
                hw_present_.store(false);
            }
            init_ok = false;
        } else {
            spinel_timeouts = 0;
            LOGI("Zigbee", "Spinel NCP synced on %s (%d baud, reset_mode=%d)",
                 active_uart.c_str(), active_baud.rate, reset_mode);
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                diag_error_.clear();
            }
            if (reply.size() > 3 && reply[1] == 0x06 && reply[2] == 0x02) {
                std::string ver(reinterpret_cast<const char*>(reply.data() + 3), reply.size() - 3);
                while (!ver.empty() && ver.back() == '\0') ver.pop_back();
                std::lock_guard<std::mutex> lk(state_mu_);
                ncp_version_ = ver;
            }
            if (send_mux_spinel_wait(zigbee::build_spinel_prop_get(alloc_tid(), kPropHwAddr), reply, 600) &&
                reply.size() >= 11 && reply[1] == 0x06 && reply[2] == 0x08) {
                const uint64_t eui_be = zigbee::read_be64(reply.data() + 3);
                std::lock_guard<std::mutex> lk(state_mu_);
                coord_ieee_ = eui_be;
                if (ext_pan_id_ == 0 || (devices_.empty() && ext_pan_id_ == zigbee::byte_swap64(coord_ieee_))) {
                    ext_pan_id_ = coord_ieee_;
                }
                if (pan_id_ == 0 || pan_id_ == 0xFFFF ||
                    (devices_.empty() && pan_id_ == static_cast<uint16_t>(0x1000u | (zigbee::byte_swap64(coord_ieee_) & 0x6FFFu)))) {
                    pan_id_ = static_cast<uint16_t>(0x1000u | (coord_ieee_ & 0x6FFFu));
                }
            }
        }

        if (init_ok) {
            uint64_t cie = 0;
            uint16_t pid = 0x1A62;
            int ch = std::clamp(cfg_snap.channel, 11, 26);
            int pwr = std::clamp(cfg_snap.tx_power_dbm, -20, 20);
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                cie = coord_ieee_;
                pid = pan_id_;
                channel_ = ch;
                src_matched_exts_.clear();
                src_matched_shorts_.clear();
            }

            std::vector<uint8_t> laddr_bytes;
            zigbee::write_be64(laddr_bytes, cie);
            std::vector<uint8_t> saddr_bytes{0x00, 0x00};
            std::vector<uint8_t> pan_bytes;
            zigbee::write_le16(pan_bytes, pid);

            send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropPhyEnabled, {1}), reply, 400);
            send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropMacRawEn, {1}), reply, 400);
            send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropMacLaddr, laddr_bytes), reply, 400);
            send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropMacSaddr, saddr_bytes), reply, 400);
            send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropMacPanId, pan_bytes), reply, 400);
            send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropPhyTxPower,
                {static_cast<uint8_t>(static_cast<int8_t>(pwr))}), reply, 400);
            send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropPhyChan,
                {static_cast<uint8_t>(ch)}), reply, 400);
            send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropSrcMatchEn, {1}), reply, 400);
            send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropSrcMatchShort, {}), reply, 300);
            send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropSrcMatchExt, {}), reply, 300);

            ready_.store(true);
            save_network_db(true);
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                LOGI("Zigbee", "Coordinator ready: NCP='%s' IEEE=%s PAN=0x%04X Ch=%d Devices=%zu",
                     ncp_version_.c_str(), zigbee::ieee_to_hex(coord_ieee_).c_str(),
                     pan_id_, channel_, devices_.size());
            }
            emit_zigbee_event("ready");

            {
                std::lock_guard<std::mutex> lk(state_mu_);
                for (auto& kv : devices_) {
                    auto& dev = kv.second;
                    if (zigbee::is_aqara_t1_button(dev.model)) {
                        if (!dev.button_event_mode) configure_button_locked(dev, true);
                        continue;
                    }
                    if (!dev.has_cluster(0x0201)) continue;
                    const uint8_t ep = dev.endpoints.empty() ? 1 : dev.endpoints.front();
                    send_zcl_frame(dev, ep, 0x0201, 0x00, 0x00, {0x00, 0x00, 0x12, 0x00, 0x1C, 0x00});
                }
            }

            // Periodic maintenance loop (DB flush, permit join expiry, offline detection)
            while (running_.load() && session_alive.load() && !cfg_dirty_.load()) {
                usleep(500000);
                const int64_t now_ms = steady_ms_now();
                const int64_t now_ep = epoch_sec_now();
                bool need_save = false;
                bool pj_expired = false;
                {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    if (permit_join_until_ms_ > 0 && now_ms >= permit_join_until_ms_) {
                        permit_join_until_ms_ = 0;
                        pj_expired = true;
                    }
                    // Expire stale indirect frames anywhere in queue & clear hardware SrcMatch when empty
                    for (auto qit = indirect_queue_.begin(); qit != indirect_queue_.end();) {
                        if (qit->expires_steady_ms < now_ms) {
                            const uint64_t ex_ieee = qit->dst_ieee;
                            const uint16_t ex_short = qit->dst_short;
                            qit = indirect_queue_.erase(qit);
                            sync_src_match_locked(ex_ieee, ex_short);
                        } else {
                            ++qit;
                        }
                    }
                    for (auto& kv : devices_) {
                        const int64_t timeout_s = kv.second.rx_on_when_idle ? 900 : 14400;
                        if (kv.second.online && kv.second.last_seen_epoch > 0 &&
                            (now_ep - kv.second.last_seen_epoch) > timeout_s) {
                            kv.second.online = false;
                        }
                    }
                    if (db_dirty_ && (now_ms - last_db_save_ms_) > 15000) {
                        need_save = true;
                    }
                }
                if (pj_expired) emit_zigbee_event("permit_join_changed");
                if (need_save) save_network_db(false);
            }
        }

        ready_.store(false);
        session_alive.store(false);
        if (rx_thread.joinable()) rx_thread.join();
        close_uart();
        if (running_.load() && !cfg_dirty_.load()) {
            LOGW("Zigbee", "Restarting Zigbee radio link in 2s...");
            sleep_interruptible_ms(2000);
        }
    }

    if (tx_thread.joinable()) tx_thread.join();
}

void ZigbeeManager::handle_uart_bytes(const uint8_t* data, size_t len) {
    std::vector<zigbee::MuxFrame> mframes;
    mux_parser_.feed(data, len, mframes);
    for (const auto& mf : mframes) {
        if (mf.cmd != 0x90) continue;
        std::vector<std::vector<uint8_t>> spinels;
        hdlc_parser_.feed(mf.payload.data(), mf.payload.size(), spinels);
        for (const auto& sp : spinels) {
            handle_spinel_frame(sp);
        }
    }
}

void ZigbeeManager::handle_spinel_frame(const std::vector<uint8_t>& sp) {
    if (sp.size() < 3) return;
    const uint8_t tid = static_cast<uint8_t>(sp[0] & 0x0F);

    if (sp[1] == 0x06 && sp[2] == kPropStreamRaw) {
        std::vector<uint8_t> psdu;
        int8_t rssi = -60;
        uint8_t lqi = 128;
        if (zigbee::parse_spinel_raw_rx(sp.data(), sp.size(), psdu, rssi, lqi)) {
            zigbee::MacFrame mac;
            if (zigbee::parse_mac_frame(psdu, mac)) {
                handle_mac_frame(mac, rssi, lqi);
            }
        }
        return;
    }

    if (tid != 0) {
        std::lock_guard<std::mutex> lk(pending_mu_);
        if (pending_.tid == tid && !pending_.done) {
            pending_.resp = sp;
            pending_.done = true;
            pending_cv_.notify_all();
        }
    }
}

void ZigbeeManager::handle_mac_frame(const zigbee::MacFrame& mac, int8_t rssi, uint8_t lqi) {
    if (mac.frame_type == 3 && !mac.payload.empty()) { // MAC Command
        const uint8_t cmd_id = mac.payload[0];
        if (cmd_id == 0x07) { // Beacon Request
            uint16_t pid = 0x1A62;
            uint64_t epid = 0;
            uint8_t seq = 1;
            bool pj = false;
            bool log_beacon = false;
            const int64_t now_ms = steady_ms_now();
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                pid = pan_id_;
                epid = ext_pan_id_;
                seq = mac_seq_++;
                pj = (permit_join_until_ms_ > now_ms);
                if (pj && (now_ms - last_beacon_log_ms_) > 2500) {
                    last_beacon_log_ms_ = now_ms;
                    log_beacon = true;
                }
            }
            if (log_beacon) {
                LOGI("Zigbee", "BeaconReq rssi=%d -> sending Beacon PAN=0x%04X PJ=1", rssi, pid);
            }
            auto beacon = zigbee::build_mac_zigbee_beacon(seq, pid, epid, pj, 0);
            send_raw_mac_frame(beacon, true, 0, 0, true, 2);
            return;
        }

        if (cmd_id == 0x01 && mac.src_mode == 3 && mac.payload.size() >= 2) { // Association Request
            const uint8_t cap = mac.payload[1];
            const bool is_ffd = (cap & 0x02) != 0;
            const bool rx_on = (cap & 0x08) != 0;
            const int64_t now_ms = steady_ms_now();
            uint16_t pid = 0x1A62;
            uint64_t cie = 0;
            uint8_t seq = 1;
            uint16_t assigned = 0xFFFF;
            uint8_t status = 0x02; // PAN Access Denied
            bool allowed = false;
            std::vector<uint8_t> rsp;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                pid = pan_id_;
                cie = coord_ieee_;
                seq = mac_seq_++;
                allowed = (permit_join_until_ms_ > now_ms);
                if (allowed && mac.src_ext != 0) {
                    auto it = devices_.find(mac.src_ext);
                    if (it == devices_.end()) {
                        ZigbeeDevice d;
                        d.ieee = mac.src_ext;
                        d.short_addr = allocate_short_addr_locked();
                        d.name = "Zigbee " + zigbee::ieee_to_hex(d.ieee).substr(12);
                        d.rx_on_when_idle = rx_on;
                        d.is_ffd = is_ffd;
                        d.online = true;
                        d.lqi = lqi;
                        d.rssi = rssi;
                        d.last_seen_epoch = epoch_sec_now();
                        it = devices_.emplace(d.ieee, std::move(d)).first;
                    } else {
                        if (it->second.short_addr == 0 || it->second.short_addr >= 0xFFF8) {
                            it->second.short_addr = allocate_short_addr_locked();
                        }
                        it->second.rx_on_when_idle = rx_on;
                        it->second.is_ffd = is_ffd;
                        it->second.online = true;
                        it->second.lqi = lqi;
                        it->second.rssi = rssi;
                        it->second.last_seen_epoch = epoch_sec_now();
                    }
                    assigned = it->second.short_addr;
                    status = 0x00;
                    pending_transport_key_[mac.src_ext] = true;
                    tclk_pending_.erase(mac.src_ext);
                    last_interview_ms_.erase(mac.src_ext);
                    // Drop any stale queued AssocRsp/frames for this re-associating device
                    purge_indirect_for_locked(mac.src_ext, false);
                    rsp = zigbee::build_mac_assoc_response(seq, pid, mac.src_ext, cie, assigned, status);
                    if (indirect_queue_.size() > 64) indirect_queue_.pop_front();
                    indirect_queue_.push_back(IndirectTxEntry{
                        mac.src_ext, assigned, std::move(rsp), false, now_ms + 15000, true, now_ms});
                    // Program hardware SrcMatch for BOTH extended (AssocPoll) & short (DataPoll) immediately
                    sync_src_match_locked(mac.src_ext, assigned, true);
                    db_dirty_ = true;
                }
            }
            if (allowed) {
                LOGI("Zigbee", "Assoc Req from %s -> short 0x%04X (rx_on=%d ffd=%d rssi=%d)",
                     zigbee::ieee_to_hex(mac.src_ext).c_str(), assigned, rx_on ? 1 : 0, is_ffd ? 1 : 0, rssi);
                emit_zigbee_event("device_joined");
            }
            return;
        }

        if (cmd_id == 0x04) { // MAC Data Request (Poll)
            flush_indirect_for(mac.src_mode == 3 ? mac.src_ext : 0,
                               mac.src_mode == 2 ? mac.src_short : 0xFFFF);
            return;
        }
        return;
    }

    if (mac.frame_type == 1 && !mac.payload.empty()) { // MAC Data -> Zigbee NWK
        handle_nwk_frame(mac, lqi, rssi);
    }
}

void ZigbeeManager::handle_nwk_frame(const zigbee::MacFrame& mac, uint8_t lqi, int8_t rssi) {
    uint64_t fallback_ieee = (mac.src_mode == 3) ? mac.src_ext : 0;
    std::array<uint8_t, 16> key_snap{};
    uint64_t dev_ieee_for_update = 0;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        key_snap = nwk_key_;
        if (fallback_ieee == 0 && mac.src_mode == 2) {
            if (auto* d = find_device_by_short_locked(mac.src_short)) {
                fallback_ieee = d->ieee;
            }
        }
        if (mac.payload.size() >= 6) {
            const uint16_t nwk_src = zigbee::read_le16(mac.payload.data() + 4);
            if (fallback_ieee == 0) {
                if (auto* d = find_device_by_short_locked(nwk_src)) fallback_ieee = d->ieee;
            }
        }
    }

    zigbee::NwkFrame nwk;
    if (!zigbee::parse_nwk_frame(mac.payload, key_snap, fallback_ieee, nwk)) {
        const int64_t now_ms = steady_ms_now();
        bool should_log = false;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            if ((now_ms - last_decrypt_err_log_ms_) > 2000 && !devices_.empty()) {
                last_decrypt_err_log_ms_ = now_ms;
                should_log = true;
            }
        }
        if (should_log) {
            LOGW("Zigbee", "NWK parse/decrypt miss (len=%zu src_mode=%u short=0x%04X ext=%s rssi=%d)",
                 mac.payload.size(), mac.src_mode, mac.src_short,
                 fallback_ieee ? zigbee::ieee_to_hex(fallback_ieee).c_str() : "none", rssi);
        }
        return;
    }

    // Handle unencrypted/encrypted NWK Rejoin Request (cmd=0x06)
    if (nwk.frame_type == 1 && !nwk.payload.empty() && nwk.payload[0] == 0x06) {
        uint64_t src_ieee = nwk.has_src_ext ? nwk.src_ext : (nwk.sec_src_ext ? nwk.sec_src_ext : fallback_ieee);
        if (src_ieee != 0) {
            uint16_t saddr = 0xFFFF;
            uint16_t pid = 0x1A62;
            uint64_t cie = 0;
            uint8_t mseq = 1, nseq = 1;
            uint32_t fc = 1;
            bool ok = false, secured_button = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                auto it = devices_.find(src_ieee);
                if (it != devices_.end() || permit_join_until_ms_ > steady_ms_now()) {
                    if (it == devices_.end()) {
                        ZigbeeDevice d;
                        d.ieee = src_ieee;
                        d.short_addr = allocate_short_addr_locked();
                        d.name = "Zigbee " + zigbee::ieee_to_hex(d.ieee).substr(12);
                        it = devices_.emplace(src_ieee, std::move(d)).first;
                    }
                    it->second.online = true;
                    it->second.lqi = lqi;
                    it->second.rssi = rssi;
                    it->second.last_seen_epoch = epoch_sec_now();
                    if (nwk.payload.size() >= 2) {
                        it->second.rx_on_when_idle = (nwk.payload[1] & 0x08) != 0;
                    }
                    saddr = it->second.short_addr;
                    secured_button = nwk.security && zigbee::is_aqara_t1_button(it->second.model);
                    pid = pan_id_;
                    cie = coord_ieee_;
                    mseq = mac_seq_++;
                    nseq = nwk_seq_++;
                    fc = nwk_frame_counter_++;
                    ok = true;
                    db_dirty_ = true;
                }
            }
            if (ok) {
                std::vector<uint8_t> rsp_pay{0x07}; // Rejoin Response
                zigbee::write_le16(rsp_pay, saddr);
                rsp_pay.push_back(0x00); // Status = Success
                // Reply at the address the button still polls with. The response
                // payload tells it which assigned address to use afterwards.
                const uint16_t dst = secured_button && zigbee::is_valid_device_short_addr(nwk.src_short)
                    ? nwk.src_short : saddr;
                auto nwk_pkt = zigbee::build_nwk_frame(
                    1, dst, 0x0000, nseq, rsp_pay, nwk.security, key_snap, fc, cie, true, src_ieee, true);
                auto mac_psdu = zigbee::build_mac_data_short(mseq, pid, dst, 0x0000, true, nwk_pkt);
                queue_rejoin_response(src_ieee, dst, std::move(mac_psdu), secured_button);
                LOGI("Zigbee", "Handled NWK Rejoin from %s -> 0x%04X (sec=%d)",
                     zigbee::ieee_to_hex(src_ieee).c_str(), saddr, nwk.security ? 1 : 0);
            }
        }
        return;
    }

    if (nwk.frame_type != 0) return; // Other NWK cmds (link status/route req) ignored for single-hop coordinator

    uint64_t dev_ieee = nwk.sec_src_ext ? nwk.sec_src_ext : (nwk.has_src_ext ? nwk.src_ext : fallback_ieee);
    if (dev_ieee == 0) return;

    std::array<uint8_t, 16> dev_tclk = zigbee::kDefaultTrustCenterLinkKey;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        auto it = devices_.find(dev_ieee);
        if (it == devices_.end()) return;
        if (zigbee::is_valid_device_short_addr(nwk.src_short) && it->second.short_addr != nwk.src_short) {
            const uint16_t old_short = it->second.short_addr;
            it->second.short_addr = nwk.src_short;
            db_dirty_ = true;
            sync_src_match_locked(dev_ieee, old_short);
            sync_src_match_locked(dev_ieee, nwk.src_short);
        }
        it->second.lqi = lqi;
        it->second.rssi = rssi;
        it->second.online = true;
        it->second.last_seen_epoch = epoch_sec_now();
        pending_transport_key_.erase(dev_ieee);
        dev_tclk = it->second.link_key;
        dev_ieee_for_update = dev_ieee;
    }

    zigbee::ApsFrame aps;
    if (!zigbee::parse_aps_frame(nwk.payload, dev_tclk, dev_ieee, aps)) {
        if (!zigbee::parse_aps_frame(nwk.payload, zigbee::kDefaultTrustCenterLinkKey, dev_ieee, aps)) {
            LOGW("Zigbee", "APS parse/decrypt failed from %s (short=0x%04X)",
                 zigbee::ieee_to_hex(dev_ieee).c_str(), nwk.src_short);
            return;
        }
    }

    ZigbeeDevice dev_copy;
    bool notify = false;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        auto it = devices_.find(dev_ieee_for_update);
        if (it == devices_.end()) return;
        const bool was_interviewed = it->second.interviewed;
        handle_aps_frame(it->second, nwk, aps);
        dev_copy = it->second;
        it->second.reported.clear();
        const bool became_interviewed = (!was_interviewed && it->second.interviewed);
        notify = became_interviewed || (aps.frame_type == 0 && aps.profile_id == 0x0104);
    }

    if (notify) {
        if (cb_.on_device_updated) {
            cb_.on_device_updated(zigbee::ieee_to_hex(dev_copy.ieee), dev_copy);
        }
        emit_zigbee_event("device_updated", &dev_copy);
    }
}

void ZigbeeManager::handle_aps_frame(ZigbeeDevice& dev,
                                     const zigbee::NwkFrame& nwk,
                                     const zigbee::ApsFrame& aps) {
    (void)nwk;
    if (aps.frame_type == 2) return; // APS ACK
    if (aps.ack_req && aps.frame_type == 0) {
        const auto ack = zigbee::build_aps_ack(aps);
        send_nwk_aps_to_device(dev.ieee, ack, true, !dev.rx_on_when_idle, false);
    }

    if (aps.frame_type == 1) {
        handle_aps_command(dev, aps);
        return;
    }

    if (aps.profile_id == 0x0000) {
        handle_zdo_message(dev, aps.cluster_id, aps.payload);
    } else if (aps.profile_id == 0x0104) {
        handle_zcl_message(dev, aps.cluster_id, aps.src_ep, aps.payload);
    }
}

void ZigbeeManager::handle_aps_command(ZigbeeDevice& dev, const zigbee::ApsFrame& aps) {
    if (aps.payload.empty()) return;
    const uint8_t cmd = aps.payload[0];
    if (cmd == 0x08 && aps.payload.size() >= 2) { // APS Request Key (0x04 = TCLK for Zigbee 3.0 BDB)
        if (aps.payload[1] == 0x04) {
            std::array<uint8_t, 16> new_tclk{};
            if (!read_urandom(new_tclk.data(), new_tclk.size())) new_tclk = zigbee::kDefaultTrustCenterLinkKey;
            dev.link_key = new_tclk;
            tclk_pending_[dev.ieee] = true;
            db_dirty_ = true;

            LOGI("Zigbee", "APS RequestKey(TCLK) from %s -> issuing new TCLK (direct)",
                 zigbee::ieee_to_hex(dev.ieee).c_str());

            auto hdr = zigbee::build_aps_transport_link_key(
                aps_seq_++, dev.ieee, coord_ieee_, new_tclk, zigbee::kDefaultTrustCenterLinkKey,
                aps_frame_counter_++);
            // Deliver directly into sleepy device's active RX window after RequestKey
            send_nwk_aps_to_device(dev.ieee, hdr, true, false, false, 10, false, true, false);
        } else {
            LOGW("Zigbee", "APS RequestKey unsupported key_type=0x%02X from %s",
                 aps.payload[1], zigbee::ieee_to_hex(dev.ieee).c_str());
        }
    } else if (cmd == 0x0F && aps.payload.size() >= 10) { // Verify Key Req (Zigbee 3.0 BDB)
        const uint8_t key_type = aps.payload[1];
        if (key_type == 0x04) {
            uint8_t status = 0x00;
            if (aps.payload.size() >= 26) {
                if (!zigbee::verify_aps_key_hash(dev.link_key, aps.payload.data() + 10)) {
                    status = 0xAD; // SECURITY_FAIL
                }
            }
            LOGI("Zigbee", "APS VerifyKey(TCLK) from %s -> ConfirmKey status=0x%02X (urgent direct)",
                 zigbee::ieee_to_hex(dev.ieee).c_str(), status);
            purge_indirect_for_locked(dev.ieee, true);
            auto confirm = zigbee::build_aps_verify_key_confirm(
                aps_seq_++, dev.ieee, dev.link_key, dev.link_key, aps_frame_counter_++, status, 0x04);
            send_nwk_aps_to_device(dev.ieee, confirm, true, false, false, 0, false, true, true);
            if (!dev.rx_on_when_idle) {
                send_nwk_aps_to_device(dev.ieee, confirm, true, true, false, 0, false, false, true);
            }
            if (status == 0x00) {
                tclk_pending_.erase(dev.ieee);
                last_interview_ms_.erase(dev.ieee);
                if (!dev.interviewed) {
                    queue_interview_steps(dev.ieee);
                }
            }
        }
    } else {
        LOGI("Zigbee", "APS unhandled cmd=0x%02X len=%zu from %s",
             cmd, aps.payload.size(), zigbee::ieee_to_hex(dev.ieee).c_str());
    }
}

void ZigbeeManager::handle_zdo_message(ZigbeeDevice& dev,
                                       uint16_t cluster_id,
                                       const std::vector<uint8_t>& zdo_pay) {
    if (zdo_pay.empty()) return;
    const uint8_t tsn = zdo_pay[0];
    if (cluster_id == 0x0000 && zdo_pay.size() >= 9) { // NWK_addr_req
        std::vector<uint8_t> body{0x00}; // status SUCCESS
        zigbee::write_le64(body, coord_ieee_);
        zigbee::write_le16(body, 0x0000);
        send_zdo_response(dev.ieee, 0x8000, tsn, body);
        return;
    }
    if (cluster_id == 0x0001 && zdo_pay.size() >= 3) { // IEEE_addr_req
        const uint16_t target_s = zigbee::read_le16(zdo_pay.data() + 1);
        std::vector<uint8_t> body;
        if (target_s == 0x0000) {
            body.push_back(0x00);
            zigbee::write_le64(body, coord_ieee_);
            zigbee::write_le16(body, 0x0000);
        } else if (auto* d = find_device_by_short_locked(target_s)) {
            body.push_back(0x00);
            zigbee::write_le64(body, d->ieee);
            zigbee::write_le16(body, d->short_addr);
        } else {
            body.push_back(0x81); // DEVICE_NOT_FOUND
            zigbee::write_le64(body, coord_ieee_);
            zigbee::write_le16(body, target_s);
        }
        send_zdo_response(dev.ieee, 0x8001, tsn, body);
        return;
    }
    if (cluster_id == 0x0002) { // Node_Desc_req
        // Coordinator Node Descriptor with Zigbee 3.0 stack compliance rev 22 (0x2C00) + TrustCenter/NwkMgr (0x0041)
        std::vector<uint8_t> body{
            0x00,       // Status SUCCESS
            0x00, 0x00, // NWKAddrOfInterest = 0x0000
            0x00, 0x40, // LogicalType=Coord(0), FreqBand=2.4GHz(0x4000)
            0x8F,       // MAC Cap: AltCoord|FFD|Mains|RxOn|AllocAddr
            0x00, 0x00, // Mfg Code
            0x50,       // MaxBufferSize = 80
            0xA0, 0x00, // MaxIncomingTransferSize = 160
            0x41, 0x2C, // ServerMask: PrimaryTC|NwkMgr|StackComplianceRev=22 (0x2C41)
            0xA0, 0x00, // MaxOutgoingTransferSize = 160
            0x00        // DescriptorCap
        };
        send_zdo_response(dev.ieee, 0x8002, tsn, body);
        return;
    }
    if (cluster_id == 0x0005 && zdo_pay.size() >= 3) { // Active_EP_req to coordinator
        std::vector<uint8_t> body{0x00, 0x00, 0x00, 0x01, 0x01}; // status=0, addr=0, cnt=1, ep=1
        send_zdo_response(dev.ieee, 0x8005, tsn, body);
        return;
    }
    if (cluster_id == 0x0004 && zdo_pay.size() >= 4) { // Simple_Desc_req to coordinator
        std::vector<uint8_t> body{
            0x00, 0x00, 0x00, // status=0, nwk=0x0000
            14,               // len=14: ep(1)+prof(2)+dev(2)+ver(1)+inCnt(1)+in(4)+outCnt(1)+out(4) -> 1+2+2+1+1+2+1+4 = 14
            0x01,             // EP 1
            0x04, 0x01,       // Profile HA 0x0104
            0x05, 0x00,       // DeviceId Configuration Tool 0x0005
            0x01,             // DeviceVersion
            0x01, 0x0A, 0x00, // InClusters: [Time 0x000A]
            0x02, 0x00, 0x00, 0x19, 0x00 // OutClusters: [Basic 0x0000, OTA 0x0019]
        };
        body[3] = static_cast<uint8_t>(body.size() - 4);
        send_zdo_response(dev.ieee, 0x8004, tsn, body);
        return;
    }
    if (cluster_id == 0x0006 && zdo_pay.size() >= 7) { // Match_Desc_req
        const uint16_t prof = zigbee::read_le16(zdo_pay.data() + 3);
        const bool match_ok = (prof == 0x0104 || prof == 0xFFFF);
        std::vector<uint8_t> body{
            static_cast<uint8_t>(match_ok ? 0x00 : 0x82),
            0x00, 0x00,
            static_cast<uint8_t>(match_ok ? 0x01 : 0x00)
        };
        if (match_ok) body.push_back(0x01); // Endpoint 1
        send_zdo_response(dev.ieee, 0x8006, tsn, body);
        return;
    }
    if (cluster_id == 0x0013 && zdo_pay.size() >= 12) { // Device_annce
        const uint16_t new_short = zigbee::read_le16(zdo_pay.data() + 1);
        if (zigbee::is_valid_device_short_addr(new_short) && dev.short_addr != new_short) {
            const uint16_t old_short = dev.short_addr;
            dev.short_addr = new_short;
            sync_src_match_locked(dev.ieee, old_short);
            sync_src_match_locked(dev.ieee, new_short);
        }
        const uint8_t cap = zdo_pay[11];
        dev.is_ffd = (cap & 0x02) != 0;
        dev.rx_on_when_idle = (cap & 0x08) != 0;
        db_dirty_ = true;
        LOGI("Zigbee", "Device_annce %s short=0x%04X (rx_on=%d)",
             zigbee::ieee_to_hex(dev.ieee).c_str(), dev.short_addr, dev.rx_on_when_idle ? 1 : 0);
        configure_button_locked(dev);
        queue_interview_steps(dev.ieee);
    } else if (cluster_id == 0x8005 && zdo_pay.size() >= 6) { // Active_EP_rsp
        if (zdo_pay[1] == 0x00) {
            const uint8_t cnt = zdo_pay[4];
            dev.endpoints.clear();
            for (uint8_t i = 0; i < cnt && static_cast<size_t>(5 + i) < zdo_pay.size(); ++i) {
                const uint8_t ep = zdo_pay[5 + i];
                if (ep > 0) {
                    dev.endpoints.push_back(ep);
                    std::vector<uint8_t> sd_req;
                    zigbee::write_le16(sd_req, dev.short_addr);
                    sd_req.push_back(ep);
                    send_zdo_request(dev.ieee, 0x0004, sd_req); // Simple_Desc_req
                }
            }
            LOGI("Zigbee", "Active_EP_rsp %s -> %zu endpoints", zigbee::ieee_to_hex(dev.ieee).c_str(), dev.endpoints.size());
            db_dirty_ = true;
        }
    } else if (cluster_id == 0x8004 && zdo_pay.size() >= 12) { // Simple_Desc_rsp
        if (zdo_pay[1] == 0x00) {
            const uint8_t sd_len = zdo_pay[4];
            if (5 + sd_len <= zdo_pay.size() && sd_len >= 8) {
                const uint8_t* sd = zdo_pay.data() + 5;
                const uint8_t ep = sd[0];
                const uint8_t in_cnt = sd[6];
                size_t off = 7;
                for (uint8_t i = 0; i < in_cnt && off + 2 <= sd_len; ++i) {
                    const uint16_t cl = zigbee::read_le16(sd + off);
                    off += 2;
                    if (!dev.has_cluster(cl)) dev.in_clusters.push_back(cl);
                }
                if (off < sd_len) {
                    const uint8_t out_cnt = sd[off++];
                    for (uint8_t i = 0; i < out_cnt && off + 2 <= sd_len; ++i) {
                        const uint16_t cl = zigbee::read_le16(sd + off);
                        off += 2;
                        if (std::find(dev.out_clusters.begin(), dev.out_clusters.end(), cl) == dev.out_clusters.end()) {
                            dev.out_clusters.push_back(cl);
                        }
                    }
                }
                update_device_category_locked(dev);
                const bool tclk_busy = (tclk_pending_.count(dev.ieee) && tclk_pending_[dev.ieee]);
                dev.interviewed = !tclk_busy;
                db_dirty_ = true;
                LOGI("Zigbee", "Simple_Desc_rsp %s ep=%u cat=%s in_clusters=%zu out_clusters=%zu tclk_busy=%d",
                     zigbee::ieee_to_hex(dev.ieee).c_str(), ep, dev.category.c_str(),
                     dev.in_clusters.size(), dev.out_clusters.size(), tclk_busy ? 1 : 0);

                if (tclk_busy) {
                    return;
                }

                // Read Basic cluster Manufacturer & Model
                if (dev.has_cluster(0x0000)) {
                    send_zcl_frame(dev, ep, 0x0000, 0x00, 0x00, {0x04, 0x00, 0x05, 0x00});
                }
                // Bind key reporting clusters (including Thermostat 0x0201) to coordinator
                for (uint16_t bcl : {0x0001u, 0x0006u, 0x0008u, 0x0201u, 0x0402u, 0x0405u, 0x0406u, 0x0B04u}) {
                    if (dev.has_cluster(bcl)) {
                        std::vector<uint8_t> breq;
                        zigbee::write_le64(breq, dev.ieee);
                        breq.push_back(ep);
                        zigbee::write_le16(breq, bcl);
                        breq.push_back(0x03); // Ext dst mode
                        zigbee::write_le64(breq, coord_ieee_);
                        breq.push_back(0x01); // Coordinator ep 1
                        send_zdo_request(dev.ieee, 0x0021, breq);
                    }
                }
                // Configure Thermostat limits & attribute reporting BEFORE reading attributes
                if (dev.has_cluster(0x0201)) {
                    send_zcl_frame(dev, ep, 0x0201, 0x00, 0x02,
                                   zigbee::build_zcl_write_thermostat_limits_payload(500, 3000));
                    send_zcl_frame(dev, ep, 0x0201, 0x00, 0x06,
                                   zigbee::build_zcl_configure_reporting_thermostat_payload());
                    send_zcl_frame(dev, ep, 0x0201, 0x00, 0x00, {0x00, 0x00, 0x12, 0x00, 0x1C, 0x00});
                }
                // Query Tuya MCU datapoints if device exposes 0xEF00
                if (dev.has_cluster(0xEF00)) {
                    send_zcl_frame(dev, ep, 0xEF00, 0x01, 0x03, {});
                }
                // Write CIE IEEE address + Enroll for IAS Zone sensors (door/motion/leak)
                if (dev.has_cluster(0x0500)) {
                    std::vector<uint8_t> cie_w{0x10, 0x00, 0xF0}; // WriteAttributes CIE addr (0x0010, type=IEEE 0xF0)
                    zigbee::write_le64(cie_w, coord_ieee_);
                    send_zcl_frame(dev, ep, 0x0500, 0x00, 0x02, cie_w);
                }
            }
        }
    }
}

void ZigbeeManager::handle_zcl_message(ZigbeeDevice& dev,
                                       uint16_t cluster_id,
                                       uint8_t src_ep,
                                       const std::vector<uint8_t>& zcl_pay) {
    uint8_t cmd_id = 0, tsn = 0;
    bool cluster_spec = false;
    const bool button = zigbee::is_aqara_t1_button(dev.model);
    auto updates = zigbee::decode_zcl_frame(cluster_id, src_ep, zcl_pay, cmd_id, tsn, cluster_spec, button);

    if (std::find(dev.endpoints.begin(), dev.endpoints.end(), src_ep) == dev.endpoints.end() && src_ep > 0) {
        dev.endpoints.push_back(src_ep);
    }
    if (!dev.has_cluster(cluster_id) && !(button && cluster_id == 0x0006)) {
        dev.in_clusters.push_back(cluster_id);
    }

    // Respond to IAS Zone Enroll Request automatically
    if (cluster_id == 0x0500 && cluster_spec && cmd_id == 0x01) {
        send_zcl_frame(dev, src_ep, 0x0500, 0x11, 0x00, {0x00, 0x01}); // ZoneEnrollRsp: SUCCESS, zone=1
    }

    // Respond to Tuya MCU Time Sync Request (0xEF00 cmd=0x24)
    if (cluster_id == 0xEF00 && cluster_spec && cmd_id == 0x24) {
        const time_t now_utc = time(nullptr);
        struct tm tm_loc{};
        localtime_r(&now_utc, &tm_loc);
        const uint32_t utc32 = static_cast<uint32_t>(now_utc > 0 ? now_utc : 0);
        const uint32_t loc32 = static_cast<uint32_t>(static_cast<int64_t>(now_utc) + tm_loc.tm_gmtoff);
        std::vector<uint8_t> pay{0x18, tsn, 0x24};
        if (zcl_pay.size() >= 5) {
            pay.push_back(zcl_pay[3]);
            pay.push_back(zcl_pay[4]);
        } else {
            pay.push_back(0x00);
            pay.push_back(0x01);
        }
        auto push_be32 = [&](uint32_t v) {
            pay.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
            pay.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
            pay.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
            pay.push_back(static_cast<uint8_t>(v & 0xFF));
        };
        push_be32(utc32);
        push_be32(loc32);
        send_nwk_aps_to_device(dev.ieee,
                               zigbee::build_aps_data(src_ep, 0xEF00, 0x0104, 1, aps_seq_++, false, pay),
                               true, !dev.rx_on_when_idle, false);
    }

    // Respond to incoming ZCL ReadAttributes (cmd=0x00) on Time (0x000A) / Basic (0x0000) clusters
    bool replied_read_attr = false;
    if (!cluster_spec && cmd_id == 0x00 && zcl_pay.size() >= 5) {
        const uint8_t rsp_fc = static_cast<uint8_t>(((zcl_pay[0] & 0x08) ^ 0x08) | 0x10);
        if (cluster_id == 0x000A) {
            const time_t now_utc = time(nullptr);
            struct tm tm_loc{};
            localtime_r(&now_utc, &tm_loc);
            const int64_t zb_utc_raw = static_cast<int64_t>(now_utc) - kZigbeeEpochOffsetSec;
            const uint32_t zb_utc = static_cast<uint32_t>(std::max<int64_t>(0, zb_utc_raw));
            const uint32_t zb_loc = static_cast<uint32_t>(std::max<int64_t>(0, zb_utc_raw + tm_loc.tm_gmtoff));
            std::vector<uint8_t> rsp{rsp_fc, tsn, 0x01};
            for (size_t off = 3; off + 2 <= zcl_pay.size(); off += 2) {
                const uint16_t aid = zigbee::read_le16(zcl_pay.data() + off);
                zigbee::write_le16(rsp, aid);
                if (aid == 0x0000) { // Time (UTC uint32 0xE2)
                    rsp.push_back(0x00);
                    rsp.push_back(0xE2);
                    zigbee::write_le32(rsp, zb_utc);
                } else if (aid == 0x0001) { // TimeStatus (bitmap8 0x18)
                    rsp.push_back(0x00);
                    rsp.push_back(0x18);
                    rsp.push_back(0x07);
                } else if (aid == 0x0002) { // TimeZone (int32 0x2B)
                    rsp.push_back(0x00);
                    rsp.push_back(0x2B);
                    zigbee::write_le32(rsp, static_cast<uint32_t>(static_cast<int32_t>(tm_loc.tm_gmtoff)));
                } else if (aid == 0x0007) { // LocalTime (uint32 0x23)
                    rsp.push_back(0x00);
                    rsp.push_back(0x23);
                    zigbee::write_le32(rsp, zb_loc);
                } else {
                    rsp.push_back(0x86); // UNSUPPORTED_ATTRIBUTE
                }
            }
            send_nwk_aps_to_device(dev.ieee,
                                   zigbee::build_aps_data(src_ep, 0x000A, 0x0104, 1, aps_seq_++, false, rsp),
                                   true, !dev.rx_on_when_idle, false);
            replied_read_attr = true;
        } else if (cluster_id == 0x0000) {
            std::vector<uint8_t> rsp{rsp_fc, tsn, 0x01};
            for (size_t off = 3; off + 2 <= zcl_pay.size(); off += 2) {
                const uint16_t aid = zigbee::read_le16(zcl_pay.data() + off);
                zigbee::write_le16(rsp, aid);
                if (aid == 0x0000) { // ZCLVersion
                    rsp.push_back(0x00);
                    rsp.push_back(0x20);
                    rsp.push_back(0x08);
                } else if (aid == 0x0007) { // PowerSource = Mains
                    rsp.push_back(0x00);
                    rsp.push_back(0x30);
                    rsp.push_back(0x01);
                } else {
                    rsp.push_back(0x86);
                }
            }
            send_nwk_aps_to_device(dev.ieee,
                                   zigbee::build_aps_data(src_ep, 0x0000, 0x0104, 1, aps_seq_++, false, rsp),
                                   true, !dev.rx_on_when_idle, false);
            replied_read_attr = true;
        }
    }

    // DefaultResponse when disableDefaultResponse bit (0x10) is clear and command wasn't DefaultResponse/ReadAttr reply
    if (!replied_read_attr && zcl_pay.size() >= 3 && (zcl_pay[0] & 0x10) == 0 && (cluster_spec || cmd_id != 0x0B)) {
        const uint8_t dir_flip = static_cast<uint8_t>((zcl_pay[0] & 0x08) ^ 0x08) | 0x10;
        const std::vector<uint8_t> drsp{dir_flip, tsn, 0x0B, cmd_id, 0x00};
        send_nwk_aps_to_device(dev.ieee,
                               zigbee::build_aps_data(src_ep, cluster_id, 0x0104, 1, aps_seq_++, false, drsp),
                               true, !dev.rx_on_when_idle, false);
    }

    for (const auto& u : updates) {
        if ((u.is_num || u.is_bool) && !(button && u.key == "on")) dev.reported.push_back(u.key);
        if (u.key == "manufacturer") {
            dev.manufacturer = sanitize_ascii_str(u.str_val);
            if (!dev.manufacturer.empty() && dev.name.rfind("Zigbee ", 0) == 0 && !dev.model.empty()) {
                dev.name = dev.model;
            }
        } else if (u.key == "model") {
            dev.model = sanitize_ascii_str(u.str_val);
            if (dev.name.rfind("Zigbee ", 0) == 0 && !dev.model.empty()) {
                dev.name = dev.model;
            }
        } else if (u.key == "on") {
            if (button) continue;
            dev.has_on = true;
            dev.on_state = u.bool_val;
        } else if (u.key == "brightness") {
            dev.has_brightness = true;
            dev.brightness_pct = std::clamp(static_cast<int>(u.num_val + 0.5), 0, 100);
        } else if (u.key == "color_temp") {
            dev.has_color_temp = true;
            dev.color_temp_mireds = std::clamp(static_cast<int>(u.num_val), 150, 550);
        } else if (u.key == "temperature") {
            dev.has_temp = true;
            dev.temperature_c = u.num_val;
        } else if (u.key == "target_temp" || (u.key == "cool_setpoint" && !dev.has_target_temp)) {
            dev.set_target(u.num_val, true);
        } else if (u.key == "hvac_mode") {
            dev.update_hvac(u.str_val, false);
        } else if (u.key == "humidity") {
            dev.has_humidity = true;
            dev.humidity_pct = u.num_val;
        } else if (u.key == "pressure") {
            dev.has_pressure = true;
            dev.pressure_hpa = u.num_val;
        } else if (u.key == "illuminance") {
            dev.has_illuminance = true;
            dev.illuminance_lux = u.num_val;
        } else if (u.key == "occupancy") {
            dev.has_occupancy = true;
            dev.occupancy = u.bool_val;
        } else if (u.key == "alarm") {
            dev.has_alarm = true;
            dev.alarm = u.bool_val;
        } else if (u.key == "contact") {
            dev.has_contact = true;
            dev.contact = u.bool_val;
        } else if (u.key == "battery") {
            dev.has_battery = true;
            dev.battery_pct = std::clamp(static_cast<int>(u.num_val + 0.5), 0, 100);
        } else if (u.key == "power") {
            dev.has_power = true;
            dev.power_w = u.num_val;
        } else if (u.key == "voltage") {
            dev.has_voltage = true;
            dev.voltage_v = u.num_val;
        } else if (u.key == "action") {
            if (button) {
                if (cluster_id == 0x0006) {
                    // Toggle/off in command mode are ambiguous. Retry setup
                    // without manufacturing a click from a command or rejoin.
                    dev.button_event_mode = false;
                    continue;
                }
                const auto now = steady_ms_now();
                dev.button_event_mode = true;
                if (dev.last_action_ms >= 0 && now - dev.last_action_ms < 3000 &&
                    dev.last_action_tsn == tsn && u.str_val == dev.last_action) continue;
                dev.last_action_ms = now;
                dev.last_action_tsn = tsn;
                LOGI("Zigbee", "Aqara T1 action=%s ep=%u tsn=%u", u.str_val.c_str(), src_ep, tsn);
            }
            dev.reported.push_back("action");
            dev.last_action = u.str_val;
            dev.last_action_epoch = epoch_sec_now();
        }
    }
    update_device_category_locked(dev);
    configure_button_locked(dev);
    db_dirty_ = true;
}

void ZigbeeManager::configure_button_locked(ZigbeeDevice& dev, bool force) {
    if (!zigbee::is_aqara_t1_button(dev.model) || !zigbee::is_valid_device_short_addr(dev.short_addr)) return;
    if (tclk_pending_.count(dev.ieee) && tclk_pending_.at(dev.ieee)) return;
    const auto now = steady_ms_now();
    if (!force && (dev.button_event_mode ||
                   (dev.button_setup_ms >= 0 && now - dev.button_setup_ms < 30000))) return;
    dev.button_setup_ms = now;
    zigbee::replace_pending_write(indirect_queue_, dev.ieee, zigbee::PendingWrite::AqaraEventMode);
    auto write = zigbee::aqara_event_mode_write(zcl_tsn_++);
    const auto aps = zigbee::build_aps_data(1, 0xFCC0, 0x0104, 1, aps_seq_++, true, write);
    send_nwk_aps_to_device(dev.ieee, aps, true, !dev.rx_on_when_idle, false,
                           0, false, false, false, zigbee::PendingWrite::AqaraEventMode);
    LOGI("Zigbee", "Aqara T1 event mode requested ep=1 tsn=%u indirect=%d", write[3], !dev.rx_on_when_idle);
}

void ZigbeeManager::update_device_category_locked(ZigbeeDevice& d) {
    if (zigbee::is_aqara_t1_button(d.model)) d.category = "button";
    else if (d.has_cluster(0x0201) || d.has_target_temp || d.has_hvac_mode) d.category = "thermostat";
    else if (d.has_cluster(0x0300) || d.has_cluster(0x0008)) d.category = "light";
    else if (d.has_cluster(0x0B04) || d.has_cluster(0x0702)) d.category = "plug";
    else if (d.has_cluster(0x0006) && d.rx_on_when_idle) d.category = "switch";
    else if (d.has_cluster(0x0406) || d.has_occupancy) d.category = "motion";
    else if (d.has_cluster(0x0500) || d.has_contact) d.category = "contact";
    else if (d.has_cluster(0x0402) || d.has_cluster(0x0405) || d.has_temp || d.has_humidity) d.category = "sensor";
    else if (!d.last_action.empty()) d.category = "button";
    else if (d.has_cluster(0x0006)) d.category = "switch";
}

void ZigbeeManager::send_nwk_aps_to_device(uint64_t ieee,
                                           const std::vector<uint8_t>& aps_payload,
                                           bool nwk_secure,
                                           bool force_indirect,
                                           bool include_dst_ext,
                                           int delay_before_ms,
                                           bool include_src_ext,
                                           bool force_direct,
                                           bool prioritize,
                                           zigbee::PendingWrite kind) {
    // Expects caller holds state_mu_
    auto it = devices_.find(ieee);
    if (it == devices_.end()) return;
    const uint16_t dst_short = it->second.short_addr;
    const bool indirect = !force_direct && (force_indirect || !it->second.rx_on_when_idle);

    auto nwk_pkt = zigbee::build_nwk_frame(
        0, dst_short, 0x0000, nwk_seq_++, aps_payload, nwk_secure, nwk_key_,
        nwk_frame_counter_++, coord_ieee_, include_src_ext || nwk_secure, ieee, include_dst_ext);
    if (++tx_since_save_ >= 200) {
        tx_since_save_ = 0;
        db_dirty_ = true;
    }
    auto mac_psdu = zigbee::build_mac_data_short(mac_seq_++, pan_id_, dst_short, 0x0000, true, nwk_pkt);
    if (indirect) {
        const int64_t now_ms = steady_ms_now();
        for (auto qit = indirect_queue_.begin(); qit != indirect_queue_.end();) {
            if (qit->expires_steady_ms < now_ms) qit = indirect_queue_.erase(qit);
            else ++qit;
        }
        if (indirect_queue_.size() > 64) indirect_queue_.pop_front();
        IndirectTxEntry entry{ieee, dst_short, std::move(mac_psdu), true, now_ms + 600000, false, now_ms, kind};
        if (prioritize) indirect_queue_.push_front(std::move(entry));
        else indirect_queue_.push_back(std::move(entry));
        sync_src_match_locked(ieee, dst_short, prioritize);
    } else if (prioritize) {
        send_raw_mac_frame(mac_psdu, false, 2, delay_before_ms, true, 0);
    } else {
        send_raw_mac_frame(mac_psdu, true, 3, delay_before_ms, false, 3);
    }
}

void ZigbeeManager::send_zdo_request(uint64_t ieee, uint16_t cluster_id, const std::vector<uint8_t>& zdo_body) {
    std::vector<uint8_t> pay{zdo_tsn_++};
    pay.insert(pay.end(), zdo_body.begin(), zdo_body.end());
    auto aps = zigbee::build_aps_data(0, cluster_id, 0x0000, 0, aps_seq_++, true, pay);
    send_nwk_aps_to_device(ieee, aps, true, false, false);
}

void ZigbeeManager::send_zdo_response(uint64_t ieee, uint16_t rsp_cluster_id, uint8_t tsn, const std::vector<uint8_t>& zdo_body) {
    std::vector<uint8_t> pay{tsn};
    pay.insert(pay.end(), zdo_body.begin(), zdo_body.end());
    auto aps = zigbee::build_aps_data(0, rsp_cluster_id, 0x0000, 0, aps_seq_++, true, pay);
    send_nwk_aps_to_device(ieee, aps, true, false, false);
}

void ZigbeeManager::send_zcl_frame(ZigbeeDevice& dev,
                                   uint8_t dst_ep,
                                   uint16_t cluster_id,
                                   uint8_t fc,
                                   uint8_t cmd_id,
                                   const std::vector<uint8_t>& cmd_payload,
                                   zigbee::PendingWrite kind) {
    std::vector<uint8_t> pay{fc, zcl_tsn_++, cmd_id};
    pay.insert(pay.end(), cmd_payload.begin(), cmd_payload.end());
    auto aps = zigbee::build_aps_data(dst_ep, cluster_id, 0x0104, 1, aps_seq_++, true, pay);
    send_nwk_aps_to_device(dev.ieee, aps, true, !dev.rx_on_when_idle, false,
                           0, false, false, false, kind);
}

void ZigbeeManager::queue_interview_steps(uint64_t ieee) {
    const int64_t now = steady_ms_now();
    if (last_interview_ms_.count(ieee) && (now - last_interview_ms_[ieee]) < 4000) return;
    last_interview_ms_[ieee] = now;
    auto it = devices_.find(ieee);
    if (it == devices_.end()) return;
    std::vector<uint8_t> ep_req;
    zigbee::write_le16(ep_req, it->second.short_addr);
    send_zdo_request(ieee, 0x0002, ep_req); // Node_Desc_req
    send_zdo_request(ieee, 0x0005, ep_req); // Active_EP_req
}

bool ZigbeeManager::has_pending_indirect_ext_locked(uint64_t ieee) const {
    const int64_t now = steady_ms_now();
    for (const auto& e : indirect_queue_) {
        if (e.expires_steady_ms >= now && e.dst_ieee == ieee) return true;
    }
    return false;
}

bool ZigbeeManager::has_pending_indirect_short_locked(uint16_t short_addr) const {
    const int64_t now = steady_ms_now();
    for (const auto& e : indirect_queue_) {
        if (e.expires_steady_ms >= now && e.dst_short == short_addr) return true;
    }
    return false;
}

void ZigbeeManager::sync_src_match_locked(uint64_t ieee, uint16_t short_addr, bool urgent_spinel) {
    const bool want_ext = (ieee != 0) && has_pending_indirect_ext_locked(ieee);
    const bool want_short = (short_addr != 0xFFFF && short_addr < 0xFFF8) && has_pending_indirect_short_locked(short_addr);
    const bool has_ext = (src_matched_exts_.count(ieee) && src_matched_exts_[ieee]);
    const bool has_short = (src_matched_shorts_.count(short_addr) && src_matched_shorts_[short_addr]);

    auto queue_spinel = [&](const std::vector<uint8_t>& sp, bool urgent) {
        std::lock_guard<std::mutex> txk(tx_mu_);
        QueuedTx qt;
        qt.raw_spinel = sp;
        qt.urgent = urgent;
        if (urgent) tx_queue_.push_front(std::move(qt));
        else tx_queue_.push_back(std::move(qt));
        tx_cv_.notify_one();
    };

    if (ieee != 0 && want_ext != has_ext) {
        std::vector<uint8_t> eb;
        zigbee::write_be64(eb, ieee);
        if (want_ext) {
            src_matched_exts_[ieee] = true;
            queue_spinel(zigbee::build_spinel_prop_insert(alloc_tid(), kPropSrcMatchExt, eb), urgent_spinel);
        } else {
            src_matched_exts_.erase(ieee);
            queue_spinel(zigbee::build_spinel_prop_remove(alloc_tid(), kPropSrcMatchExt, eb), false);
        }
    }
    if (short_addr != 0xFFFF && short_addr < 0xFFF8 && want_short != has_short) {
        std::vector<uint8_t> sb;
        zigbee::write_le16(sb, short_addr);
        if (want_short) {
            src_matched_shorts_[short_addr] = true;
            queue_spinel(zigbee::build_spinel_prop_insert(alloc_tid(), kPropSrcMatchShort, sb), urgent_spinel);
        } else {
            src_matched_shorts_.erase(short_addr);
            queue_spinel(zigbee::build_spinel_prop_remove(alloc_tid(), kPropSrcMatchShort, sb), false);
        }
    }
}

void ZigbeeManager::purge_indirect_for_locked(uint64_t ieee, bool keep_assoc_rsp, int64_t min_age_ms) {
    const int64_t now_ms = steady_ms_now();
    uint16_t short_hint = 0xFFFF;
    if (auto dit = devices_.find(ieee); dit != devices_.end()) {
        short_hint = dit->second.short_addr;
    }
    bool removed = false;
    for (auto qit = indirect_queue_.begin(); qit != indirect_queue_.end();) {
        if (qit->dst_ieee == ieee && !(keep_assoc_rsp && qit->is_assoc_rsp) &&
            (min_age_ms <= 0 || (qit->queued_steady_ms > 0 && (now_ms - qit->queued_steady_ms) >= min_age_ms))) {
            if (short_hint == 0xFFFF) short_hint = qit->dst_short;
            qit = indirect_queue_.erase(qit);
            removed = true;
        } else {
            ++qit;
        }
    }
    if (removed) {
        sync_src_match_locked(ieee, short_hint, false);
    }
}

void ZigbeeManager::queue_rejoin_response(uint64_t ieee, uint16_t destination,
                                             std::vector<uint8_t> psdu, bool secured_button) {
    std::lock_guard<std::mutex> lk(state_mu_);
    auto it = devices_.find(ieee);
    if (it == devices_.end()) return;
    const int64_t now = steady_ms_now();
    auto& dev = it->second;
    if (secured_button) {
        // Never deliver an old configuration request before a Rejoin Response.
        // Keep source matching armed until the replacement frames are queued.
        zigbee::replace_pending_write(indirect_queue_, ieee, zigbee::PendingWrite::RejoinResponse);
        zigbee::replace_pending_write(indirect_queue_, ieee, zigbee::PendingWrite::AqaraEventMode);
    }
    if (secured_button && dev.rx_on_when_idle) {
        send_raw_mac_frame(psdu, true, 3, 0, true);
    } else {
        if (indirect_queue_.size() > 64) indirect_queue_.pop_front();
        IndirectTxEntry entry{ieee, destination, std::move(psdu), true, now + 12000,
                              false, now, zigbee::PendingWrite::RejoinResponse};
        if (secured_button) indirect_queue_.push_front(std::move(entry));
        else indirect_queue_.push_back(std::move(entry));
        sync_src_match_locked(ieee, destination);
    }
    if (secured_button && !dev.button_event_mode) configure_button_locked(dev, true);
}

void ZigbeeManager::flush_indirect_for(uint64_t src_ext, uint16_t src_short) {
    std::vector<uint8_t> to_send;
    bool is_assoc_rsp = false;
    bool direct_transport = false;
    uint64_t popped_ieee = 0;
    uint16_t popped_short = 0xFFFF;
    bool queued_tk_indirect = false;

    {
        std::lock_guard<std::mutex> lk(state_mu_);
        const int64_t now = steady_ms_now();
        for (auto it = indirect_queue_.begin(); it != indirect_queue_.end(); ++it) {
            if (it->expires_steady_ms < now) continue;
            const bool ext_match = (src_ext != 0 && it->dst_ieee == src_ext);
            const bool short_match = (src_short != 0xFFFF && it->dst_short == src_short);
            if (ext_match || short_match) {
                to_send = std::move(it->mac_psdu);
                popped_ieee = it->dst_ieee;
                popped_short = it->dst_short;
                is_assoc_rsp = it->is_assoc_rsp;
                indirect_queue_.erase(it);

                if (is_assoc_rsp && pending_transport_key_[popped_ieee]) {
                    pending_transport_key_.erase(popped_ieee);
                    if (auto dit = devices_.find(popped_ieee); dit != devices_.end()) {
                        auto apdu = zigbee::build_aps_transport_network_key(
                            aps_seq_++, popped_ieee, coord_ieee_, nwk_key_, zigbee::kDefaultTrustCenterLinkKey,
                            aps_frame_counter_++, 0);
                        direct_transport = dit->second.rx_on_when_idle;
                        queued_tk_indirect = !direct_transport;
                        // Give always-on devices 60ms after AssocRsp to switch to their short addr before TransportKey
                        send_nwk_aps_to_device(popped_ieee, apdu, false, !direct_transport, true,
                                               direct_transport ? 60 : 0, true);
                    }
                }
                sync_src_match_locked(popped_ieee, popped_short, false);
                break;
            }
        }
    }

    // Transmit polled frame IMMEDIATELY at front of TX queue (no CSMA wait, within ~4ms over UART)
    if (!to_send.empty()) {
        send_raw_mac_frame(to_send, false, 1, 0, true, 0);
        if (is_assoc_rsp) {
            LOGI("Zigbee", "DataReq poll from %s -> flushed AssocRsp + queued TransportKey (%s)",
                 zigbee::ieee_to_hex(popped_ieee).c_str(),
                 queued_tk_indirect ? "indirect" : "direct+60ms");
        }
    }
}

uint16_t ZigbeeManager::allocate_short_addr_locked() {
    for (int tries = 0; tries < 500; ++tries) {
        uint16_t candidate = static_cast<uint16_t>(0x1000u + (rand() % 0xE000u));
        if (find_device_by_short_locked(candidate) == nullptr) return candidate;
    }
    return 0x1234;
}

ZigbeeDevice* ZigbeeManager::find_device_by_short_locked(uint16_t short_addr) {
    for (auto& kv : devices_) {
        if (kv.second.short_addr == short_addr) return &kv.second;
    }
    return nullptr;
}

ZigbeeDevice* ZigbeeManager::find_device_by_query_locked(const std::string& q) {
    if (auto hex = zigbee::hex_to_ieee(q)) {
        auto it = devices_.find(*hex);
        if (it != devices_.end()) return &it->second;
    }
    const std::string lq = normalize_ascii_lower(q);
    for (auto& kv : devices_) {
        if (normalize_ascii_lower(kv.second.name) == lq) return &kv.second;
    }
    for (auto& kv : devices_) {
        const std::string ln = normalize_ascii_lower(kv.second.name);
        if (!lq.empty() && ln.find(lq) != std::string::npos) return &kv.second;
    }
    return nullptr;
}

bool ZigbeeManager::is_permit_join_active() const {
    std::lock_guard<std::mutex> lk(state_mu_);
    return permit_join_until_ms_ > steady_ms_now();
}

int ZigbeeManager::permit_join_remaining_sec() const {
    std::lock_guard<std::mutex> lk(state_mu_);
    const int64_t rem = permit_join_until_ms_ - steady_ms_now();
    return rem > 0 ? static_cast<int>((rem + 999) / 1000) : 0;
}

bool ZigbeeManager::set_permit_join(int seconds) {
    if (!hw_present_.load() || !ready_.load()) return false;
    const int clamped = std::clamp(seconds, 0, 254);
    uint16_t pid = 0x1A62;
    uint64_t cie = 0;
    uint8_t mseq = 1, nseq = 1, aseq = 1, ztsn = 1;
    uint32_t fc = 1;
    std::array<uint8_t, 16> nk{};
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        permit_join_until_ms_ = (clamped > 0) ? (steady_ms_now() + static_cast<int64_t>(clamped) * 1000) : 0;
        pid = pan_id_;
        cie = coord_ieee_;
        mseq = mac_seq_++;
        nseq = nwk_seq_++;
        aseq = aps_seq_++;
        ztsn = zdo_tsn_++;
        fc = nwk_frame_counter_++;
        nk = nwk_key_;
    }
    // Broadcast Mgmt_Permit_Joining_req (ZDO 0x0036) to 0xFFFC
    std::vector<uint8_t> zdo{ztsn, static_cast<uint8_t>(clamped), 0x01};
    auto aps = zigbee::build_aps_data(0, 0x0036, 0x0000, 0, aseq, false, zdo);
    auto nwk = zigbee::build_nwk_frame(0, 0xFFFC, 0x0000, nseq, aps, true, nk, fc, cie, true);
    auto mac = zigbee::build_mac_data_short(mseq, pid, 0xFFFF, 0x0000, false, nwk);
    send_raw_mac_frame(mac, true, 0);
    LOGI("Zigbee", "Permit Join set to %ds", clamped);
    emit_zigbee_event("permit_join_changed");
    return true;
}

bool ZigbeeManager::set_channel(int channel) {
    const int ch = std::clamp(channel, 11, 26);
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cfg_.channel = ch;
    }
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        channel_ = ch;
        db_dirty_ = true;
    }
    if (ready_.load()) {
        std::vector<uint8_t> r;
        send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropPhyChan, {static_cast<uint8_t>(ch)}), r, 400);
    }
    save_network_db(true);
    emit_zigbee_event("channel_changed");
    return true;
}

bool ZigbeeManager::control_device(const std::string& id_or_name,
                                   const std::string& command,
                                   int value,
                                   std::string* error_out) {
    if (!ready_.load()) {
        if (error_out) *error_out = "zigbee_not_ready";
        return false;
    }
    ZigbeeDevice dev_copy;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        ZigbeeDevice* d = find_device_by_query_locked(id_or_name);
        if (!d) {
            if (error_out) *error_out = "device_not_found";
            return false;
        }
        const uint8_t ep = d->endpoints.empty() ? 1 : d->endpoints.front();
        const std::string cmd = normalize_ascii_lower(command);
        if (cmd == "on" || cmd == "turn_on") {
            send_zcl_frame(*d, ep, 0x0006, 0x01, 0x01, {});
            d->has_on = true;
            d->on_state = true;
        } else if (cmd == "off" || cmd == "turn_off") {
            send_zcl_frame(*d, ep, 0x0006, 0x01, 0x00, {});
            d->has_on = true;
            d->on_state = false;
        } else if (cmd == "toggle") {
            send_zcl_frame(*d, ep, 0x0006, 0x01, 0x02, {});
            d->has_on = true;
            d->on_state = !d->on_state;
        } else if (cmd == "brightness") {
            const int pct = std::clamp(value, 0, 100);
            const uint8_t lvl = static_cast<uint8_t>(std::clamp(pct * 254 / 100, 0, 254));
            std::vector<uint8_t> pl{lvl, 0x03, 0x00}; // MoveToLevelWithOnOff, 0.3s transition
            send_zcl_frame(*d, ep, 0x0008, 0x01, 0x04, pl);
            d->has_brightness = true;
            d->brightness_pct = pct;
            d->has_on = true;
            d->on_state = (pct > 0);
        } else if (cmd == "color_temp") {
            const int mireds = std::clamp(value, 153, 500);
            std::vector<uint8_t> pl;
            zigbee::write_le16(pl, static_cast<uint16_t>(mireds));
            zigbee::write_le16(pl, 3);
            send_zcl_frame(*d, ep, 0x0300, 0x01, 0x0A, pl);
            d->has_color_temp = true;
            d->color_temp_mireds = mireds;
        } else if (cmd == "identify") {
            std::vector<uint8_t> pl{0x0A, 0x00}; // 10s
            send_zcl_frame(*d, ep, 0x0003, 0x01, 0x00, pl);
        } else if (cmd == "target_temp" || cmd == "setpoint" || cmd == "temperature") {
            const bool is_yndx = zigbee::is_yndx_00518_device(d->model, d->manufacturer, d->name);
            const double temp_c = zigbee::normalize_thermostat_target_temp(value, is_yndx);
            constexpr auto kind = zigbee::PendingWrite::Setpoint;
            zigbee::replace_pending_write(indirect_queue_, d->ieee, kind);
            if (d->has_cluster(0x0201)) {
                // Ensure Min/MaxHeatSetpointLimit unlock full range (YNDX-00518 defaults max to 22.0C)
                const int16_t max_lim = (is_yndx || temp_c <= 30.0) ? 3000 : 4500;
                send_zcl_frame(*d, ep, 0x0201, 0x00, 0x02,
                               zigbee::build_zcl_write_thermostat_limits_payload(500, max_lim), kind);
                send_zcl_frame(*d, ep, 0x0201, 0x00, 0x02,
                               zigbee::build_zcl_write_thermostat_setpoint_payload(temp_c), kind);
            } else if (d->has_cluster(0xEF00)) {
                // Tuya DP 2 / DP 16 (32-bit BE x10 or degrees)
                const int32_t v10 = static_cast<int32_t>(temp_c * 10.0 + 0.5);
                // An optimistic setpoint is not evidence that the valve reported DP16.
                const uint8_t dp_id = d->received_setpoint ? 16 : 2;
                std::vector<uint8_t> pl{0x00, zcl_tsn_, dp_id, 0x02, 0x00, 0x04,
                    static_cast<uint8_t>((v10 >> 24) & 0xFF),
                    static_cast<uint8_t>((v10 >> 16) & 0xFF),
                    static_cast<uint8_t>((v10 >> 8) & 0xFF),
                    static_cast<uint8_t>(v10 & 0xFF)};
                send_zcl_frame(*d, ep, 0xEF00, 0x01, 0x00, pl, kind);
            } else {
                if (error_out) *error_out = "unsupported_command";
                return false;
            }
            d->set_target(temp_c, false);
        } else if (cmd == "hvac_mode") {
            if (!zigbee::valid_hvac_mode(value)) {
                if (error_out) *error_out = "invalid_hvac_mode";
                return false;
            }
            const auto mode_val = static_cast<uint8_t>(value);
            const bool yndx = zigbee::is_yndx_00518_device(d->model, d->manufacturer, d->name);
            if (yndx && value == 3) {
                if (error_out) *error_out = "unsupported_hvac_mode";
                return false;
            }
            constexpr auto kind = zigbee::PendingWrite::Mode;
            zigbee::replace_pending_write(indirect_queue_, d->ieee, kind);
            if (d->has_cluster(0x0201)) {
                send_zcl_frame(*d, ep, 0x0201, 0x00, 0x02, {0x1C, 0x00, 0x30, mode_val}, kind);
                if (yndx && d->has_cluster(0x0006) && (value == 0 || value == 4)) {
                    const uint8_t on = value == 4 ? 1 : 0;
                    send_zcl_frame(*d, ep, 0x0006, 0x01, on, {}, kind);
                }
            } else if (d->has_cluster(0xEF00)) {
                const uint8_t on_b = (mode_val != 0) ? 1 : 0;
                send_zcl_frame(*d, ep, 0xEF00, 0x01, 0x00, {0x00, zcl_tsn_, 0x01, 0x01, 0x00, 0x01, on_b}, kind);
            } else {
                if (error_out) *error_out = "unsupported_command";
                return false;
            }
            d->update_hvac(mode_val == 0 ? "off" : mode_val == 1 ? "auto" :
                           mode_val == 3 ? "cool" : "heat", true);
        } else if (cmd == "refresh") {
            if (d->has_cluster(0x0006)) send_zcl_frame(*d, ep, 0x0006, 0x00, 0x00, {0x00, 0x00});
            if (d->has_cluster(0x0008)) send_zcl_frame(*d, ep, 0x0008, 0x00, 0x00, {0x00, 0x00});
            if (d->has_cluster(0x0201)) send_zcl_frame(*d, ep, 0x0201, 0x00, 0x00, {0x00, 0x00, 0x12, 0x00, 0x1C, 0x00});
            if (d->has_cluster(0x0402)) send_zcl_frame(*d, ep, 0x0402, 0x00, 0x00, {0x00, 0x00});
            if (d->has_cluster(0x0405)) send_zcl_frame(*d, ep, 0x0405, 0x00, 0x00, {0x00, 0x00});
            if (d->has_cluster(0x0001)) send_zcl_frame(*d, ep, 0x0001, 0x00, 0x00, {0x21, 0x00});
            if (d->has_cluster(0xEF00)) send_zcl_frame(*d, ep, 0xEF00, 0x01, 0x03, {});
        } else {
            if (error_out) *error_out = "unsupported_command";
            return false;
        }
        db_dirty_ = true;
        dev_copy = *d;
    }
    if (cb_.on_device_updated) cb_.on_device_updated(zigbee::ieee_to_hex(dev_copy.ieee), dev_copy);
    emit_zigbee_event("device_updated", &dev_copy);
    return true;
}

bool ZigbeeManager::rename_device(const std::string& ieee_hex, const std::string& new_name) {
    const auto parsed = zigbee::hex_to_ieee(ieee_hex);
    if (!parsed) return false;
    const std::string clean = sanitize_ascii_str(new_name, 64);
    if (clean.empty()) return false;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        auto it = devices_.find(*parsed);
        if (it == devices_.end()) return false;
        it->second.name = clean;
        db_dirty_ = true;
    }
    save_network_db(true);
    emit_zigbee_event("device_updated");
    return true;
}

bool ZigbeeManager::interview_device(const std::string& ieee_hex) {
    if (!ready_.load()) return false;
    const auto parsed = zigbee::hex_to_ieee(ieee_hex);
    if (!parsed) return false;
    std::lock_guard<std::mutex> lk(state_mu_);
    auto it = devices_.find(*parsed);
    if (it == devices_.end()) return false;
    last_interview_ms_.erase(*parsed);
    configure_button_locked(it->second, true);
    queue_interview_steps(*parsed);
    return true;
}

bool ZigbeeManager::remove_device(const std::string& ieee_hex, bool send_leave) {
    const auto parsed = zigbee::hex_to_ieee(ieee_hex);
    if (!parsed) return false;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        auto it = devices_.find(*parsed);
        if (it == devices_.end()) return false;
        if (send_leave && ready_.load()) {
            std::vector<uint8_t> req;
            zigbee::write_le64(req, it->second.ieee);
            req.push_back(0x00);
            send_zdo_request(it->second.ieee, 0x0034, req); // Mgmt_Leave_req
        }
        devices_.erase(it);
        db_dirty_ = true;
    }
    save_network_db(true);
    emit_zigbee_event("device_removed");
    return true;
}

bool ZigbeeManager::reset_network() {
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        devices_.clear();
        indirect_queue_.clear();
        pending_transport_key_.clear();
        src_matched_exts_.clear();
        src_matched_shorts_.clear();
        if (!read_urandom(nwk_key_.data(), nwk_key_.size())) {
            nwk_key_ = {0x4F,0x50,0x45,0x4E,0x53,0x54,0x41,0x54,0x49,0x4F,0x4E,0x5A,0x42,0x33,0x30,0x21};
        }
        nwk_frame_counter_ = 2000;
        aps_frame_counter_ = 100;
        permit_join_until_ms_ = 0;
        db_dirty_ = true;
    }
    if (ready_.load()) {
        std::vector<uint8_t> reply;
        send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropSrcMatchShort, {}), reply, 300);
        send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropSrcMatchExt, {}), reply, 300);
    }
    save_network_db(true);
    emit_zigbee_event("network_reset");
    return true;
}

std::vector<ZigbeeDevice> ZigbeeManager::list_devices() const {
    std::lock_guard<std::mutex> lk(state_mu_);
    std::vector<ZigbeeDevice> out;
    out.reserve(devices_.size());
    for (const auto& kv : devices_) out.push_back(kv.second);
    std::sort(out.begin(), out.end(), [](const ZigbeeDevice& a, const ZigbeeDevice& b) {
        return a.name < b.name;
    });
    return out;
}

json::Value ZigbeeManager::get_status_json() const {
    using json::Value;
    Value root = Value::make_obj();
    root["hardwarePresent"] = Value::make_bool(hw_present_.load());
    root["expectedByHardware"] = Value::make_bool(expected_by_hw_.load());
    root["ready"] = Value::make_bool(ready_.load());
    const int pj_rem = permit_join_remaining_sec();
    root["permitJoin"] = Value::make_bool(pj_rem > 0);
    root["permitJoinRemainingSec"] = Value::make_int(pj_rem);

    std::lock_guard<std::mutex> lk(state_mu_);
    root["dtPresent"] = Value::make_bool(dt_present_);
    root["pcbaHasZigbee"] = Value::make_bool(pcba_has_zigbee_);
    root["uartPath"] = Value::make_str(hw_present_.load() ? uart_path_ : "");
    root["diagnosticError"] = Value::make_str(diag_error_);
    root["ncpVersion"] = Value::make_str(ncp_version_);
    root["ieee"] = Value::make_str(coord_ieee_ ? zigbee::ieee_to_hex(coord_ieee_) : "");
    char pbuf[16];
    snprintf(pbuf, sizeof(pbuf), "0x%04X", pan_id_);
    root["panId"] = Value::make_str(pbuf);
    root["channel"] = Value::make_int(channel_);

    Value devs = Value::make_arr();
    for (const auto& kv : devices_) {
        const auto& d = kv.second;
        Value o = Value::make_obj();
        o["ieee"] = Value::make_str(zigbee::ieee_to_hex(d.ieee));
        char sbuf[16];
        snprintf(sbuf, sizeof(sbuf), "0x%04X", d.short_addr);
        o["shortAddr"] = Value::make_str(sbuf);
        o["name"] = Value::make_str(d.name);
        o["manufacturer"] = Value::make_str(d.manufacturer);
        o["model"] = Value::make_str(d.model);
        o["category"] = Value::make_str(d.category);
        o["online"] = Value::make_bool(d.online);
        o["rxOnWhenIdle"] = Value::make_bool(d.rx_on_when_idle);
        o["interviewed"] = Value::make_bool(d.interviewed);
        o["lqi"] = Value::make_int(d.lqi);
        o["rssi"] = Value::make_int(d.rssi);
        o["lastSeen"] = Value::make_int(d.last_seen_epoch);

        Value st = Value::make_obj();
        if (d.has_on) st["on"] = Value::make_bool(d.on_state);
        if (d.has_brightness) st["brightness"] = Value::make_int(d.brightness_pct);
        if (d.has_color_temp) st["colorTemp"] = Value::make_int(d.color_temp_mireds);
        if (d.has_temp) st["temperature"] = Value::make_num(d.temperature_c);
        if (d.has_target_temp) st["targetTemperature"] = Value::make_num(d.target_temp_c);
        if (d.has_hvac_mode) st["hvacMode"] = Value::make_str(d.hvac_mode);
        if (d.has_humidity) st["humidity"] = Value::make_num(d.humidity_pct);
        if (d.has_pressure) st["pressure"] = Value::make_num(d.pressure_hpa);
        if (d.has_illuminance) st["illuminance"] = Value::make_num(d.illuminance_lux);
        if (d.has_occupancy) st["occupancy"] = Value::make_bool(d.occupancy);
        if (d.has_alarm) st["alarm"] = Value::make_bool(d.alarm);
        if (d.has_contact) st["contact"] = Value::make_bool(d.contact);
        if (d.has_battery) st["battery"] = Value::make_int(d.battery_pct);
        if (d.has_power) st["power"] = Value::make_num(d.power_w);
        if (d.has_voltage) st["voltage"] = Value::make_num(d.voltage_v);
        if (!d.last_action.empty()) st["action"] = Value::make_str(d.last_action);
        o["state"] = std::move(st);

        Value eps = Value::make_arr();
        for (uint8_t ep : d.endpoints) eps.push(Value::make_int(ep));
        o["endpoints"] = std::move(eps);
        devs.push(std::move(o));
    }
    root["devices"] = std::move(devs);
    return root;
}

std::string ZigbeeManager::get_assistant_summary() const {
    if (!hw_present_.load()) return "";
    std::lock_guard<std::mutex> lk(state_mu_);
    std::string out = "- Встроенный Zigbee 3.0 координатор: ";
    out += ready_.load() ? ("активен (канал " + std::to_string(channel_) + ", устройств: " + std::to_string(devices_.size()) + ")")
                         : "ожидает инициализации";
    if (devices_.empty()) {
        out += ". Для поиска устройств используйте zigbee_permit_join.\n";
        return out;
    }
    out += ":\n";
    for (const auto& kv : devices_) {
        const auto& d = kv.second;
        out += "  * " + d.name + " [" + zigbee::ieee_to_hex(d.ieee) + "] (" + d.category + ")";
        if (d.has_on) out += d.on_state ? " ВКЛ" : " ВЫКЛ";
        if (d.has_temp) out += " " + std::to_string(d.temperature_c).substr(0, 5) + "°C";
        if (d.has_humidity) out += " " + std::to_string(static_cast<int>(d.humidity_pct)) + "%";
        if (d.has_contact) out += d.contact ? " закрыто" : " ОТКРЫТО";
        if (d.has_occupancy && d.occupancy) out += " ДВИЖЕНИЕ";
        out += "\n";
    }
    return out;
}

void ZigbeeManager::emit_zigbee_event(const char* kind, const ZigbeeDevice* dev) {
    if (!cb_.broadcast_event) return;
    json::Value evt = json::Value::make_obj();
    evt["type"] = json::Value::make_str("zigbee");
    evt["event"] = json::Value::make_str(kind ? kind : "update");
    if (dev) evt["ieee"] = json::Value::make_str(zigbee::ieee_to_hex(dev->ieee));
    evt["zigbee"] = get_status_json();
    cb_.broadcast_event(evt);
}

void ZigbeeManager::mark_db_dirty() {
    std::lock_guard<std::mutex> lk(state_mu_);
    db_dirty_ = true;
}

bool ZigbeeManager::load_network_db() {
    std::lock_guard<std::mutex> lk(state_mu_);
    if (!read_urandom(nwk_key_.data(), nwk_key_.size())) {
        nwk_key_ = {0x4F,0x50,0x45,0x4E,0x53,0x54,0x41,0x54,0x49,0x4F,0x4E,0x5A,0x42,0x33,0x30,0x21};
    }
    FILE* fp = fopen(db_path_.c_str(), "rb");
    if (!fp) return false;
    std::string raw;
    char buf[4096];
    while (size_t n = fread(buf, 1, sizeof(buf), fp)) raw.append(buf, n);
    fclose(fp);

    json::Value v;
    if (!json::Parser::parse(raw, v) || !v.is_obj()) return false;
    if (auto* x = v.get("panId"); x && x->is_num()) pan_id_ = static_cast<uint16_t>(x->as_int(pan_id_));
    if (auto* x = v.get("extPanId"); x && x->is_str()) {
        if (auto p = zigbee::hex_to_ieee(x->as_str())) ext_pan_id_ = *p;
    }
    if (auto* x = v.get("channel"); x && x->is_num()) channel_ = std::clamp(x->as_int(channel_), 11, 26);
    if (auto* x = v.get("nwkKey"); x && x->is_str()) {
        std::array<uint8_t, 16> tmp{};
        if (hex_to_bytes(x->as_str(), tmp.data(), 16)) nwk_key_ = tmp;
    }
    if (auto* x = v.get("nwkFrameCounter"); x && x->is_num()) {
        nwk_frame_counter_ = static_cast<uint32_t>(std::max<int64_t>(2000, x->as_int(2000) + 2000));
    }
    if (auto* x = v.get("apsFrameCounter"); x && x->is_num()) {
        aps_frame_counter_ = static_cast<uint32_t>(std::max<int64_t>(100, x->as_int(100) + 100));
    }

    if (auto* arr = v.get("devices"); arr && arr->is_arr()) {
        devices_.clear();
        for (const auto& item : arr->arr_val) {
            if (!item.is_obj()) continue;
            auto* ix = item.get("ieee");
            if (!ix || !ix->is_str()) continue;
            auto parsed = zigbee::hex_to_ieee(ix->as_str());
            if (!parsed) continue;
            ZigbeeDevice d;
            d.ieee = *parsed;
            if (auto* x = item.get("shortAddr"); x && x->is_num()) d.short_addr = static_cast<uint16_t>(x->as_int());
            if (auto* x = item.get("name"); x && x->is_str()) d.name = x->as_str();
            if (auto* x = item.get("manufacturer"); x && x->is_str()) d.manufacturer = x->as_str();
            if (auto* x = item.get("model"); x && x->is_str()) d.model = x->as_str();
            if (auto* x = item.get("category"); x && x->is_str()) d.category = x->as_str();
            if (auto* x = item.get("rxOnWhenIdle"); x && x->is_bool()) d.rx_on_when_idle = x->as_bool();
            if (auto* x = item.get("interviewed"); x && x->is_bool()) d.interviewed = x->as_bool();
            if (auto* x = item.get("linkKey"); x && x->is_str()) {
                hex_to_bytes(x->as_str(), d.link_key.data(), 16);
            }
            if (auto* eps = item.get("endpoints"); eps && eps->is_arr()) {
                for (const auto& ev : eps->arr_val) d.endpoints.push_back(static_cast<uint8_t>(ev.as_int(1)));
            }
            if (auto* cls = item.get("inClusters"); cls && cls->is_arr()) {
                for (const auto& cv : cls->arr_val) d.in_clusters.push_back(static_cast<uint16_t>(cv.as_int()));
            }
            if (auto* ocls = item.get("outClusters"); ocls && ocls->is_arr()) {
                for (const auto& cv : ocls->arr_val) d.out_clusters.push_back(static_cast<uint16_t>(cv.as_int()));
            }
            if (zigbee::is_aqara_t1_button(d.model)) update_device_category_locked(d);
            devices_[d.ieee] = std::move(d);
        }
    }
    return true;
}

bool ZigbeeManager::save_network_db(bool force) {
    std::string body;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        if (!force && !db_dirty_) return true;
        db_dirty_ = false;
        last_db_save_ms_ = steady_ms_now();

        using json::Value;
        Value v = Value::make_obj();
        v["panId"] = Value::make_int(pan_id_);
        v["extPanId"] = Value::make_str(zigbee::ieee_to_hex(ext_pan_id_));
        v["channel"] = Value::make_int(channel_);
        v["nwkKey"] = Value::make_str(bytes_to_hex(nwk_key_.data(), 16));
        v["nwkFrameCounter"] = Value::make_int(nwk_frame_counter_);
        v["apsFrameCounter"] = Value::make_int(aps_frame_counter_);

        Value devs = Value::make_arr();
        for (const auto& kv : devices_) {
            const auto& d = kv.second;
            Value o = Value::make_obj();
            o["ieee"] = Value::make_str(zigbee::ieee_to_hex(d.ieee));
            o["shortAddr"] = Value::make_int(d.short_addr);
            o["name"] = Value::make_str(d.name);
            o["manufacturer"] = Value::make_str(d.manufacturer);
            o["model"] = Value::make_str(d.model);
            o["category"] = Value::make_str(d.category);
            o["rxOnWhenIdle"] = Value::make_bool(d.rx_on_when_idle);
            o["interviewed"] = Value::make_bool(d.interviewed);
            o["linkKey"] = Value::make_str(bytes_to_hex(d.link_key.data(), 16));
            Value eps = Value::make_arr();
            for (uint8_t ep : d.endpoints) eps.push(Value::make_int(ep));
            o["endpoints"] = std::move(eps);
            Value cls = Value::make_arr();
            for (uint16_t cl : d.in_clusters) cls.push(Value::make_int(cl));
            o["inClusters"] = std::move(cls);
            Value ocls = Value::make_arr();
            for (uint16_t cl : d.out_clusters) ocls.push(Value::make_int(cl));
            o["outClusters"] = std::move(ocls);
            devs.push(std::move(o));
        }
        v["devices"] = std::move(devs);
        body = v.dump(2) + "\n";
    }

    std::lock_guard<std::mutex> flk(db_save_mu_);
    auto slash = db_path_.find_last_of('/');
    if (slash != std::string::npos) mkdir(db_path_.substr(0, slash).c_str(), 0755);
    std::string tmp = db_path_ + ".tmp";
    FILE* fp = fopen(tmp.c_str(), "wb");
    if (!fp) return false;
    bool ok = fwrite(body.data(), 1, body.size(), fp) == body.size();
    if (fflush(fp) != 0) ok = false;
    fsync(fileno(fp));
    if (fclose(fp) != 0) ok = false;
    if (!ok || rename(tmp.c_str(), db_path_.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

} // namespace openstation
