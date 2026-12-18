package stream

import (
	"context"
	"os"
	"path/filepath"
	"testing"
	"time"

	"woscap/internal/protocol"
)

func TestConcurrentReplacementAndStartupFailure(t *testing.T) {
	dir := t.TempDir()
	c := &controller{dir: dir, assets: dir, gpuResult: map[string]string{}, peers: map[string]protocol.Peer{"one": {}, "two": {}, "three": {}}}
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	defer c.stopWorker(context.Background(), "", nil)
	path := filepath.Join(dir, "woscap-worker")
	script := "#!/bin/sh\ncat >/dev/null\nprintf '\\000\\000\\000\\012{\"port\":1}'\nexec sleep 60\n"
	if err := os.WriteFile(path, []byte(script), 0700); err != nil {
		t.Fatal(err)
	}
	req := protocol.Request{Op: "start-capture", Codec: "h264-gpu-60", Quality: 80, Bitrate: 20, Session: make([]byte, 16)}
	if err := os.WriteFile(filepath.Join(dir, "gpu-shared"), []byte(script), 0700); err != nil {
		t.Fatal(err)
	}
	results := make(chan error, 2)
	for _, who := range []string{"one", "two"} {
		go func() {
			_, err := c.replaceStream(ctx, who, req, nil)
			results <- err
		}()
	}
	for range 2 {
		if err := <-results; err != nil {
			t.Fatal(err)
		}
	}
	if err := os.WriteFile(path, []byte("#!/bin/sh\nexit 1\n"), 0700); err != nil {
		t.Fatal(err)
	}
	if _, err := c.replaceStream(ctx, "three", req, nil); err == nil {
		t.Fatal("expected startup failure")
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.worker != nil || c.workerOwner != "" || c.workerSession != nil || c.workerDone != nil {
		t.Fatal("failed replacement left worker state")
	}
}
