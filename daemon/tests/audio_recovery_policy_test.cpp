#include "hw/audio_recovery_policy.hpp"

#include <cassert>
#include <cerrno>
#include <cstring>

int main() {
    using openstation::AudioRecoveryTracker;
    using openstation::CaptureFailureKind;
    using openstation::capture_error_code;
    using openstation::classify_capture_errno;

    assert(std::strcmp(capture_error_code(0), "") == 0);
    assert(std::strcmp(capture_error_code(ENOENT), "no_pcm_device") == 0);
    assert(std::strcmp(capture_error_code(ENODEV), "no_pcm_device") == 0);
    assert(std::strcmp(capture_error_code(EBUSY), "device_busy") == 0);
    assert(std::strcmp(capture_error_code(EACCES), "permission_denied") == 0);

    assert(classify_capture_errno(ENOENT) == CaptureFailureKind::NoDevice);
    assert(classify_capture_errno(EBUSY) == CaptureFailureKind::Busy);

    AudioRecoveryTracker tracker;

    // Missing sound card node must never trigger HAL restarts.
    for (int i = 0; i < 12; ++i) {
        assert(!tracker.record_failure(CaptureFailureKind::NoDevice, false, true, false, true, 10000 + i * 1000));
        assert(!tracker.record_failure(CaptureFailureKind::Busy, false, true, false, true, 25000 + i * 1000));
    }

    // Boot incomplete / mic muted / paused capture must never trigger HAL restarts.
    for (int i = 0; i < 10; ++i) {
        assert(!tracker.record_failure(CaptureFailureKind::Busy, true, true, false, false, 40000 + i * 1000));
        assert(!tracker.record_failure(CaptureFailureKind::Busy, true, true, true, true, 55000 + i * 1000));
        assert(!tracker.record_failure(CaptureFailureKind::Busy, true, false, false, true, 70000 + i * 1000));
    }

    // Consecutive EBUSY while card node exists triggers once threshold is reached.
    for (int i = 0; i < AudioRecoveryTracker::kFailureThreshold - 1; ++i) {
        assert(!tracker.record_failure(CaptureFailureKind::Busy, true, true, false, true, 100000 + i * 1000));
    }
    assert(tracker.record_failure(CaptureFailureKind::Busy, true, true, false, true, 106000));
    assert(tracker.recovery_attempts == 1);

    // Cooldown prevents restarting again too soon even after enough failures.
    for (int i = 0; i < AudioRecoveryTracker::kFailureThreshold; ++i) {
        assert(!tracker.record_failure(CaptureFailureKind::DigitalSilenceBusy, true, true, false, true, 120000 + i * 1000));
    }

    // After cooldown expires, second recovery fires immediately since failures accumulated during cooldown.
    int64_t t = 200000;
    assert(tracker.record_failure(CaptureFailureKind::DigitalSilenceBusy, true, true, false, true, t));
    assert(tracker.recovery_attempts == 2);

    // Subsequent attempts after a reset require kFailureThreshold failures once cooldown expires.
    t += AudioRecoveryTracker::kCooldownMs + 5000;
    for (int attempt = 3; attempt <= AudioRecoveryTracker::kMaxConsecutiveRestarts; ++attempt) {
        for (int i = 0; i < AudioRecoveryTracker::kFailureThreshold - 1; ++i) {
            assert(!tracker.record_failure(CaptureFailureKind::DigitalSilenceBusy, true, true, false, true, t + i * 1000));
        }
        assert(tracker.record_failure(CaptureFailureKind::DigitalSilenceBusy, true, true, false, true, t + 10000));
        assert(tracker.recovery_attempts == attempt);
        t += AudioRecoveryTracker::kCooldownMs + 5000;
    }

    // After kMaxConsecutiveRestarts, fast retries are exhausted and extended cooldown applies.
    assert(tracker.recovery_exhausted());
    assert(tracker.active_cooldown_ms() == AudioRecoveryTracker::kExtendedCooldownMs);
    for (int i = 0; i < AudioRecoveryTracker::kFailureThreshold + 2; ++i) {
        assert(!tracker.record_failure(CaptureFailureKind::Busy, true, true, false, true, t + i * 1000));
    }

    // Once extended cooldown expires, one gentle background retry is allowed instead of staying wedged forever.
    // Failures accumulated during the cooldown already exceed the threshold, so it fires on the first one.
    t += AudioRecoveryTracker::kExtendedCooldownMs + 5000;
    assert(tracker.record_failure(CaptureFailureKind::Busy, true, true, false, true, t + 10000));
    assert(tracker.recovery_attempts == AudioRecoveryTracker::kMaxConsecutiveRestarts + 1);

    // Slow retries are bounded too: after kMaxExtendedRestarts the tracker gives up for good.
    while (!tracker.recovery_gave_up()) {
        t += AudioRecoveryTracker::kExtendedCooldownMs + 5000;
        for (int i = 0; i < AudioRecoveryTracker::kFailureThreshold - 1; ++i) {
            assert(!tracker.record_failure(CaptureFailureKind::Busy, true, true, false, true, t + i * 1000));
        }
        assert(tracker.record_failure(CaptureFailureKind::Busy, true, true, false, true, t + 10000));
    }
    assert(tracker.recovery_attempts ==
           AudioRecoveryTracker::kMaxConsecutiveRestarts + AudioRecoveryTracker::kMaxExtendedRestarts);
    t += AudioRecoveryTracker::kExtendedCooldownMs * 10;
    for (int i = 0; i < AudioRecoveryTracker::kFailureThreshold * 3; ++i) {
        assert(!tracker.record_failure(CaptureFailureKind::Busy, true, true, false, true, t + i * 1000));
    }

    // Manual recovery / reset_backoff clears exhausted state immediately.
    tracker.reset_backoff();
    assert(!tracker.recovery_exhausted());
    assert(!tracker.recovery_gave_up());
    assert(tracker.recovery_attempts == 0);
    assert(tracker.active_cooldown_ms() == AudioRecoveryTracker::kCooldownMs);

    // Healthy audio resets both consecutive failures and attempt budget.
    tracker.on_healthy_audio();
    assert(tracker.consecutive_busy_failures == 0);
    assert(tracker.recovery_attempts == 0);

    // CaptureSignalMonitor catches zero chunks, frozen repeated buffers (stuck monoRms),
    // constant DC, and +-1 LSB idle flat lines, while passing genuine varying PCM.
    {
        using openstation::CaptureChunkStats;
        using openstation::CaptureSignalMonitor;
        using openstation::inspect_capture_chunk;

        CaptureSignalMonitor mon;
        int16_t zeros[320] = {0};
        for (int i = 0; i < CaptureSignalMonitor::kDefaultZeroOrFrozenLimit; ++i) {
            assert(!mon.feed(inspect_capture_chunk(zeros, 320), false));
        }
        assert(mon.stalled_aaudio());
        assert(mon.consecutive_zero_chunks == CaptureSignalMonitor::kDefaultZeroOrFrozenLimit);

        // Frozen non-zero identical buffer repeated 75 times (VQE/HAL stuck hw_ptr)
        mon.reset();
        int16_t frozen[320];
        for (int i = 0; i < 320; ++i) frozen[i] = static_cast<int16_t>((i * 19) % 400 - 200);
        for (int i = 0; i < CaptureSignalMonitor::kDefaultZeroOrFrozenLimit; ++i) {
            assert(!mon.feed(inspect_capture_chunk(frozen, 320), false));
        }
        assert(mon.stalled_aaudio());
        assert(mon.consecutive_frozen_chunks == CaptureSignalMonitor::kDefaultZeroOrFrozenLimit);
        assert(mon.consecutive_zero_chunks == 0);

        // Constant DC buffer (min == max != 0)
        mon.reset();
        int16_t dc_buf[320];
        for (int i = 0; i < 320; ++i) dc_buf[i] = 123;
        for (int i = 0; i < CaptureSignalMonitor::kDefaultZeroOrFrozenLimit; ++i) {
            assert(!mon.feed(inspect_capture_chunk(dc_buf, 320), false));
        }
        assert(mon.stalled_aaudio());

        // Varying genuine audio becomes healthy on exact 5th chunk and resets frozen/zero streaks.
        int16_t live[320];
        bool triggered_healthy = false;
        for (int step = 0; step < 6; ++step) {
            for (int i = 0; i < 320; ++i) live[i] = static_cast<int16_t>(((i + step * 7) * 29) % 500 - 250);
            if (mon.feed(inspect_capture_chunk(live, 320), false)) {
                triggered_healthy = true;
                assert(step == CaptureSignalMonitor::kHealthyThreshold - 1);
            }
        }
        assert(triggered_healthy);
        assert(!mon.stalled_aaudio());
        assert(!mon.dead_raw_alsa());

        // +-1 LSB idle quantization noise (typical dead pcmC0D0c ADC) caught for raw ALSA
        mon.reset();
        int16_t lsb[1024];
        for (int step = 0; step < 150; ++step) {
            for (int i = 0; i < 1024; ++i) lsb[i] = static_cast<int16_t>(((i + step) & 1) ? 1 : -1);
            assert(!mon.feed(inspect_capture_chunk(lsb, 1024), false));
        }
        assert(mon.dead_raw_alsa());

        // Mic muted must NEVER flag stalled or dead audio
        assert(!mon.feed(inspect_capture_chunk(zeros, 320), true));
        assert(!mon.stalled_aaudio());
        assert(!mon.dead_raw_alsa());
    }

    {
        openstation::CaptureReadGuard reads;
        assert(reads.inspect(0, EINTR, 320) == EINTR);
        assert(reads.inspect(0, ENODEV, 320) == ENODEV);
        assert(reads.inspect(-EPIPE, 0, 320) == EPIPE);
        assert(reads.inspect(321, 0, 320) == EIO);
        for (int i = 0; i < 49; ++i) assert(reads.inspect(0, 0, 320) == 0);
        assert(reads.inspect(0, 0, 320) == EIO);
        assert(reads.can_restart() && reads.can_restart() && reads.can_restart());
        assert(!reads.can_restart());
        assert(reads.inspect(320, 0, 320) == 0);
        assert(reads.can_restart() && reads.empty_reads == 0);

        openstation::CaptureSignalMonitor mon;
        openstation::CaptureChunkStats live{32, -32, 32, 320, 0};
        for (int i = 0; i < 4; ++i) { ++live.hash; assert(!mon.feed(live, false)); }
        assert(!mon.feed({}, false));
        ++live.hash;
        assert(!mon.feed(live, false));
        assert(mon.consecutive_live_chunks == 1);
    }

    // Proc ALSA holder inspection helpers
    {
        using openstation::format_proc_holder_label;
        using openstation::is_pcm_capture_dev_path;
        using openstation::parse_proc_asound_owner_pid;
        const std::string running_status =
            "state: RUNNING\n"
            "owner_pid   : 4123\n"
            "trigger_time: 12.345\n";
        assert(parse_proc_asound_owner_pid(running_status) == 4123);
        assert(parse_proc_asound_owner_pid("closed\n") == -1);
        assert(parse_proc_asound_owner_pid("owner_pid : 0\n") == -1);

        assert(is_pcm_capture_dev_path("/dev/snd/pcmC0D1c", 0));
        assert(is_pcm_capture_dev_path("/dev/snd/pcmC0D0c", -1));
        assert(!is_pcm_capture_dev_path("/dev/snd/pcmC0D1p", 0));
        assert(!is_pcm_capture_dev_path("/dev/snd/pcmC1D1c", 0));
        assert(!is_pcm_capture_dev_path("/dev/snd/controlC0", 0));

        const std::string hal_cmdline =
            std::string("/vendor/bin/hw/android.hardware.audio@2.0-service") + '\0' + "-f";
        assert(format_proc_holder_label("audio.service", hal_cmdline, 552) ==
               "android.hardware.audio@2.0-service (pid 552)");
        assert(format_proc_holder_label("audioserver\n", "", 918) == "audioserver (pid 918)");
        assert(format_proc_holder_label("", "", 0) == "unknown");
    }
    return 0;
}
