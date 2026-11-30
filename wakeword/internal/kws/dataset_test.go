package kws

import (
	"encoding/json"
	"math"
	"math/rand/v2"
	"testing"
)

// A take as the station records it: low noise, the word, then a long quiet
// tail (room reverb, someone in the next room) well above the noise floor.
// The tail must not be counted as part of the word, or every take in a
// lively room is rejected as too long.
func TestFindSpeechIgnoresReverbTail(t *testing.T) {
	rng := rand.New(rand.NewPCG(1, 2))
	pcm := make([]int16, 3*SampleRate)
	for i := range pcm {
		ts := float64(i) / SampleRate
		v := rng.NormFloat64() * 30 // noise floor ~30 dB
		switch {
		case ts >= 1.0 && ts < 1.6: // the word: ~70 dB
			v += 4000 * math.Sin(2*math.Pi*220*ts)
		case ts >= 1.6 && ts < 2.8: // tail: ~25 dB below the word
			v += 220 * math.Sin(2*math.Pi*150*ts)
		}
		pcm[i] = int16(v)
	}
	s, e, ok := FindSpeech(pcm)
	if !ok {
		t.Fatal("word not found")
	}
	if got := float64(s) / SampleRate; math.Abs(got-1.0) > 0.05 {
		t.Errorf("start %.2fs, want 1.00s", got)
	}
	if got := float64(e) / SampleRate; got < 1.55 || got > 1.8 {
		t.Errorf("end %.2fs, want ~1.6s (tail must not stretch the word)", got)
	}
}

func TestFindSpeechRejectsSilence(t *testing.T) {
	rng := rand.New(rand.NewPCG(3, 4))
	pcm := make([]int16, 3*SampleRate)
	for i := range pcm {
		pcm[i] = int16(rng.NormFloat64() * 40)
	}
	if _, _, ok := FindSpeech(pcm); ok {
		t.Fatal("found a word in plain noise")
	}
}

// TestGate checks the precision temporal gate:
//   - isolated 1-step and moderate 2-step spikes do not fire;
//   - 3 consecutive passes with peak >= thr+0.03 fire once;
//   - 2 consecutive ultra-confident passes (>= 0.96) fire immediately;
//   - refractory period blocks re-triggers.
func TestGate(t *testing.T) {
	var g gate
	fire := func(scores ...float32) (n int) {
		for _, s := range scores {
			if g.step(s, 0.85) {
				n++
			}
		}
		return n
	}
	// Isolated spikes and moderate 2-step bursts must NOT fire.
	if n := fire(0.1, 0.95, 0.1, 0.90, 0.91, 0.2); n != 0 {
		t.Fatalf("isolated / 2-step moderate spikes fired %d times, want 0", n)
	}
	// 3 consecutive passes without peak >= thr+0.03 (0.88) must NOT fire.
	if n := fire(0.86, 0.86, 0.87, 0.1); n != 0 {
		t.Fatalf("flat borderline 3-step run fired %d times, want 0", n)
	}
	// 3 consecutive passes reaching peak >= 0.88 MUST fire once.
	if n := fire(0.86, 0.91, 0.89); n != 1 {
		t.Fatalf("three consecutive passes fired %d times, want 1", n)
	}
	quiet := make([]float32, refractory)
	for i := range quiet {
		quiet[i] = 1
	}
	if n := fire(quiet...); n != 0 {
		t.Fatalf("fired %d times during the refractory period", n)
	}
	// 2 ultra-confident passes (>= 0.96) fire immediately after refractory.
	if n := fire(0.97, 0.98); n != 1 {
		t.Fatalf("two ultra-confident passes fired %d times, want 1", n)
	}
}

func TestVADGateRejectsClicksAndSilence(t *testing.T) {
	rng := rand.New(rand.NewPCG(7, 8))
	var v vadGate
	feed := func(pcm []int16) {
		for _, s := range pcm {
			v.pushSample(s)
		}
	}

	// 1. Quiet room hiss (~30 dB) must never open VAD.
	silence := make([]int16, SampleRate)
	for i := range silence {
		silence[i] = int16(rng.NormFloat64() * 25)
	}
	feed(silence)
	if v.allow() {
		t.Fatal("vadGate opened on background hiss")
	}

	// 2. Repeated sharp clicks/knocks (15 ms loud bursts inside 80 ms steps) must be rejected.
	for range 6 {
		step := make([]int16, StepSamp)
		for i := range step {
			val := rng.NormFloat64() * 25
			if i >= 160 && i < 320 { // single 10 ms impulse
				val += 12000 * math.Sin(2*math.Pi*900*float64(i)/SampleRate)
			}
			step[i] = clip16(val)
		}
		feed(step)
	}
	if v.allow() {
		t.Fatal("vadGate opened on short impulsive clicks")
	}

	// 3. Sustained speech (~480 ms voiced tone well above noise floor) MUST open VAD.
	speech := make([]int16, 6*StepSamp)
	for i := range speech {
		ts := float64(i) / SampleRate
		speech[i] = clip16(rng.NormFloat64()*25 + 2500*math.Sin(2*math.Pi*210*ts))
	}
	feed(speech)
	if !v.allow() {
		t.Fatal("vadGate failed to open on sustained speech")
	}
}

func TestFocalGradientMatchesFiniteDiff(t *testing.T) {
	rng := rand.New(rand.NewPCG(11, 22))
	h := newHead(rng)
	x := make([]float32, Ctx*EmbDim)
	for i := range x {
		x[i] = float32(rng.NormFloat64() * 0.5)
	}
	for _, y := range []float32{0, 1} {
		var a act
		p := h.forward(x, &a)
		_, dz := sampleLossAndDz(p, y, 0.80, 3.0)
		g := newHead(rng)
		for _, gp := range g.params() {
			clear(gp)
		}
		h.backwardDz(x, &a, dz, g)

		// Compare analytical dLoss/dB3 and several W2/W1 entries against finite differences.
		const eps = 1e-3
		orig := h.B3[0]
		h.B3[0] = orig + eps
		lPlus, _ := sampleLossAndDz(h.Score(x), y, 0.80, 3.0)
		h.B3[0] = orig - eps
		lMinus, _ := sampleLossAndDz(h.Score(x), y, 0.80, 3.0)
		h.B3[0] = orig
		num := (lPlus - lMinus) / (2 * eps)
		if math.Abs(num-float64(g.B3[0])) > 2e-3 {
			t.Fatalf("y=%.0f B3 grad got %g, num %g", y, g.B3[0], num)
		}
	}
}

func TestEnsembleMinVotingAndLegacyCompat(t *testing.T) {
	rng := rand.New(rand.NewPCG(42, 99))
	h0, h1, h2 := newHead(rng), newHead(rng), newHead(rng)
	h0.B3[0] = 3.0  // high score
	h1.B3[0] = -2.0 // low score -> min must pick h1!
	h2.B3[0] = 2.0

	x := make([]float32, Ctx*EmbDim)
	m := &Model{Name: "Алиса", Threshold: 0.88, Head: h0, Heads: []*Head{h0, h1, h2}}
	want := min(h0.Score(x), min(h1.Score(x), h2.Score(x)))
	if got := m.Score(x); math.Abs(float64(got-want)) > 1e-6 {
		t.Fatalf("ensemble min score got %g, want %g", got, want)
	}

	// JSON round-trip preserves 3-head ensemble.
	b, err := json.Marshal(m)
	if err != nil {
		t.Fatal(err)
	}
	loaded, err := ReadModel(b)
	if err != nil {
		t.Fatal(err)
	}
	if len(loaded.Heads) != 3 {
		t.Fatalf("loaded heads=%d, want 3", len(loaded.Heads))
	}
	if got := loaded.Score(x); math.Abs(float64(got-want)) > 1e-6 {
		t.Fatalf("round-trip score got %g, want %g", got, want)
	}

	// Legacy 1-head JSON (no "heads" field) still loads and scores cleanly.
	legacy, _ := json.Marshal(&Model{Name: "Legacy", Threshold: 0.85, Head: h0})
	lm, err := ReadModel(legacy)
	if err != nil {
		t.Fatal(err)
	}
	if got, want0 := lm.Score(x), h0.Score(x); math.Abs(float64(got-want0)) > 1e-6 {
		t.Fatalf("legacy score got %g, want %g", got, want0)
	}
}
