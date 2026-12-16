package stream

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestAutoCaptureSwitchesWithoutRestartingSender(t *testing.T) {
	dir := t.TempDir()
	t.Setenv("PATH", dir+":"+os.Getenv("PATH"))
	t.Setenv("CAPTURE_TEST_DIR", dir)
	write := func(name, content string) {
		t.Helper()
		if err := os.WriteFile(filepath.Join(dir, name), []byte(content), 0755); err != nil {
			t.Fatal(err)
		}
	}
	write("luna-send", `#!/bin/sh
case "$5" in
    */getForegroundAppInfo)
        printf '{"returnValue":true,"appId":"%s"}\n' "$(cat "$CAPTURE_TEST_DIR/foreground")"
        ;;
    */getAllInputStatus)
        printf '{"returnValue":true,"devices":[{"port":1,"hdmiSignalExist":true}]}\n'
        ;;
    */executeOneShot)
        file=$(printf '%s' "$6" | sed 's/.*"path":"\([^"]*\)".*/\1/')
        truncate -s 6220800 "$file"
        printf '{"returnValue":true}\n'
        ;;
    *) exit 2 ;;
esac
`)
	write("capture", `#!/bin/sh
printf '%s\n' "$1" >> "$CAPTURE_TEST_DIR/sources"
if [ "$1" = ui-framebuffer ] && [ -e "$CAPTURE_TEST_DIR/no-framebuffer" ]; then
    exit 4
fi
if [ "$1" = ui ]; then
    exec cat >/dev/null
fi
trap 'exit 0' TERM
while :; do sleep .05; done
`)
	write("foreground", "com.webos.app.hdmi1")
	ctx, cancel := context.WithTimeout(context.Background(), 8*time.Second)
	defer cancel()
	// The same sender stays live throughout both source transitions.
	sender := make(chan error)
	done := make(chan error, 1)
	go func() {
		done <- runCaptureSources(ctx, sender, "auto", filepath.Join(dir, "capture"), nil, dir)
	}()
	defer func() {
		cancel()
		if err := <-done; !errors.Is(err, context.Canceled) {
			t.Errorf("capture ended with %v", err)
		}
	}()
	waitForSources := func(want string) {
		t.Helper()
		tick := time.NewTicker(25 * time.Millisecond)
		defer tick.Stop()
		for {
			got, _ := os.ReadFile(filepath.Join(dir, "sources"))
			if strings.TrimSpace(string(got)) == want {
				return
			}
			select {
			case <-ctx.Done():
				t.Fatalf("capture sources = %q, want %q", got, want)
			case <-tick.C:
			}
		}
	}
	waitForSources("keep-ring")
	write("foreground", "com.webos.app.home")
	waitForSources("keep-ring\nui-framebuffer")
	write("foreground", "com.webos.app.hdmi1")
	waitForSources("keep-ring\nui-framebuffer\nkeep-ring")
	// Without a usable framebuffer capture, the UI falls back to screenshots.
	write("no-framebuffer", "")
	write("foreground", "com.webos.app.home")
	waitForSources("keep-ring\nui-framebuffer\nkeep-ring\nui-framebuffer\nui")
}
