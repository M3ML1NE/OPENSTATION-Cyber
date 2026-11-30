package quasar

import (
	"context"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strconv"
	"testing"
)

func TestCallAliceHTTPTrigger(t *testing.T) {
	got := make(chan string, 1)
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		b, _ := io.ReadAll(r.Body)
		var req struct {
			Reason string `json:"reason"`
		}
		_ = json.Unmarshal(b, &req)
		got <- r.URL.Path + ":" + req.Reason
		w.WriteHeader(http.StatusOK)
	}))
	defer srv.Close()
	u, _ := url.Parse(srv.URL)
	port, _ := strconv.Atoi(u.Port())

	if err := CallAlice(port, StartConversation, "алиса"); err != nil {
		t.Fatal(err)
	}
	if g := <-got; g != "/api/assistant/trigger:wakeword:алиса" {
		t.Fatalf("got %q", g)
	}
}

func TestAudioStreamOddByteCarry(t *testing.T) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	go func() {
		c, err := ln.Accept()
		if err != nil {
			return
		}
		defer c.Close()
		// Two S16_LE samples: 1 (0x01, 0x00) and -2 (0xfe, 0xff) split at odd boundary.
		c.Write([]byte{0x01, 0x00, 0xfe})
		c.Write([]byte{0xff})
	}()
	var out []int16
	_ = AudioStream(context.Background(), ln.Addr().(*net.TCPAddr).Port, "vqe_0", func(pcm []int16) {
		out = append(out, pcm...)
	})
	if len(out) != 2 || out[0] != 1 || out[1] != -2 {
		t.Fatalf("got samples %v, want [1 -2]", out)
	}
}
