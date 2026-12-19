package main

import (
	"archive/tar"
	"bytes"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"testing"

	"github.com/ulikunitz/xz"
)

func TestDebDataGNUArchiveMember(t *testing.T) {
	var payload bytes.Buffer
	w, err := xz.NewWriter(&payload)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := w.Write([]byte("bootstrap")); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	var archive bytes.Buffer
	archive.WriteString("!<arch>\n")
	fmt.Fprintf(&archive, "%-16s%-12d%-6d%-6d%-8d%-10d`\n", "data.tar.xz/", 0, 0, 0, 644, payload.Len())
	archive.Write(payload.Bytes())
	if payload.Len()%2 != 0 {
		archive.WriteByte('\n')
	}
	reader, err := debData(archive.Bytes())
	if err != nil {
		t.Fatal(err)
	}
	data, err := io.ReadAll(reader)
	if err != nil || string(data) != "bootstrap" {
		t.Fatalf("got %q, %v", data, err)
	}
}

func makeTar(t *testing.T, headers ...tar.Header) *bytes.Buffer {
	t.Helper()
	var body bytes.Buffer
	w := tar.NewWriter(&body)
	for _, h := range headers {
		if err := w.WriteHeader(&h); err != nil {
			t.Fatal(err)
		}
		if h.Size != 0 {
			if _, err := w.Write(bytes.Repeat([]byte("x"), int(h.Size))); err != nil {
				t.Fatal(err)
			}
		}
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	return &body
}

func TestExtractRootPreservesLinks(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("symlinks need extra privileges on Windows; the installer runs on Android")
	}
	path := filepath.Join(t.TempDir(), "root")
	archive := makeTar(t,
		tar.Header{Name: "bin/alias", Typeflag: tar.TypeLink, Linkname: "bin/alias2"},
		tar.Header{Name: "bin/alias2", Typeflag: tar.TypeLink, Linkname: "bin/program"},
		tar.Header{Name: "bin/program", Typeflag: tar.TypeReg, Mode: 0o755, Size: 1},
		tar.Header{Name: "bin/program-link", Typeflag: tar.TypeSymlink, Linkname: "/bin/program"},
	)
	if err := extractRoot(archive, path); err != nil {
		t.Fatal(err)
	}
	program, err := os.Stat(filepath.Join(path, "bin/program"))
	if err != nil || program.Mode().Perm()&0o100 == 0 {
		t.Fatalf("executable missing: %v", err)
	}
	alias, err := os.Stat(filepath.Join(path, "bin/alias"))
	if err != nil || !os.SameFile(program, alias) {
		t.Fatalf("hard link missing: %v", err)
	}
	link, err := os.Readlink(filepath.Join(path, "bin/program-link"))
	if err != nil || link != "/bin/program" {
		t.Fatalf("symlink not preserved: %q, %v", link, err)
	}
}

func TestExtractRootRejectsSymlinkEscape(t *testing.T) {
	parent := t.TempDir()
	target := filepath.Join(parent, "outside")
	if err := os.Mkdir(target, 0o700); err != nil {
		t.Fatal(err)
	}
	archive := makeTar(t,
		tar.Header{Name: "escape", Typeflag: tar.TypeSymlink, Linkname: target},
		tar.Header{Name: "escape/file", Typeflag: tar.TypeReg, Mode: 0o600, Size: 1},
	)
	if err := extractRoot(archive, filepath.Join(parent, "root")); err == nil {
		t.Fatal("extraction through escaping symlink succeeded")
	}
	files, err := os.ReadDir(target)
	if err != nil || len(files) != 0 {
		t.Fatalf("wrote outside extraction directory: %v, %v", files, err)
	}
}
