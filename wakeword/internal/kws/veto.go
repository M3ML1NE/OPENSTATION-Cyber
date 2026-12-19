package kws

import "math"

// HitVeto is the enrolled-word check Sherpa does not have. A triggering
// window must be nearer an enrollment take than any marked false clip or
// ordinary-speech prototype. Threshold alone cannot do this: marked falses
// on the station still scored 0.976–0.999 against takes at 1.000.
type HitVeto struct {
	Pos [][]float32
	Neg [][]float32
}

func cosine(a, b []float32) float32 {
	if len(a) == 0 || len(a) != len(b) {
		return -1
	}
	var dot, na, nb float32
	for i := range a {
		dot += a[i] * b[i]
		na += a[i] * a[i]
		nb += b[i] * b[i]
	}
	if na == 0 || nb == 0 {
		return -1
	}
	return dot / float32(math.Sqrt(float64(na)*float64(nb)))
}

// Allow reports whether window is the enrolled word rather than conversation
// or a near-word already marked false. No negatives means nothing to reject.
func (v HitVeto) Allow(window []float32) bool {
	if len(v.Neg) == 0 {
		return true
	}
	bestN := float32(-2)
	for _, n := range v.Neg {
		if c := cosine(window, n); c > bestN {
			bestN = c
		}
	}
	if len(v.Pos) == 0 {
		return bestN < 0.92
	}
	bestP := float32(-2)
	for _, p := range v.Pos {
		if c := cosine(window, p); c > bestP {
			bestP = c
		}
	}
	return bestP > bestN
}

// TailWindow is the last full embedding window. False-clip rings fire there.
func TailWindow(pcm []int16) ([]float32, bool) {
	return windowAt(pcm, -1)
}

// WordWindow is the embedding covering the end of the spoken word in a take.
func WordWindow(pcm []int16) ([]float32, bool) {
	_, end, ok := FindSpeech(pcm)
	if !ok {
		return TailWindow(pcm)
	}
	return windowAt(pcm, end)
}

func windowAt(pcm []int16, sampleEnd int) ([]float32, bool) {
	f, err := NewFeatures()
	if err != nil || len(pcm) == 0 {
		return nil, false
	}
	st := Embed(f, pcm)
	if st.Len() < Ctx {
		return nil, false
	}
	idx := st.Len() - 1
	if sampleEnd >= 0 {
		best := idx
		bestDist := int(^uint(0) >> 1)
		for e := Ctx - 1; e < st.Len(); e++ {
			dist := EmbEnd(e) - sampleEnd
			if dist < 0 {
				dist = -dist
			}
			if dist < bestDist {
				bestDist = dist
				best = e
			}
		}
		idx = best
	}
	return append([]float32(nil), st.Window(idx)...), true
}

// SampleWindows returns every stride-th full window (ordinary-speech prototypes).
func SampleWindows(pcm []int16, stride int) [][]float32 {
	if stride < 1 {
		stride = 1
	}
	f, err := NewFeatures()
	if err != nil || len(pcm) == 0 {
		return nil
	}
	st := Embed(f, pcm)
	if st.Len() < Ctx {
		return nil
	}
	var out [][]float32
	for e := Ctx - 1; e < st.Len(); e += stride {
		out = append(out, append([]float32(nil), st.Window(e)...))
	}
	return out
}
