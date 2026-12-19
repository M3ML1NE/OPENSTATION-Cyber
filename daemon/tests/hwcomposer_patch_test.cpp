#include "hw/hwcomposer_patch.hpp"

#include <cassert>
#include <cstdio>
#include <vector>

using namespace openstation::hw;

int main() {
    // 1. Stock 332848-byte binary with exact SHA-256 + old branch opcode gets patched cleanly.
    std::vector<uint8_t> buf(kHwc64ExpectedSize, 0xAA);
    for (size_t i = 0; i < 4; ++i) buf[kHwc64PatchOffset + i] = kHwc64OldInsn[i];

    assert(apply_hwcomposer_video_scaling_patch(buf, kHwc64StockSha256) == HwcPatchStatus::PatchedOk);
    assert(buf[kHwc64PatchOffset + 0] == 0xC0);
    assert(buf[kHwc64PatchOffset + 1] == 0x08);
    assert(buf[kHwc64PatchOffset + 2] == 0x00);
    assert(buf[kHwc64PatchOffset + 3] == 0x35);
    assert(buf[kHwc64PatchOffset - 1] == 0xAA);
    assert(buf[kHwc64PatchOffset + 4] == 0xAA);

    // 2. Re-checking an already-patched binary reports AlreadyPatched without touching bytes.
    assert(apply_hwcomposer_video_scaling_patch(buf, kHwc64PatchedSha256) == HwcPatchStatus::AlreadyPatched);

    // 3. Mismatched opcode at 0x1c2f8 or mismatched SHA-256 or size is rejected without mutation.
    std::vector<uint8_t> bad_op = buf;
    bad_op[kHwc64PatchOffset] = 0x11;
    assert(apply_hwcomposer_video_scaling_patch(bad_op, kHwc64StockSha256) == HwcPatchStatus::UnsupportedBinary);
    assert(bad_op[kHwc64PatchOffset] == 0x11);

    std::vector<uint8_t> bad_sha(kHwc64ExpectedSize, 0xBB);
    for (size_t i = 0; i < 4; ++i) bad_sha[kHwc64PatchOffset + i] = kHwc64OldInsn[i];
    assert(apply_hwcomposer_video_scaling_patch(bad_sha, "0000") == HwcPatchStatus::UnsupportedBinary);
    assert(bad_sha[kHwc64PatchOffset] == 0x40);

    std::vector<uint8_t> bad_sz(1024, 0);
    assert(apply_hwcomposer_video_scaling_patch(bad_sz, kHwc64StockSha256) == HwcPatchStatus::UnsupportedBinary);

    // 4. HWC restart policy respects active OTA shutdown window.
    assert(should_restart_hwcomposer_after_patch(true, false) == true);
    assert(should_restart_hwcomposer_after_patch(true, true) == false);
    assert(should_restart_hwcomposer_after_patch(false, false) == false);

    printf("HWC_PATCH_TESTS_OK\n");
    return 0;
}
