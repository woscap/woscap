package stream

import (
	"maps"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"

	"woscap/internal/protocol"
)

// testAssets writes an ELF header for each program: class 1 is 32-bit.
func testAssets(t *testing.T, class byte, names ...string) string {
	t.Helper()
	dir := t.TempDir()
	header := make([]byte, 64)
	copy(header, "\x7fELF")
	header[4], header[5], header[6], header[16], header[20] = class, 1, 1, 2, 1
	header[18] = map[byte]byte{1: 40, 2: 183}[class]
	for _, name := range names {
		if err := os.WriteFile(filepath.Join(dir, name), header, 0o700); err != nil {
			t.Fatal(err)
		}
	}
	return dir
}

func fakeProbe(t *testing.T, assets, script string) {
	t.Helper()
	if err := os.WriteFile(filepath.Join(assets, "tv-probe"), []byte("#!/bin/sh\n"+script+"\n"), 0o700); err != nil {
		t.Fatal(err)
	}
}

func TestEveryBrowserCodecHasAMode(t *testing.T) {
	for codec := range protocol.BrowserCodecs {
		if modes[codec].sender == "" {
			t.Errorf("%s has no mode", codec)
		}
	}
}

func TestGPUVerdicts(t *testing.T) {
	report := "gpu 0:\n  gpu_h264: unsupported: subgroup size below 16\n  gpu_wavelet: requirements met (speed and exactness not tested)\n"
	want := map[string]string{"gpu_h264": "The TV's graphics chip cannot run this encoder: subgroup size below 16."}
	if got := gpuVerdicts(report, "none"); !maps.Equal(got, want) {
		t.Errorf("got %v", got)
	}
	want = map[string]string{"gpu_h264": "none", "gpu_wavelet": "none"}
	if got := gpuVerdicts("could not open the driver", "none"); !maps.Equal(got, want) {
		t.Errorf("without a driver: %v", got)
	}
}

func TestBrowserModes(t *testing.T) {
	assets := testAssets(t, 1, "jpeg-shared", "gpu-shared", "pyro-shared") // no pyro-1440p
	fakeProbe(t, assets, "echo '  gpu_h264: unsupported: no shaderInt16'; echo '  gpu_wavelet: requirements met'")
	c := &controller{dir: t.TempDir(), assets: assets}
	available, unavailable := c.browserModes()
	if want := []string{"mjpeg", "mjpeg-tiles-adaptive", protocol.Wavelet}; !slices.Equal(available, want) {
		t.Errorf("available %v, want %v", available, want)
	}
	if !strings.Contains(unavailable["h264-gpu-60"], "no shaderInt16") || !strings.Contains(unavailable[protocol.Wavelet1440p], "not installed") {
		t.Errorf("unavailable %v", unavailable)
	}
	// The result is kept: the driver is not asked again.
	fakeProbe(t, assets, "exit 1")
	if again, _ := c.browserModes(); !slices.Equal(again, available) {
		t.Errorf("second answer %v", again)
	}
}

func TestGPUCheckThatRestartedTheTV(t *testing.T) {
	assets := testAssets(t, 1, "gpu-shared")
	fakeProbe(t, assets, "echo '  gpu_h264: requirements met'; echo '  gpu_wavelet: requirements met'")
	c := &controller{dir: t.TempDir(), assets: assets}
	marker := filepath.Join(c.dir, "gpu-probe-running")
	if err := os.WriteFile(marker, []byte("another boot"), 0o600); err != nil {
		t.Fatal(err)
	}
	if problem := c.modeProblem("h264-gpu-60"); !strings.Contains(problem, "restarted the TV") {
		t.Errorf("problem %q", problem)
	}
	// A controller that stopped during the check, on the same boot, tries again.
	boot, err := os.ReadFile("/proc/sys/kernel/random/boot_id")
	if err != nil {
		t.Skip(err)
	}
	c = &controller{dir: c.dir, assets: assets}
	if err := os.WriteFile(marker, boot, 0o600); err != nil {
		t.Fatal(err)
	}
	if problem := c.modeProblem("h264-gpu-60"); problem != "" {
		t.Errorf("problem %q", problem)
	}
	if fileExists(marker) {
		t.Error("the marker is still there after a finished check")
	}
}

func TestInstalledPrefersTheRightProcessor(t *testing.T) {
	if got := installed("/app/bin", "jpeg-shared"); got != "/app/bin/jpeg-shared" {
		t.Errorf("got %s", got) // the tests do not run on 32-bit ARM
	}
}
