package main

import (
	"context"
	"errors"
	"sync/atomic"
	"testing"
	"time"
)

func TestSlowDownloadIsCancelled(t *testing.T) {
	var n atomic.Int64
	ctx, cancel := context.WithCancelCause(context.Background())
	defer cancel(nil)
	stop := watchThroughput(ctx, cancel, n.Load, 100*time.Millisecond, 10*time.Millisecond, 1000)
	defer stop()
	n.Add(10) // a trickle, far below 1000 bytes per window
	select {
	case <-ctx.Done():
		if !errors.Is(context.Cause(ctx), errSlowDownload) {
			t.Fatalf("cause = %v", context.Cause(ctx))
		}
	case <-time.After(2 * time.Second):
		t.Fatal("a stalled download was not cancelled")
	}
}

func TestFastDownloadKeepsGoing(t *testing.T) {
	var n atomic.Int64
	ctx, cancel := context.WithCancelCause(context.Background())
	defer cancel(nil)
	stop := watchThroughput(ctx, cancel, n.Load, 100*time.Millisecond, 10*time.Millisecond, 1000)
	deadline := time.Now().Add(500 * time.Millisecond)
	for time.Now().Before(deadline) {
		n.Add(100) // ~10 KB per 100 ms window
		time.Sleep(time.Millisecond)
	}
	stop()
	if ctx.Err() != nil {
		t.Fatalf("a fast download was cancelled: %v", context.Cause(ctx))
	}
}

func TestRankKeepsSingleRegistry(t *testing.T) {
	only := []release{{Version: "2026.12.1", Source: registries[0]}}
	if got := rank(context.Background(), nil, only); len(got) != 1 || got[0].Source != registries[0] {
		t.Fatalf("got %v", got)
	}
}
