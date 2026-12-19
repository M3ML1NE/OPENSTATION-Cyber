#include "net/local_home_assistant.hpp"

#include "net/ha_installer_pin.hpp"
#include "net/http_client.hpp"
#include "ota/ota_manager.hpp"
#include "utils/json_min.hpp"
#include "utils/logger.hpp"

#include "mbedtls/sha256.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <glob.h>
#include <grp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/system_properties.h>
#include <sys/wait.h>
#include <unistd.h>

namespace openstation {
namespace {
constexpr char kStaging[] = "/data/local/tmp/openstation-home-assistant";
constexpr char kInstaller[] = "/data/local/openstation/ha-installer";
constexpr char kAutostart[] = "/data/local/openstation/ha_autostart";
constexpr int kShellId = 2000;
constexpr gid_t kInetGroup = 3003;
// Home Assistant shuts down cleanly on SIGTERM; give it time on this CPU before SIGKILL.
constexpr auto kStopGrace = std::chrono::seconds(45);
constexpr auto kBootSettle = std::chrono::seconds(30);
constexpr auto kHealthyReset = std::chrono::minutes(10);

constexpr char kCheck[] = R"SH(
set -eu
umask 077
cd /data/local/tmp/openstation-home-assistant
export GODEBUG=netdns=cgo
exec /proc/self/fd/3 check latest-release.json > update.log 2>&1
)SH";
constexpr char kStage[] = R"SH(
set -eu
umask 077
cd /data/local/tmp/openstation-home-assistant
rm -rf -- runtime.next
mkdir runtime.next
export GODEBUG=netdns=cgo GOMEMLIMIT=192MiB
if ! /system/bin/nice -n 10 /proc/self/fd/3 stage runtime.next > update.log 2>&1; then
    rm -rf -- runtime.next
    exit 1
fi
cp runtime.next/release.json latest-release.tmp
mv -- latest-release.tmp latest-release.json
)SH";
constexpr char kDiscard[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
rm -rf -- runtime.next
)SH";
constexpr char kSwitch[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
if [ -d runtime ]; then
    test ! -e runtime.previous
    test ! -e ha-config.snapshot
    cp -a ha-config ha-config.snapshot
    mv -- runtime runtime.previous
fi
mv -- runtime.next runtime
)SH";
constexpr char kRecover[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
if [ -d runtime.previous ]; then
    if [ -d ha-config.snapshot ]; then
        rm -rf -- ha-config
        mv -- ha-config.snapshot ha-config
    fi
    rm -rf -- runtime
    mv -- runtime.previous runtime
fi
rm -rf -- ha-config.snapshot runtime.next runtime.retired
)SH";
constexpr char kCommit[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
if [ -d runtime.previous ]; then
    mv -- runtime.previous runtime.retired
fi
rm -rf -- runtime.retired ha-config.snapshot
)SH";
constexpr char kPrepare[] = R"SH(
set -eu
umask 077
cd /data/local/tmp/openstation-home-assistant
mkdir -p ha-config/.storage work
export TMPDIR="$PWD/work"
set -C
if [ ! -e ha-config/configuration.yaml ]; then
    # Home Assistant 2026.12 requires confirmation for migrated YAML HTTP settings.
    if [ ! -e ha-config/.storage/http ]; then
        created_at=$(/system/bin/date -u +%Y-%m-%dT%H:%M:%SZ)
        cat > ha-config/.storage/http <<JSON
{
  "version": 3,
  "minor_version": 2,
  "key": "http",
  "data": {
    "stable": {
      "server_host": ["0.0.0.0"],
      "server_port": 8123,
      "ssl_peer_certificate_remote": false,
      "cors_allowed_origins": ["https://cast.home-assistant.io"],
      "login_attempts_threshold": -1,
      "ip_ban_enabled": true,
      "ssl_profile": "intermediate_v6",
      "use_x_frame_options": true,
      "created_at": "$created_at",
      "error": null,
      "error_message": null
    },
    "pending": null,
    "yaml_migration_done": true
  }
}
JSON
    fi
    cat > ha-config/configuration.yaml <<'YAML'
homeassistant:
  name: Station Max
frontend:
YAML
fi
)SH";
// ha.pid holds this shell's pid: it is the session leader (setsid), so signalling -pid reaches
// PRoot and Python too, and a restarted daemon can find and adopt the running instance.
constexpr char kRun[] = R"SH(
set -eu
cd /data/local/tmp/openstation-home-assistant
echo $$ > ha.pid
# Under memory pressure Android should reclaim Home Assistant before the UI and OpenStation.
echo 500 > /proc/self/oom_score_adj 2>/dev/null || true
export LD_LIBRARY_PATH="$PWD/runtime"
export PROOT_LOADER="$PWD/runtime/loader"
export PROOT_TMP_DIR="$PWD/work"
export PATH=/bin:/usr/bin:/sbin:/usr/sbin:/usr/local/bin
while true; do
    code=0
    /system/bin/nice -n 10 "$PWD/runtime/proot" --kill-on-exit -r "$PWD/runtime/ha-root" -b "$PWD/ha-config:/config" \
        -b /dev/null -b /dev/urandom -b /proc -w / \
        /usr/local/bin/python3 -m homeassistant --config /config --skip-pip || code=$?
    # Home Assistant asks its process supervisor to restart by exiting with 100.
    [ "$code" -eq 100 ] || exit "$code"
    /system/bin/sleep 1
done
)SH";

std::string location(const char* component) {
    return std::string(kStaging) + component;
}

bool available(const char* component, int mode) {
    return access(location(component).c_str(), mode) == 0;
}

bool package_ready() {
    return available("/runtime/proot", X_OK) && available("/runtime/loader", X_OK) &&
           available("/runtime/ha-root/usr/local/bin/python3", X_OK);
}

bool prepare_directory() {
    if (mkdir(kStaging, 0700) == 0) return chown(kStaging, kShellId, kShellId) == 0;
    struct stat info{};
    return errno == EEXIST && lstat(kStaging, &info) == 0 && S_ISDIR(info.st_mode) &&
           info.st_uid == kShellId && (info.st_mode & 0777) == 0700;
}

uint64_t free_bytes() {
    struct statvfs info{};
    const char* path = access(kStaging, F_OK) == 0 ? kStaging : "/data/local/tmp";
    if (statvfs(path, &info) != 0) return 0;
    return static_cast<uint64_t>(info.f_bavail) * info.f_frsize;
}

bool enough_storage() {
    return free_bytes() >= 4ULL * 1024 * 1024 * 1024;
}

bool installer_supported() {
    return std::strlen(kHaInstallerSha256) == 64;
}

bool autostart_enabled() {
    return access(kAutostart, F_OK) == 0;
}

void set_autostart(bool enabled) {
    if (!enabled) {
        unlink(kAutostart);
        return;
    }
    const int fd = open(kAutostart, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0) close(fd);
}

bool android_boot_completed() {
    char boot[PROP_VALUE_MAX] = {};
    return __system_property_get("sys.boot_completed", boot) > 0 && std::strcmp(boot, "1") == 0;
}

std::string sha256_hex(const unsigned char* data, size_t size) {
    unsigned char digest[32];
    if (mbedtls_sha256(data, size, digest, 0) != 0) return {};
    static const char* hex = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (unsigned char b : digest) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 15]);
    }
    return out;
}

std::string file_sha256(const char* path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    std::string body((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return sha256_hex(reinterpret_cast<const unsigned char*>(body.data()), body.size());
}

std::string version_from_file(const char* file) {
    std::ifstream input(location(file));
    if (!input) return {};
    std::string body(4096, '\0');
    input.read(&body[0], static_cast<std::streamsize>(body.size()));
    body.resize(static_cast<size_t>(input.gcount()));
    json::Value value;
    if (!json::Parser::parse(body, value) || !value.is_obj()) return {};
    const auto* field = value.get("version");
    return field ? field->as_str() : "";
}

std::string installed_version() {
    const auto recorded = version_from_file("/runtime/release.json");
    if (!recorded.empty()) return recorded;
    // The test installer predates the release metadata.
    glob_t files{};
    std::string version;
    const std::string pattern = location("/runtime/ha-root/usr/local/lib/python*/site-packages/homeassistant-*.dist-info/METADATA");
    if (glob(pattern.c_str(), 0, nullptr, &files) == 0 && files.gl_pathc == 1) {
        const std::string name = files.gl_pathv[0];
        constexpr char prefix[] = "/homeassistant-";
        const auto begin = name.rfind(prefix);
        const auto end = name.rfind(".dist-info/");
        if (begin != std::string::npos && end != std::string::npos && end > begin + sizeof(prefix) - 1) {
            version = name.substr(begin + sizeof(prefix) - 1, end - begin - sizeof(prefix) + 1);
        }
    }
    globfree(&files);
    return version;
}

bool listening() {
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return false;
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(8123);
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = connect(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local));
    if (rc < 0 && errno == EINPROGRESS) {
        pollfd ready{fd, POLLOUT, 0};
        int error = 0;
        socklen_t len = sizeof(error);
        rc = poll(&ready, 1, 25) == 1 &&
             getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) == 0 && error == 0 ? 0 : -1;
    }
    close(fd);
    return rc == 0;
}

bool healthy() {
    HttpClientRequest request;
    request.url = "http://127.0.0.1:8123/api/";
    request.timeout_ms = 1500;
    request.max_body_bytes = 4096;
    request.max_redirects = 0;
    const auto response = http_perform(request);
    return response.status_code == 401;
}

// True until the owner account exists: until then anyone on the network could claim the instance.
bool onboarding_user_pending() {
    HttpClientRequest request;
    request.url = "http://127.0.0.1:8123/api/onboarding";
    request.timeout_ms = 2500;
    request.max_body_bytes = 8192;
    request.max_redirects = 0;
    const auto response = http_perform(request);
    if (response.status_code != 200) return false;
    json::Value steps;
    if (!json::Parser::parse(response.body, steps) || !steps.is_arr()) return false;
    for (const auto& step : steps.arr_val) {
        const auto* name = step.get("step");
        const auto* done = step.get("done");
        if (name && name->as_str() == "user") return !(done && done->as_bool(false));
    }
    return false;
}

// The supervisor shell started by kRun: owned by the shell user and running our script.
bool is_ha_supervisor(pid_t pid) {
    if (pid <= 1) return false;
    const std::string proc = "/proc/" + std::to_string(pid);
    struct stat info{};
    if (stat(proc.c_str(), &info) != 0 || info.st_uid != static_cast<uid_t>(kShellId)) return false;
    std::ifstream input(proc + "/cmdline", std::ios::binary);
    std::string cmdline((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return cmdline.find("-m homeassistant") != std::string::npos &&
           cmdline.find(kStaging) != std::string::npos;
}

pid_t read_pidfile() {
    std::ifstream input(location("/ha.pid"));
    long pid = -1;
    if (!(input >> pid) || pid <= 1 || pid > INT_MAX) return -1;
    return static_cast<pid_t>(pid);
}

pid_t spawn_shell(const char* command) {
    const long fd_limit = sysconf(_SC_OPEN_MAX);
    if (fd_limit < 0 || fd_limit > INT_MAX) return -1;
    const pid_t child = fork();
    if (child != 0) return child;
    // The pinned installer lives under a root-only directory. Open it before
    // switching to shell and pass only its read-only descriptor to sh/nice.
    const bool installer_job = command == kCheck || command == kStage;
    if (installer_job) {
        const int installer = open(kInstaller, O_RDONLY | O_NOFOLLOW);
        if (installer < 0 || dup2(installer, 3) < 0) _exit(126);
        if (installer != 3) close(installer);
    }
    // Older Android kernels require AID_INET even for listening on loopback.
    if (setsid() < 0 || setgroups(1, &kInetGroup) < 0 || setgid(kShellId) < 0 || setuid(kShellId) < 0)
        _exit(126);
    for (int fd = installer_job ? 4 : STDERR_FILENO + 1; fd < fd_limit; ++fd) close(fd);
    const int fd = open("/dev/null", O_RDWR);
    if (fd < 0) _exit(126);
    for (int stream : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
        if (dup2(fd, stream) < 0) _exit(126);
    }
    if (fd > STDERR_FILENO) close(fd);
    const char* const environment[] = {"PATH=/system/bin:/system/xbin", nullptr};
    execle("/system/bin/sh", "sh", "-c", command, static_cast<char*>(nullptr), environment);
    _exit(127);
}

void signal_process(pid_t child, int signal) {
    if (child > 0 && kill(-child, signal) < 0) kill(child, signal);
}

bool wait_for_child(pid_t child) {
    int code = 0;
    pid_t rc;
    do {
        rc = waitpid(child, &code, 0);
    } while (rc < 0 && errno == EINTR);
    return rc == child && WIFEXITED(code) && WEXITSTATUS(code) == 0;
}

} // namespace

LocalHomeAssistant::LocalHomeAssistant(std::string firmware_version)
    : firmware_version_(std::move(firmware_version)) {}

LocalHomeAssistant::~LocalHomeAssistant() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shutdown_.store(true);
        signal_process(job_pid_, SIGTERM);
    }
    wake_.notify_all();
    if (supervisor_.joinable()) supervisor_.join();
    if (job_.joinable()) job_.join();
    // Home Assistant itself keeps running: the next daemon instance adopts it from ha.pid, so an
    // OTA or a daemon restart never kills it mid-write.
}

void LocalHomeAssistant::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (supervisor_.joinable()) return;
    supervisor_ = std::thread([this] { supervise(); });
}

void LocalHomeAssistant::adopt() {
    if (pid_ > 0) return;
    const pid_t pid = read_pidfile();
    if (!is_ha_supervisor(pid)) return;
    pid_ = pid;
    child_ = false;
    leader_gone_ = false;
    failed_ = false;
    running_since_ = Clock::now();
    LOGI("HomeAssistant", "Adopted running Home Assistant (pid %d)", static_cast<int>(pid));
}

void LocalHomeAssistant::reap() {
    if (pid_ <= 0) return;
    if (!leader_gone_) {
        if (child_) {
            int code = 0;
            const auto rc = waitpid(pid_, &code, WNOHANG);
            if (rc == pid_) {
                leader_gone_ = true;
                exit_clean_ = WIFEXITED(code) && WEXITSTATUS(code) == 0;
            } else if (rc < 0 && errno == ECHILD) {
                leader_gone_ = true;
                exit_clean_ = false;
            }
        } else if (!is_ha_supervisor(pid_)) {
            leader_gone_ = true;  // adopted instance: no exit status available
            exit_clean_ = false;
        }
    }
    if (!leader_gone_) return;
    // SIGTERM ends the shell at once while Python still shuts down: the instance is gone only
    // when its whole process group is (pid_ is the group id, so SIGKILL escalation still works).
    if (kill(-pid_, 0) == 0) return;
    const bool clean = exit_clean_;
    leader_gone_ = false;
    exit_clean_ = false;
    if (!stopping_) {
        failed_ = !clean;
        ++crash_count_;
        // 30 s, 1, 2, 4 ... up to 15 min between restarts of a crashing instance.
        const auto backoff = std::chrono::seconds(std::min(900, 30 << std::min(crash_count_ - 1, 5)));
        next_autostart_ = Clock::now() + backoff;
        LOGW("HomeAssistant", "Home Assistant exited unexpectedly (restart #%d in %llds)", crash_count_,
             static_cast<long long>(backoff.count()));
    } else {
        failed_ = false;
    }
    stopping_ = false;
    pid_ = -1;
    child_ = false;
    onboarding_pending_ = false;
}

void LocalHomeAssistant::stop() {
    reap();
    if (pid_ <= 0) return;
    if (!stopping_) stop_deadline_ = Clock::now() + kStopGrace;
    stopping_ = true;
    signal_process(pid_, SIGTERM);
}

void LocalHomeAssistant::escalate_stop() {
    if (pid_ > 0 && stopping_ && Clock::now() >= stop_deadline_) {
        LOGW("HomeAssistant", "Home Assistant ignored SIGTERM for %llds, killing it",
             static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(kStopGrace).count()));
        signal_process(pid_, SIGKILL);
    }
}

bool LocalHomeAssistant::run_job_shell(const char* command) {
    pid_t child;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutdown_.load()) return false;
        job_pid_ = child = spawn_shell(command);
    }
    const bool ok = child > 0 && wait_for_child(child);
    std::lock_guard<std::mutex> lock(mutex_);
    job_pid_ = -1;
    return ok;
}

bool LocalHomeAssistant::quiesce() {
    using namespace std::chrono_literals;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop();
    }
    const auto deadline = Clock::now() + kStopGrace + 15s;
    while (!shutdown_.load() && Clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            reap();
            escalate_stop();
            if (pid_ <= 0 && !listening()) return true;
        }
        std::this_thread::sleep_for(500ms);
    }
    return false;
}

bool LocalHomeAssistant::start_process() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (shutdown_.load()) return false;
    pid_ = spawn_shell(kRun);
    child_ = pid_ > 0;
    leader_gone_ = false;
    failed_ = pid_ <= 0;
    running_since_ = Clock::now();
    return !failed_;
}

bool LocalHomeAssistant::wait_ready(std::chrono::seconds limit) {
    using namespace std::chrono_literals;
    const auto deadline = Clock::now() + limit;
    while (!shutdown_.load() && Clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            reap();
            if (pid_ <= 0) return false;
        }
        if (healthy()) return true;
        std::this_thread::sleep_for(2s);
    }
    return false;
}

// The installer is a separate release asset (not linked into openstationd), pinned by SHA-256.
std::string LocalHomeAssistant::ensure_installer() {
    if (!installer_supported()) return "installer_unavailable";
    if (file_sha256(kInstaller) == kHaInstallerSha256) return {};
    HttpClientRequest request;
    request.url = "https://github.com/Olegu621/OPENSTATION/releases/download/v" + firmware_version_ +
                  "/openstation-ha-installer";
    request.timeout_ms = 180000;
    request.max_body_bytes = 64u * 1024 * 1024;
    request.abort_req = &shutdown_;
    const auto response = http_perform(request);
    if (response.status_code != 200 || response.truncated || response.body.empty()) {
        LOGW("HomeAssistant", "Installer download failed (HTTP %d, %s)", response.status_code,
             response.error.c_str());
        return "installer_download_failed";
    }
    const auto sum = sha256_hex(reinterpret_cast<const unsigned char*>(response.body.data()), response.body.size());
    if (sum != kHaInstallerSha256) {
        LOGW("HomeAssistant", "Installer checksum mismatch (%s)", sum.c_str());
        return "installer_download_failed";
    }
    char path[] = "/data/local/openstation/.ha-installer.XXXXXX";
    const int fd = mkstemp(path);
    if (fd < 0) return "installer_download_failed";
    const char* data = response.body.data();
    size_t remaining = response.body.size();
    while (remaining > 0) {
        const auto written = write(fd, data, remaining);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) break;
        data += written;
        remaining -= static_cast<size_t>(written);
    }
    const bool ready = remaining == 0 && fchmod(fd, 0755) == 0 && fsync(fd) == 0;
    close(fd);
    if (ready && rename(path, kInstaller) == 0) return {};
    unlink(path);
    return "installer_download_failed";
}

std::string LocalHomeAssistant::perform(const std::string& action) {
    if (action == "start") {
        if (!run_job_shell(kRecover) || !package_ready() || !run_job_shell(kPrepare) || !start_process()) {
            return "start_failed";
        }
        return {};
    }
    if (auto error = ensure_installer(); !error.empty()) return error;
    if (action == "check") return run_job_shell(kCheck) ? "" : "check_failed";

    if (available("/runtime.previous", F_OK) && !quiesce()) return "stop_failed";
    if (!run_job_shell(kRecover)) return "recovery_failed";
    const bool had_runtime = package_ready();
    const auto current = installed_version();
    if (action == "update") {
        if (current.empty()) return "version_unknown";
        if (!run_job_shell(kCheck)) return "check_failed";
        const auto latest = version_from_file("/latest-release.json");
        if (latest.empty()) return "version_unknown";
        if (OtaManager::compare_semver(latest, current) <= 0) return {};
    }
    if (!run_job_shell(kStage)) return "download_failed";
    const auto staged = version_from_file("/runtime.next/release.json");
    if (staged.empty() || (had_runtime && current.empty())) {
        run_job_shell(kDiscard);
        return "version_unknown";
    }
    if (had_runtime && OtaManager::compare_semver(staged, current) <= 0) {
        run_job_shell(kDiscard);
        return {};
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        operation_ = "switching";
    }
    if (!quiesce()) return "stop_failed";
    // The first start of a new image migrates the config and builds caches; under PRoot on this
    // CPU it takes ~1.5 min, so allow plenty before calling it failed.
    const auto ready_limit = std::chrono::minutes(had_runtime ? 5 : 10);
    if (!run_job_shell(kPrepare) || !run_job_shell(kSwitch) || !start_process() || !wait_ready(ready_limit)) {
        if (shutdown_.load()) return "start_failed";
        if (!had_runtime) {
            // Nothing to roll back to: keep the fresh installation (no 700 MB download again) and
            // let the panel offer to retry the start.
            quiesce();
            run_job_shell(kCommit);
            return "start_failed";
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            operation_ = "rolling_back";
        }
        if (!quiesce() || !run_job_shell(kRecover)) return "recovery_failed";
        return start_process() && wait_ready(std::chrono::minutes(10)) ? "reverted" : "recovery_failed";
    }

    return run_job_shell(kCommit) ? "" : "cleanup_failed";
}

// Called with mutex_ held. Runs perform() on the job thread; one job at a time.
bool LocalHomeAssistant::launch_job(const std::string& action) {
    if (!operation_.empty() || shutdown_.load()) return false;
    if (job_.joinable()) job_.join();  // previous job already left its final critical section
    operation_ = action == "check" ? "checking" : (action == "start" ? "starting" : "downloading");
    error_.clear();
    job_ = std::thread([this, action] {
        auto error = perform(action);
        std::lock_guard<std::mutex> lock(mutex_);
        // Starting or installing means "keep it running"; it comes back after reboots.
        if (error.empty() && (action == "start" || action == "install")) set_autostart(true);
        error_ = std::move(error);
        operation_.clear();
    });
    return true;
}

void LocalHomeAssistant::supervise() {
    using namespace std::chrono_literals;
    // Let Android finish booting (and the network come up) before touching Home Assistant.
    while (!shutdown_.load() && !android_boot_completed()) {
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait_for(lock, 2s, [this] { return shutdown_.load(); });
    }
    {
        std::unique_lock<std::mutex> lock(mutex_);
        adopt();
        if (pid_ <= 0) next_autostart_ = Clock::now() + kBootSettle;
    }
    auto next_onboarding_check = Clock::now();
    while (!shutdown_.load()) {
        bool check_onboarding = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait_for(lock, 5s, [this] { return shutdown_.load(); });
            if (shutdown_.load()) break;
            reap();
            escalate_stop();
            adopt();
            const auto now = Clock::now();
            if (pid_ > 0 && !stopping_ && crash_count_ > 0 && now - running_since_ >= kHealthyReset) {
                crash_count_ = 0;
            }
            if (pid_ <= 0 && operation_.empty() && autostart_enabled() && now >= next_autostart_ &&
                package_ready() && !listening()) {
                LOGI("HomeAssistant", "Starting Home Assistant (autostart)");
                // A start that fails before the process runs (e.g. broken runtime) retries slowly.
                next_autostart_ = now + std::chrono::minutes(2);
                launch_job("start");
            }
            if (pid_ > 0 && !stopping_ && now >= next_onboarding_check) {
                check_onboarding = true;
                next_onboarding_check = now + 60s;
            }
        }
        if (check_onboarding && listening()) {
            const bool pending = onboarding_user_pending();
            std::lock_guard<std::mutex> lock(mutex_);
            onboarding_pending_ = pending && pid_ > 0;
        }
    }
}

HttpResponse LocalHomeAssistant::status(const char* override_state, int code) {
    std::string state;
    const bool port_open = listening();
    if (override_state) state = override_state;
    else if (stopping_) state = "stopping";
    else if (port_open) state = "running";
    else if (pid_ > 0) state = "starting";
    else if (!package_ready()) state = "not_installed";
    else if (failed_) state = "start_failed";
    else state = "stopped";

    const auto installed = installed_version();
    const auto latest = version_from_file("/latest-release.json");
    auto out = json::Value::make_obj();
    out["state"] = json::Value::make_str(state);
    out["managed"] = json::Value::make_bool(pid_ > 0);
    out["operation"] = json::Value::make_str(operation_);
    out["error"] = json::Value::make_str(error_);
    out["installerAvailable"] = json::Value::make_bool(installer_supported());
    out["installedVersion"] = json::Value::make_str(installed);
    out["latestVersion"] = json::Value::make_str(latest);
    out["updateAvailable"] = json::Value::make_bool(!installed.empty() && !latest.empty() &&
            OtaManager::compare_semver(latest, installed) > 0);
    out["autostart"] = json::Value::make_bool(autostart_enabled());
    out["onboardingPending"] = json::Value::make_bool(onboarding_pending_ && port_open);
    out["freeBytes"] = json::Value::make_int(static_cast<int64_t>(free_bytes()));
    return HttpResponse::json(out.dump(), code);
}

HttpResponse LocalHomeAssistant::handle(const HttpRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    reap();
    adopt();
    if (request.method == "GET") return status();
    if (request.method != "POST" ||
        (request.content_type != "application/json" && request.content_type.rfind("application/json;", 0) != 0) ||
        (!request.origin.empty() && request.origin != "http://" + request.host &&
         request.origin != "https://" + request.host)) return status("invalid_request", 400);

    json::Value input;
    if (!json::Parser::parse(request.body, input) || !input.is_obj()) return status("invalid_request", 400);
    const auto* value = input.get("action");
    const auto action = value ? value->as_str() : "";
    if (!operation_.empty()) return status();
    if (action == "stop") {
        if (pid_ <= 0) return status("not_managed", 409);
        set_autostart(false);  // the user wants it off: no restart after reboot
        stop();
        return status(nullptr, 202);
    }
    if (action != "check" && action != "install" && action != "update" && action != "start")
        return status("invalid_request", 400);
    const bool installed = package_ready();
    if ((action == "install" && installed) || (action == "update" && !installed) ||
        (action == "start" && !installed && !available("/runtime.previous", F_OK))) return status();
    if ((action == "install" || action == "update") && pid_ <= 0 && listening()) {
        error_ = "external_instance";
        return status();
    }
    if (action == "start" && (pid_ > 0 || listening())) return status();
    if (!prepare_directory()) {
        error_ = "directory_failed";
        return status();
    }
    if ((action == "install" || action == "update") && !enough_storage()) {
        error_ = "disk_full";
        return status();
    }
    if (action != "start" && !installer_supported()) {
        error_ = "installer_unavailable";
        return status();
    }
    if (action == "start") {
        crash_count_ = 0;
        next_autostart_ = Clock::now();
    }
    launch_job(action);
    return status(nullptr, 202);
}

} // namespace openstation
