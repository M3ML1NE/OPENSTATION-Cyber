#pragma once

#include "web/http_ws_server.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>

namespace openstation {

// Home Assistant Core on the speaker (PRoot + the official ARM64 container image), managed from
// the web panel. Home Assistant runs as the shell user in its own session and survives daemon
// restarts (OTA, crash recovery): a new daemon adopts it through ha.pid. When it was left running
// by the user it is started again after boot and after unexpected exits (with back-off).
class LocalHomeAssistant {
public:
    explicit LocalHomeAssistant(std::string firmware_version);
    ~LocalHomeAssistant();
    LocalHomeAssistant(const LocalHomeAssistant&) = delete;
    LocalHomeAssistant& operator=(const LocalHomeAssistant&) = delete;

    void start();  // supervisor: adoption, autostart, crash restarts, stop escalation
    HttpResponse handle(const HttpRequest& request);

private:
    using Clock = std::chrono::steady_clock;

    void supervise();
    void reap();
    void adopt();
    void stop();
    void escalate_stop();
    bool launch_job(const std::string& action);
    bool run_job_shell(const char* command);
    bool quiesce();
    bool start_process();
    bool wait_ready(std::chrono::seconds limit);
    std::string ensure_installer();
    std::string perform(const std::string& action);
    HttpResponse status(const char* override_state = nullptr, int code = 200);

    const std::string firmware_version_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::thread job_;
    std::thread supervisor_;
    std::atomic<bool> shutdown_{false};
    pid_t pid_ = -1;         // Home Assistant supervisor shell (session leader)
    bool child_ = false;     // started by this daemon instance (waitpid) or adopted (/proc)
    bool leader_gone_ = false;  // supervisor shell exited; PRoot/Python may still be shutting down
    bool exit_clean_ = false;
    pid_t job_pid_ = -1;
    bool stopping_ = false;
    bool failed_ = false;
    Clock::time_point stop_deadline_{};
    Clock::time_point next_autostart_{};
    Clock::time_point running_since_{};
    int crash_count_ = 0;
    bool onboarding_pending_ = false;
    std::string operation_;
    std::string error_;
};

} // namespace openstation
