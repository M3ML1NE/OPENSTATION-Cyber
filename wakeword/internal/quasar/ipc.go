// Package quasar adapts station-wakeword to OpenStation Max (openstationd):
// - AudioStream reads raw 16 kHz mono S16_LE PCM from openstationd's PCM tap (127.0.0.1:9851)
// - CallAlice triggers openstationd via HTTP POST http://127.0.0.1:8080/api/assistant/trigger
package quasar

import (
	"bytes"
	"context"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"net"
	"net/http"
	"os"
	"time"
)

// Ports returns OpenStation Max's local PCM tap port (9851) and HTTP API port
// (8080), honouring optional JSON overrides in cfgPath when present.
func Ports(cfgPath string) (audio, aliced int) {
	audio, aliced = 9851, 8080
	if cfgPath == "" {
		return audio, aliced
	}
	b, err := os.ReadFile(cfgPath)
	if err != nil {
		return audio, aliced
	}
	var cfg struct {
		Audio  struct{ Port int `json:"port"` } `json:"audio"`
		Aliced struct{ Port int `json:"port"` } `json:"aliced"`
	}
	if json.Unmarshal(b, &cfg) == nil {
		if cfg.Audio.Port > 0 {
			audio = cfg.Audio.Port
		}
		if cfg.Aliced.Port > 0 {
			aliced = cfg.Aliced.Port
		}
	}
	return audio, aliced
}

// AudioStream connects to openstationd's raw 16 kHz mono S16_LE PCM TCP tap
// and invokes fn with each chunk of samples.
func AudioStream(ctx context.Context, port int, channel string, fn func(pcm []int16)) error {
	var d net.Dialer
	conn, err := d.DialContext(ctx, "tcp", fmt.Sprintf("127.0.0.1:%d", port))
	if err != nil {
		return err
	}
	defer conn.Close()
	stop := context.AfterFunc(ctx, func() { conn.Close() })
	defer stop()

	raw := make([]byte, 2560) // 1280 samples = 80ms @ 16kHz
	pcm := make([]int16, 0, 1280)
	var carry byte
	hasCarry := false
	for {
		conn.SetReadDeadline(time.Now().Add(5 * time.Second))
		n, err := conn.Read(raw)
		if n > 0 {
			pcm = pcm[:0]
			i := 0
			if hasCarry {
				pcm = append(pcm, int16(binary.LittleEndian.Uint16([]byte{carry, raw[0]})))
				i = 1
				hasCarry = false
			}
			for ; i+1 < n; i += 2 {
				pcm = append(pcm, int16(binary.LittleEndian.Uint16(raw[i:i+2])))
			}
			if i < n {
				carry = raw[i]
				hasCarry = true
			}
			if len(pcm) > 0 {
				fn(pcm)
			}
		}
		if err != nil {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			return err
		}
	}
}

// AliceMethod values of AliceCapabilityMethod.method.
const (
	StartConversation = 2
	StopConversation  = 3
)

// CallAlice triggers or stops openstationd's assistant session over local HTTP.
func CallAlice(port, method int, word string) error {
	client := &http.Client{Timeout: 2 * time.Second}
	path := "/api/assistant/trigger"
	payload := struct {
		Reason string `json:"reason"`
	}{Reason: "wakeword"}
	if word != "" {
		payload.Reason = "wakeword:" + word
	}
	bodyBytes, _ := json.Marshal(payload)
	if method == StopConversation {
		path = "/api/assistant/stop"
		bodyBytes = []byte(`{}`)
	}
	url := fmt.Sprintf("http://127.0.0.1:%d%s", port, path)
	resp, err := client.Post(url, "application/json", bytes.NewReader(bodyBytes))
	if err != nil {
		return err
	}
	resp.Body.Close()
	return nil
}
