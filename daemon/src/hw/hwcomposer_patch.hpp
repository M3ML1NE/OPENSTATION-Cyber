#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace openstation::hw {

// Targeted 2-byte fix for stock Amlogic 64-bit HWC (`yandexstation_2` Android 9):
// HwDisplayManager::loadPlanes() queries ioctl 0x451e on /dev/graphics/fb0..fb5.
// OpenStation's ring framebuffer /dev/graphics/fb4 returns ENOTTY (-25), causing
// stock HWC (cbnz w0, 0x1e6a0 at 0x1c2f8) to abort with -EINVAL before opening
// /dev/amvideo (LegacyVideoPlane). Redirecting the branch to 0x1e410 finishes the
// fb probe loop and initializes LegacyVideoPlane so hardware video scaling works
// across VLC, MX Player, Kinopoisk, and SurfaceView players.
constexpr const char* kHwc64Path = "/vendor/lib64/hw/hwcomposer.amlogic.so";
constexpr const char* kHwc64BackupPath = "/data/local/openstation/backup/hwcomposer.amlogic.so";
constexpr const char* kHwc64PatchedStagingPath = "/data/local/openstation/hwcomposer.amlogic.patched.so";
constexpr size_t kHwc64ExpectedSize = 332848;
constexpr size_t kHwc64PatchOffset = 0x1C2F8;

constexpr const char* kHwc64StockSha256 =
    "edab7038f9414c086ed84ec5351ea1eef808dfa9b20dac164bb49a5a416b931c";
constexpr const char* kHwc64PatchedSha256 =
    "959da6c669210a7241824f464f277898c80617a48561ddf7fe8ba6cbd970984e";

constexpr std::array<uint8_t, 4> kHwc64OldInsn = {0x40, 0x1D, 0x00, 0x35}; // cbnz w0, 0x1e6a0
constexpr std::array<uint8_t, 4> kHwc64NewInsn = {0xC0, 0x08, 0x00, 0x35}; // cbnz w0, 0x1e410

enum class HwcPatchStatus {
    AlreadyPatched,
    PatchedOk,
    UnsupportedBinary,
};

inline bool match_bytes_at(const std::vector<uint8_t>& data,
                           size_t offset,
                           const std::array<uint8_t, 4>& expected) {
    if (offset + expected.size() > data.size()) return false;
    for (size_t i = 0; i < expected.size(); ++i) {
        if (data[offset + i] != expected[i]) return false;
    }
    return true;
}

inline HwcPatchStatus apply_hwcomposer_video_scaling_patch(std::vector<uint8_t>& data,
                                                             const std::string& current_sha256_lower) {
    if (data.size() != kHwc64ExpectedSize) {
        return HwcPatchStatus::UnsupportedBinary;
    }
    if (current_sha256_lower == kHwc64PatchedSha256 &&
        match_bytes_at(data, kHwc64PatchOffset, kHwc64NewInsn)) {
        return HwcPatchStatus::AlreadyPatched;
    }
    if (current_sha256_lower != kHwc64StockSha256 ||
        !match_bytes_at(data, kHwc64PatchOffset, kHwc64OldInsn)) {
        return HwcPatchStatus::UnsupportedBinary;
    }
    for (size_t i = 0; i < kHwc64NewInsn.size(); ++i) {
        data[kHwc64PatchOffset + i] = kHwc64NewInsn[i];
    }
    return HwcPatchStatus::PatchedOk;
}

inline bool should_restart_hwcomposer_after_patch(bool patch_applied_now, bool ota_busy) {
    // During ota_apply.sh we are seconds away from /system/bin/reboot, so skip restarting
    // SurfaceFlinger mid-update; on normal boot/deploy restart vendor.hwcomposer-2-2 immediately.
    return patch_applied_now && !ota_busy;
}

} // namespace openstation::hw
