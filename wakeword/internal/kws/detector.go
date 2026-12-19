package kws

import (
	"math"
	"sort"
)

// Consecutive windows (80 ms each) normally required above threshold for a
// detection. Requiring 3 consecutive steps (240 ms) plus a peak margin cuts
// isolated speech/TV spikes dramatically at the cost of 80 ms latency, while
// two ultra-confident (>= 0.96) steps still trigger without extra delay.
const Consecutive = 3

// gate turns per-window scores into detections:
//   - Consecutive (3) passes >= thr with run peak >= min(0.99, thr+0.03), OR
//   - 2 consecutive ultra-confident passes >= min(0.99, max(thr+0.08, 0.96)),
//
// followed by a refractory period.
type gate struct {
	run, ultraRun, quiet int
	peak                 float32
}

func (g *gate) resetRun() {
	g.run = 0
	g.ultraRun = 0
	g.peak = 0
}

func (g *gate) step(score, thr float32) bool {
	if g.quiet > 0 {
		g.quiet--
		g.resetRun()
		return false
	}
	if score < thr {
		g.resetRun()
		return false
	}
	g.run++
	if score > g.peak {
		g.peak = score
	}
	ultraThr := min(float32(0.99), max(thr+0.08, 0.96))
	if score >= ultraThr {
		g.ultraRun++
	} else {
		g.ultraRun = 0
	}
	peakReq := min(float32(0.99), thr+0.03)
	if (g.run < Consecutive || g.peak < peakReq) && g.ultraRun < 2 {
		return false
	}
	g.resetRun()
	g.quiet = refractory
	return true
}

const (
	vadSubFrames = 8  // eight 10 ms sub-frames (160 samples) per 80 ms StepSamp
	vadHistSteps = 14 // 1.12 s lookback covering a full spoken wake word
)

type vadStep struct {
	voiced bool
	snr    float64
	peak   float64
}

// vadGate tracks the room's adaptive noise floor and rejects non-speech
// triggers: digital silence/hiss, low-SNR background murmur, and short
// impulsive transients (clicks, claps, door latches, cutlery clinks).
type vadGate struct {
	buf     [StepSamp]int16
	fill    int
	init    bool
	floorDB float64
	hist    [vadHistSteps]vadStep
	histPos int
	histCnt int
}

func (v *vadGate) pushSample(s int16) {
	v.buf[v.fill] = s
	v.fill++
	if v.fill < StepSamp {
		return
	}
	v.fill = 0
	v.evalStep()
}

func (v *vadGate) evalStep() {
	const subLen = StepSamp / vadSubFrames // 160 samples = 10 ms
	var db [vadSubFrames]float64
	var sorted [vadSubFrames]float64
	stepPeak := -100.0
	for f := range vadSubFrames {
		var e float64
		seg := v.buf[f*subLen : (f+1)*subLen]
		for _, s := range seg {
			fv := float64(s)
			e += fv * fv
		}
		d := 10 * math.Log10(e/subLen+1)
		db[f] = d
		sorted[f] = d
		if d > stepPeak {
			stepPeak = d
		}
	}
	sort.Float64s(sorted[:])
	stepFloor := sorted[1]                   // 25th percentile
	stepMed := 0.5 * (sorted[3] + sorted[4]) // median 10 ms energy
	if !v.init {
		v.floorDB = math.Max(18, math.Min(65, stepFloor))
		v.init = true
	} else if stepMed <= v.floorDB+3.0 {
		// Quiet / ambient step: adapt noise floor quickly.
		v.floorDB = 0.85*v.floorDB + 0.15*stepFloor
	} else {
		// Loud step (speech/music): creep upward very slowly so sustained speech
		// never masks the wake word's own SNR.
		v.floorDB = math.Min(v.floorDB+0.04, 0.992*v.floorDB+0.008*stepFloor)
	}
	v.floorDB = math.Max(18, math.Min(65, v.floorDB))

	subThr := math.Max(34.0, v.floorDB+6.0)
	activeSub := 0
	for _, d := range db {
		if d >= subThr {
			activeSub++
		}
	}
	// Impulsive click/pop: high peak concentrated into <= 20 ms while median
	// of the 80 ms window stays > 15 dB lower.
	isClick := activeSub <= 2 && (stepPeak-stepMed) > 15.0
	voiced := !isClick && activeSub >= 3 && stepPeak >= math.Max(36.0, v.floorDB+7.5)

	v.hist[v.histPos] = vadStep{
		voiced: voiced,
		snr:    stepPeak - v.floorDB,
		peak:   stepPeak,
	}
	v.histPos = (v.histPos + 1) % vadHistSteps
	if v.histCnt < vadHistSteps {
		v.histCnt++
	}
}

// allow reports whether the last ~1.1 s contained real speech-like energy
// (>= 240 ms voiced, SNR >= 8.5 dB, absolute peak >= 38 dB ~ RMS 80).
func (v *vadGate) allow() bool {
	voicedCnt := 0
	maxSNR := 0.0
	maxPeak := 0.0
	for i := range v.histCnt {
		st := v.hist[i]
		if st.voiced {
			voicedCnt++
		}
		if st.snr > maxSNR {
			maxSNR = st.snr
		}
		if st.peak > maxPeak {
			maxPeak = st.peak
		}
	}
	return voicedCnt >= 3 && maxSNR >= 8.5 && maxPeak >= 38.0
}

// Detector scores every new embedding against a set of word models.
type Detector struct {
	feat   *Features
	vad    vadGate
	models []*Model
	sens   []float32 // per-model threshold offset (negative = more sensitive)
	ring   []float32 // last Ctx embeddings, oldest first
	have   int
	gates  []gate
	veto   []HitVeto
	// Scores holds the latest score of each model (for the UI meter).
	Scores []float32
}

// SetVeto attaches per-model enrollment/false prototypes. Index matches models.
func (d *Detector) SetVeto(v []HitVeto) {
	d.veto = v
}

func NewDetector(models []*Model, sensitivity []float32) (*Detector, error) {
	f, err := NewFeatures()
	if err != nil {
		return nil, err
	}
	sens := make([]float32, len(models))
	copy(sens, sensitivity)
	return &Detector{
		feat:   f,
		models: models,
		sens:   sens,
		ring:   make([]float32, Ctx*EmbDim),
		gates:  make([]gate, len(models)),
		Scores: make([]float32, len(models)),
	}, nil
}

// Push feeds audio; hit is called with the model index for each detection.
func (d *Detector) Push(pcm []int16, hit func(i int, score float32)) {
	// Feed sample-by-sample so vadGate steps stay 1-to-1 aligned with Features.
	var one [1]int16
	for _, sample := range pcm {
		d.vad.pushSample(sample)
		one[0] = sample
		d.feat.Push(one[:], func(e []float32) {
			copy(d.ring, d.ring[EmbDim:])
			copy(d.ring[(Ctx-1)*EmbDim:], e)
			if d.have < Ctx {
				d.have++
				return
			}
			speechOK := d.vad.allow()
			for i, m := range d.models {
				s := m.Score(d.ring)
				d.Scores[i] = s
				if !speechOK {
					d.gates[i].resetRun()
					continue
				}
				thr := min(float32(0.99), max(float32(0.05), m.Threshold+d.sens[i]))
				if d.gates[i].step(s, thr) && (i >= len(d.veto) || d.veto[i].Allow(d.ring)) {
					hit(i, s)
				}
			}
		})
	}
}
