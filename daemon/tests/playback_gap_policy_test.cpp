#include "hw/playback_gap_policy.hpp"

#include <cassert>

int main() {
    using namespace openstation;

    PlaybackKeepaliveTracker tracker;
    // Phase 1: drains 200 ms tail before signaling playback finished
    for (int ms = 20; ms <= 200; ms += 20) {
        assert(tracker.on_empty_step(20) == PlaybackGapAction::DrainTail);
        assert(!tracker.consume_tail_done_edge());
    }

    // Phase 2: marks tail finished once and holds stream warm through 600 ms
    assert(tracker.on_empty_step(20) == PlaybackGapAction::WarmIdle);
    assert(tracker.consume_tail_done_edge());
    assert(!tracker.consume_tail_done_edge());
    for (int ms = 240; ms <= 600; ms += 20) {
        assert(tracker.on_empty_step(20) == PlaybackGapAction::WarmIdle);
        assert(!tracker.consume_tail_done_edge());
    }

    // Phase 3: closes stream only after full warm window expires
    assert(tracker.on_empty_step(20) == PlaybackGapAction::CloseStream);

    // Arrival of another TTS chunk resets drain + warm keepalive state cleanly
    tracker.on_real_audio();
    assert(tracker.empty_ms == 0);
    assert(!tracker.tail_reported_done);
    assert(tracker.on_empty_step(20) == PlaybackGapAction::DrainTail);
    return 0;
}
