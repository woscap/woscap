package stream

// What this TV can stream (docs/compatibility.md). One package serves every
// model: each program is tried on the TV it is installed on, so nothing here
// depends on model names.

import (
	"context"
	"debug/elf"
	"errors"
	"log"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"slices"
	"strings"
	"syscall"
	"time"

	"woscap/internal/protocol"
)

const x2641440p = "h264-software-1440p"
const mjpeg1440p = "mjpeg-1440p"

// mode is one codec name: the program that produces it and how it runs.
type mode struct {
	sender string // the program in the package's bin directory
	fps    int
	jpeg   string // jpeg-shared's mode number, for the JPEG family
	scaled bool   // 1440p, downscaled from a 4K capture
	gpu    string // the tv-probe line that says whether the GPU can run it
}

var modes = map[string]mode{
	"mjpeg":                 {sender: "jpeg-shared", fps: 60, jpeg: "0"},
	"mjpeg-optimized":       {sender: "jpeg-shared", fps: 60, jpeg: "1"},
	"mjpeg-adaptive":        {sender: "jpeg-shared", fps: 60, jpeg: "2"},
	"mjpeg-tiles":           {sender: "jpeg-shared", fps: 60, jpeg: "3"},
	"mjpeg-tiles-adaptive":  {sender: "jpeg-shared", fps: 60, jpeg: "4"},
	mjpeg1440p:              {sender: "jpeg-1440p", fps: 30, jpeg: "2", scaled: true},
	"htj2k":                 {sender: "htj2k-shared", fps: 60, jpeg: "5"},
	"h264-software":         {sender: "x264-shared", fps: 30},
	"h264-software-60":      {sender: "x264-shared", fps: 60},
	x2641440p:               {sender: "x264-1440p", fps: 30, scaled: true},
	"h264-gpu-60":           {sender: "gpu-shared", fps: 60, gpu: "gpu_h264"},
	protocol.Wavelet:        {sender: "pyro-shared", fps: 60, gpu: "gpu_wavelet"},
	protocol.Wavelet1440p:   {sender: "pyro-1440p", fps: 30, scaled: true, gpu: "gpu_wavelet"},
	protocol.Wavelet1440p60: {sender: "pyro-1440p", fps: 60, scaled: true, gpu: "gpu_wavelet"},
}

// installed is the path of one of the package's programs. Most are ARM64. TVs
// whose kernel is 32-bit (2016 and 2017 models) use the copies in bin/arm32,
// and manage.sh starts the controller from there.
func installed(assets, name string) string {
	if runtime.GOARCH == "arm" {
		if path := filepath.Join(assets, "arm32", name); fileExists(path) {
			return path
		}
	}
	return filepath.Join(assets, name)
}

func fileExists(path string) bool {
	info, err := os.Stat(path)
	return err == nil && info.Mode().IsRegular()
}

// cannotRun says why this TV's processor cannot run a program, or "".
func cannotRun(path string) string {
	file, err := elf.Open(path)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return "This encoder is not installed."
		}
		return "" // not a plain program; starting it tells more
	}
	defer file.Close()
	if file.Class == elf.ELFCLASS64 && runtime.GOARCH == "arm" {
		return "This encoder needs a newer TV processor."
	}
	return ""
}

const gpuProbeLimit = 10 * time.Second

// gpuProblems maps a mode's gpu line to why the TV's graphics chip cannot run
// it. A shader set that does not fit the chip gives a wrong picture without any
// error, so anything but a clear yes turns the mode off. Reading the driver's
// properties submits no GPU work. The result is kept until the controller
// restarts, which an app or firmware update always causes.
func (c *controller) gpuProblems() map[string]string {
	c.gpuMu.Lock()
	defer c.gpuMu.Unlock()
	if c.gpuResult != nil {
		return c.gpuResult
	}
	marker := filepath.Join(c.dir, "gpu-probe-running")
	boot, _ := os.ReadFile("/proc/sys/kernel/random/boot_id")
	if started, err := os.ReadFile(marker); err == nil && string(started) != string(boot) {
		// The TV restarted during the last check. Do not risk that again.
		c.gpuResult = gpuVerdicts("", "Checking the TV's graphics chip restarted the TV, so woscap does not use it.")
		return c.gpuResult
	}
	_ = os.WriteFile(marker, boot, 0o600)
	ctx, cancel := context.WithTimeout(context.Background(), gpuProbeLimit)
	defer cancel()
	cmd := exec.CommandContext(ctx, installed(c.assets, "tv-probe"), "vulkan", "/usr/lib/libmali.so")
	cmd.SysProcAttr = &syscall.SysProcAttr{Pdeathsig: syscall.SIGKILL}
	cmd.WaitDelay = time.Second
	output, _ := cmd.Output() // exits 1 without a driver
	_ = os.Remove(marker)
	if ctx.Err() != nil {
		// Try again at the next sign-in.
		return gpuVerdicts("", "The TV's graphics driver did not answer.")
	}
	c.gpuResult = gpuVerdicts(string(output), "This encoder needs a Mali graphics chip with a Vulkan driver.")
	for line, problem := range c.gpuResult {
		log.Printf("Graphics check: %s unavailable: %s", line, problem)
	}
	return c.gpuResult
}

// gpuVerdicts reads tv-probe's "gpu_NAME: ..." lines. missing is the reason
// when there is no such line.
func gpuVerdicts(report, missing string) map[string]string {
	problems := map[string]string{"gpu_h264": missing, "gpu_wavelet": missing}
	for _, line := range strings.Split(report, "\n") {
		name, verdict, ok := strings.Cut(strings.TrimSpace(line), ": ")
		if _, known := problems[name]; !ok || !known {
			continue
		}
		if strings.HasPrefix(verdict, "requirements met") {
			delete(problems, name)
		} else {
			problems[name] = "The TV's graphics chip cannot run this encoder: " + strings.TrimPrefix(verdict, "unsupported: ") + "."
		}
	}
	return problems
}

// modeProblem says why this TV cannot stream a codec, or "".
func (c *controller) modeProblem(codec string) string {
	if c.host { // smoke tests have no senders
		return ""
	}
	m := modes[codec]
	if problem := cannotRun(installed(c.assets, m.sender)); problem != "" || m.gpu == "" {
		return problem
	}
	return c.gpuProblems()[m.gpu]
}

// browserModes splits the browser's codecs into those this TV can stream and
// those it cannot, with the reason.
func (c *controller) browserModes() (available []string, unavailable map[string]string) {
	unavailable = map[string]string{}
	for codec := range protocol.BrowserCodecs {
		if problem := c.modeProblem(codec); problem != "" {
			unavailable[codec] = problem
		} else {
			available = append(available, codec)
		}
	}
	slices.Sort(available)
	return available, unavailable
}
