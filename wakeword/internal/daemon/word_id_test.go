package daemon

import "testing"

func TestWordIDAlexaCase(t *testing.T) {
	if wordID("Алекса") != "алекса" || wordID("АЛЕКСА") != "алекса" || wordID("алекса") != "алекса" {
		t.Fatalf("case fold: %q %q %q", wordID("Алекса"), wordID("АЛЕКСА"), wordID("алекса"))
	}
	if wordID("Алиса") == wordID("Алекса") {
		t.Fatal("Алиса must not share the Алекса id")
	}
}
