package stream

import (
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"

	"woscap/internal/protocol"
)

// A signed-in page runs the diagnostic and gets its result, and no stream can
// start meanwhile.
func TestBrowserReport(t *testing.T) {
	c := testBrowserController(t)
	c.assets = t.TempDir()
	probe := "echo 'woscap-report 1'; echo '[check-mjpeg]'; sleep 2; echo \"args: $*\"; echo 'status: done'; echo '[end]'\n"
	if err := os.WriteFile(filepath.Join(c.assets, "woscap-probe"), []byte(probe), 0o755); err != nil {
		t.Fatal(err)
	}
	browser := newTestBrowser(t)
	words := openBrowserPairing(t, c)
	if err := browser.dial(t, c, testOrigin); err != nil {
		t.Fatal(err)
	}
	ready, err := browser.pair(t, c, words, testOrigin)
	if err != nil {
		t.Fatal(err)
	}
	if len(ready.Features) != 1 || ready.Features[0] != "report" {
		t.Errorf("features: %v", ready.Features)
	}
	browser.send(t, protocol.BrowserMessage{Op: "report"})
	tried, sawStep := false, false
	for {
		event := browser.event(t)
		if event.Error != "" {
			if !tried || !strings.Contains(event.Error, "running the diagnostic") {
				t.Fatalf("unexpected error %q", event.Error)
			}
			tried = false
			continue
		}
		if event.Report == nil {
			continue
		}
		switch event.Report.State {
		case "running":
			if event.Report.Step == "check-mjpeg" && !sawStep {
				sawStep, tried = true, true
				browser.send(t, protocol.BrowserMessage{Op: "start", Codec: "mjpeg", Quality: 50, Bitrate: 20})
			}
		case "done":
			if !sawStep || tried {
				t.Errorf("saw step %v, start still unanswered %v", sawStep, tried)
			}
			if !strings.Contains(event.Report.Text, "args: --checks") {
				t.Errorf("report:\n%s", event.Report.Text)
			}
			return
		default:
			t.Fatalf("report %+v", event.Report)
		}
	}
}

// The probe script itself, with stand-ins for the programs it starts.
func TestProbeChecks(t *testing.T) {
	script, err := os.ReadFile("../probe/woscap-probe.sh")
	if err != nil {
		t.Fatal(err)
	}
	bin := t.TempDir()
	write := func(name, body string) {
		if err := os.WriteFile(filepath.Join(bin, name), []byte(body), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	write("woscap-probe", string(script))
	write("tv-probe", "#!/bin/sh\n")
	write("woscap-worker", `#!/bin/sh
case $3 in
    hdmi) echo "result: not checked: no HDMI" ;;
    mjpeg) exit 1 ;;
    *) echo "encoded: 60"; echo "result: works: 60 of 60 pictures per second" ;;
esac
`)
	run := func(skip string, args ...string) string {
		cmd := exec.Command("/bin/sh", append([]string{filepath.Join(bin, "woscap-probe")}, args...)...)
		cmd.Env = append(os.Environ(), "WOSCAP_PROBE_SKIP="+skip)
		out, err := cmd.Output()
		if err != nil {
			t.Fatal(err)
		}
		return string(out)
	}
	out := run("check-ui-capture", "--checks")
	_, summary, _ := strings.Cut(out, "\n[summary]\n")
	want := `HDMI capture: not checked: no HDMI
TV interface capture: not checked: an earlier run did not finish this check
JPEG tiles 1080p60: works: 60 of 60 pictures per second
MJPEG 1080p60: failed: the check ended without a result
H.264 1080p60 (CPU): works: 60 of 60 pictures per second
H.264 1080p60 (GPU): unsupported: no usable Vulkan driver
status: done

[end]
`
	if summary != want {
		t.Errorf("summary:\n%s\nwant:\n%s", summary, want)
	}
	if section, _ := lastReportSection(out); section != "" {
		t.Errorf("unfinished section %q", section)
	}
	// Without --checks nothing is started.
	if out := run(""); strings.Contains(out, "[check-") {
		t.Error("ran checks without --checks")
	}
}
