package main

import (
	"context"
	"errors"
	"net"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"
)

const sampleIndex = "Package: libtalloc\n" +
	"Version: 2.6.1\n" +
	"Filename: pool/main/libt/libtalloc/libtalloc_2.6.1_aarch64.deb\n" +
	"SHA256: 1111111111111111111111111111111111111111111111111111111111111111\n" +
	"\n" +
	"Package: proot\n" +
	"Version: 5.1.107.105\n" +
	"Filename: pool/main/p/proot/proot_5.1.107.105_aarch64.deb\n" +
	"SHA256: AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n" +
	"\n" +
	"Package: evil\n" +
	"Filename: ../../etc/passwd\n" +
	"SHA256: 2222222222222222222222222222222222222222222222222222222222222222\n"

func TestFindPackageFromIndex(t *testing.T) {
	path, sum, err := findPackage([]byte(sampleIndex), "proot")
	if err != nil || path != "pool/main/p/proot/proot_5.1.107.105_aarch64.deb" ||
		sum != strings.Repeat("a", 64) {
		t.Fatalf("got %q %q %v", path, sum, err)
	}
	if _, _, err := findPackage([]byte(sampleIndex), "libandroid-shmem"); err == nil {
		t.Fatal("missing package must fail")
	}
	if _, _, err := findPackage([]byte(sampleIndex), "evil"); err == nil {
		t.Fatal("paths outside pool/ must be rejected")
	}
	crlf := strings.ReplaceAll(sampleIndex, "\n", "\r\n")
	if path, _, err := findPackage([]byte(crlf), "libtalloc"); err != nil || !strings.HasSuffix(path, "_2.6.1_aarch64.deb") {
		t.Fatalf("CRLF index: %q %v", path, err)
	}
}

func TestLibraryRulesSurviveVersionBumps(t *testing.T) {
	var talloc packageSpec
	for _, pkg := range bootstrap {
		if pkg.name == "libtalloc" {
			talloc = pkg
		}
	}
	for _, name := range []string{"lib/libtalloc.so.2.5.0", "lib/libtalloc.so.2.6.1"} {
		if dest, ok := selectFile(talloc, name); !ok || dest != "libtalloc.so.2" {
			t.Fatalf("%s: %q %v", name, dest, ok)
		}
	}
	for _, name := range []string{"lib/libtalloc.so", "lib/libtalloc.so.2", "include/talloc.h"} {
		if _, ok := selectFile(talloc, name); ok {
			t.Fatalf("%s must not be selected", name)
		}
	}
}

func TestOnlyMissingPackagesFallBack(t *testing.T) {
	if !isNotFound(&httpStatusError{"packages.termux.dev", http.StatusNotFound}) ||
		!isNotFound(&httpStatusError{"packages.termux.dev", http.StatusGone}) {
		t.Fatal("404/410 must fall back to the index")
	}
	if isNotFound(&httpStatusError{"packages.termux.dev", http.StatusInternalServerError}) ||
		isNotFound(errors.New("checksum mismatch: proot.deb")) {
		t.Fatal("server errors and checksum mismatches must not fall back")
	}
}

func TestStalledDownloadTimesOut(t *testing.T) {
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(http.StatusOK)
		w.(http.Flusher).Flush()
		<-r.Context().Done() // never send the body
	}))
	defer server.Close()
	transport := &http.Transport{DialContext: func(ctx context.Context, network, address string) (net.Conn, error) {
		conn, err := (&net.Dialer{}).DialContext(ctx, network, address)
		if err != nil {
			return nil, err
		}
		return &idleConn{Conn: conn, idle: 200 * time.Millisecond}, nil
	}}
	start := time.Now()
	_, err := fetch(context.Background(), &http.Client{Transport: transport}, server.URL)
	if err == nil || time.Since(start) > 5*time.Second {
		t.Fatalf("stalled body must fail quickly, got %v after %v", err, time.Since(start))
	}
}
