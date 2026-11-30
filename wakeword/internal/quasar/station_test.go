package quasar

import "testing"

func TestStationName(t *testing.T) {
	if got := StationName(""); got != "Station Max" {
		t.Fatalf("got %q, want Station Max", got)
	}
}
