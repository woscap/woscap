package main

import (
	"bytes"
	"context"
	"io"
	"log"
	"os"
	"syscall"
	"time"
)

// The controller starts from the Homebrew boot hook, outside webOS's service
// manager. An app update through the webOS installer or Homebrew Channel
// replaces its file on disk but leaves the old process running, so the
// controller restarts itself into the replaced binary once no stream is
// active. The PID, state directory and pairings carry over.

const updateCheckInterval = 5 * time.Second

func (c *controller) restartWhenReplaced(ctx context.Context) {
	if buildRole != "control" {
		return
	}
	path, err := os.Executable()
	if err != nil {
		log.Print("Update check unavailable: ", err)
		return
	}
	running, err := os.Stat("/proc/self/exe")
	if err != nil {
		log.Print("Update check unavailable: ", err)
		return
	}
	ticker := time.NewTicker(updateCheckInterval)
	defer ticker.Stop()
	var pending os.FileInfo
	for {
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
		}
		current, err := os.Stat(path)
		if err != nil || os.SameFile(running, current) || !current.Mode().IsRegular() ||
			current.Mode().Perm()&0o100 == 0 {
			pending = nil
			continue
		}
		// The installer may still be writing: wait until the file is unchanged
		// for a full interval.
		if !unchanged(pending, current) {
			pending = current
			continue
		}
		if !isELF(path) {
			continue
		}
		c.streamMu.Lock()
		c.mu.Lock()
		if c.worker != nil || reportRunning() {
			c.mu.Unlock()
			c.streamMu.Unlock()
			continue
		}
		// Holding the lock keeps a stream from starting before the exec.
		log.Printf("The controller was updated. Restarting into %s.", path)
		err = syscall.Exec(path, os.Args, os.Environ())
		c.mu.Unlock()
		c.streamMu.Unlock()
		log.Print("Could not restart into the updated controller: ", err)
		running, pending = current, nil // Keep serving; do not retry this file.
	}
}

func unchanged(before, after os.FileInfo) bool {
	return before != nil && os.SameFile(before, after) && before.Size() == after.Size() &&
		before.ModTime().Equal(after.ModTime())
}

func isELF(path string) bool {
	file, err := os.Open(path)
	if err != nil {
		return false
	}
	defer file.Close()
	magic := make([]byte, 4)
	_, err = io.ReadFull(file, magic)
	return err == nil && bytes.Equal(magic, []byte("\x7fELF"))
}
