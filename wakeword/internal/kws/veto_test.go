package kws

import "testing"

func fill(v float32) []float32 {
	w := make([]float32, Ctx*EmbDim)
	for i := range w {
		w[i] = v
	}
	return w
}

// Station facts this locks in, without private audio:
//   - conversation must not wake
//   - a near-word that already scored 0.976–0.999 must not wake
//   - the enrolled word must wake, including once when a command follows
func TestConversationNearWordAndTrainedCommand(t *testing.T) {
	take := fill(1)
	near := fill(1)
	for i := 0; i < 64; i++ {
		near[i] = -1
	}
	talk := fill(0.05)
	for i := 0; i < len(talk); i += 3 {
		talk[i] = -0.4
	}
	veto := HitVeto{Pos: [][]float32{take}, Neg: [][]float32{near, talk}}

	var g gate
	fire := func(score float32, window []float32) bool {
		if !g.step(score, 0.84) {
			return false
		}
		return veto.Allow(window)
	}

	// Ordinary speech: scores stay under the enrolled threshold.
	for _, s := range []float32{0.10, 0.40, 0.70, 0.83} {
		if fire(s, talk) {
			t.Fatalf("conversation score %.2f woke", s)
		}
	}

	// Near-word: the head would accept (three 0.99 windows, the 14/36 case)
	// but the window matches a marked false, not the take.
	if fire(0.99, near) || fire(0.99, near) || fire(0.999, near) {
		t.Fatal("near-word / marked false woke")
	}

	// Enrolled word, then a command in the refractory window.
	g = gate{}
	n := 0
	if fire(1, take) {
		n++
	}
	if fire(1, take) {
		n++
	}
	if fire(1, take) {
		n++
	}
	if n != 1 {
		t.Fatalf("trained word fired %d times, want 1", n)
	}
	for range refractory {
		if fire(1, take) {
			t.Fatal("command tail woke again inside refractory")
		}
	}
}

func TestAbsentOrDisabledWordDoesNotReject(t *testing.T) {
	// No model, or the user turned the word off: nothing is armed, so an empty
	// veto must not reject a later score stream. That is not a mute.
	var g gate
	var veto HitVeto
	n := 0
	for _, s := range []float32{1, 1, 1} {
		if g.step(s, 0.84) && veto.Allow(fill(1)) {
			n++
		}
	}
	if n != 1 {
		t.Fatalf("absent/disabled word fired %d, want 1", n)
	}
}

func TestMarkedFalseStillPassesThresholdGate(t *testing.T) {
	// Documents why a higher threshold is not the fix: 0.999 still passes
	// the runtime gate at the 0.97 cap. The veto above is what rejects it.
	var g gate
	n := 0
	for range 3 {
		if g.step(0.999, 0.97) {
			n++
		}
	}
	if n != 1 {
		t.Fatalf("0.999 at threshold 0.97 fired %d, want 1 (veto must reject)", n)
	}
}
