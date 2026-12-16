package main

// TV report (docs/tv-capabilities.md): on request, the controller runs
// woscap-probe and keeps its output, and woscap --report
// saves it on the computer. The probe's output goes to a file while it runs.
// If the TV hangs or restarts, the next report includes that file, and the
// section that did not finish is skipped until the app version changes.

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"sync"
	"syscall"
	"time"
)

const (
	reportLimit   = 64 << 10        // fits a control response with room for JSON escaping
	reportTimeout = 5 * time.Minute // every check may use its full time limit
	reportKeep    = 3
)

type reportState struct {
	State string `json:"state"` // idle, running, done or failed
	Step  string `json:"step,omitempty"`
	Text  string `json:"text,omitempty"`
	Error string `json:"error,omitempty"`
}

var reportRun struct {
	sync.Mutex
	running bool
	partial string
	last    reportState
}

// reportArgs maps the request's options to probe arguments.
func reportArgs(options string) ([]string, error) {
	var args []string
	for _, option := range strings.Fields(options) {
		switch option {
		case "probe":
		case "checks":
			args = append(args, "--checks")
		case "hw-encoder":
			args = append(args, "--hw-encoder")
		default:
			return nil, fmt.Errorf("unknown TV report option %s", option)
		}
	}
	return args, nil
}

func (c *controller) startReport(req request) (json.RawMessage, error) {
	args, err := reportArgs(req.Report)
	if err != nil {
		return nil, err
	}
	// Holding streamMu keeps a stream from starting in between. From here on
	// replaceStream refuses while the report runs.
	c.streamMu.Lock()
	defer c.streamMu.Unlock()
	c.mu.Lock()
	streaming := c.worker != nil
	c.mu.Unlock()
	if streaming {
		return nil, errors.New("The TV is streaming. Stop the stream, then run the diagnostic again.")
	}
	probe := filepath.Join(c.assets, "woscap-probe")
	if _, err := os.Stat(probe); err != nil {
		return nil, errors.New("This version of woscap on the TV cannot make a TV report. Update the app on the TV.")
	}
	dir := filepath.Join(c.dir, "reports")
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return nil, err
	}
	reportRun.Lock()
	defer reportRun.Unlock()
	if !reportRun.running {
		reportRun.running = true
		reportRun.partial = filepath.Join(dir, "running.txt")
		reportRun.last = reportState{State: "running"}
		go c.runReport(probe, args, dir)
	}
	return json.Marshal(reportState{State: "running"})
}

func reportRunning() bool {
	reportRun.Lock()
	defer reportRun.Unlock()
	return reportRun.running
}

func (c *controller) reportStatus() (json.RawMessage, error) {
	return json.Marshal(currentReport())
}

func currentReport() reportState {
	reportRun.Lock()
	defer reportRun.Unlock()
	state := reportRun.last
	if state.State == "" {
		state.State = "idle"
	}
	if reportRun.running {
		state.Step, _ = lastReportSection(readReport(reportRun.partial, reportLimit))
	}
	return state
}

func (c *controller) runReport(probe string, args []string, dir string) {
	text, err := makeReport(probe, args, dir, appVersion(c.assets))
	reportRun.Lock()
	defer reportRun.Unlock()
	reportRun.running = false
	if err != nil {
		reportRun.last = reportState{State: "failed", Text: text, Error: err.Error()}
		return
	}
	reportRun.last = reportState{State: "done", Text: text}
}

func makeReport(probe string, args []string, dir, version string) (string, error) {
	partial := filepath.Join(dir, "running.txt")
	previous := readReport(partial, 16<<10)
	unfinished := ""
	if previous != "" {
		var finished bool
		if unfinished, finished = lastReportSection(previous); !finished && unfinished != "" {
			addReportSkip(dir, version, unfinished)
		}
	}
	out, err := os.OpenFile(partial, os.O_CREATE|os.O_TRUNC|os.O_WRONLY, 0o600)
	if err != nil {
		return "", err
	}
	stderr := &limitedBuffer{limit: 8 << 10}
	ctx, cancel := context.WithTimeout(context.Background(), reportTimeout)
	defer cancel()
	cmd := exec.CommandContext(ctx, "/bin/sh", append([]string{probe}, args...)...)
	cmd.Stdout, cmd.Stderr = out, stderr
	cmd.Env = append(os.Environ(), "WOSCAP_PROBE_SKIP="+strings.Join(reportSkips(dir, version), " "))
	// The probe starts helpers; a timeout stops all of them.
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
	cmd.Cancel = func() error { return syscall.Kill(-cmd.Process.Pid, syscall.SIGKILL) }
	runErr := cmd.Run()
	out.Close()
	if ctx.Err() != nil {
		runErr = fmt.Errorf("the probe did not finish in %s", reportTimeout)
	}

	var b strings.Builder
	b.WriteString(readReport(partial, reportLimit))
	if stderr.Len() > 0 {
		fmt.Fprintf(&b, "\n[probe errors]\n%s", stderr.String())
	}
	if runErr != nil {
		fmt.Fprintf(&b, "\n[probe exit]\n%v\n", runErr)
	}
	if previous != "" {
		if unfinished == "" {
			unfinished = "unknown"
		}
		fmt.Fprintf(&b, "\n[previous run, unfinished]\nunfinished_section: %s\n%s", unfinished, previous)
	}
	text := b.String()
	if len(text) > reportLimit {
		text = text[:reportLimit] + "\n[truncated]\n"
	}
	name := filepath.Join(dir, "report-"+time.Now().UTC().Format("20060102-150405")+".txt")
	if err := os.WriteFile(name, []byte(text), 0o600); err != nil {
		return text, err
	}
	// Only a finished run removes the partial file.
	_ = os.Remove(partial)
	pruneReports(dir)
	if runErr != nil && !strings.HasPrefix(text, "woscap-report") {
		return text, runErr
	}
	return text, nil
}

func readReport(path string, limit int) string {
	f, err := os.Open(path)
	if err != nil {
		return ""
	}
	defer f.Close()
	data := make([]byte, limit)
	n, _ := f.Read(data)
	return string(data[:n])
}

// lastReportSection returns the last section the probe started and whether
// it printed its status line.
func lastReportSection(text string) (string, bool) {
	section, finished := "", true
	scanner := bufio.NewScanner(strings.NewReader(text))
	for scanner.Scan() {
		line := scanner.Text()
		if len(line) > 2 && line[0] == '[' && line[len(line)-1] == ']' {
			section, finished = line[1:len(line)-1], false
		} else if strings.HasPrefix(line, "status: ") {
			finished = true
		}
	}
	if section == "end" {
		return "", true
	}
	return section, finished
}

func reportSkips(dir, version string) []string {
	data, _ := os.ReadFile(filepath.Join(dir, "skip"))
	var skips []string
	for _, line := range strings.Split(string(data), "\n") {
		if v, section, ok := strings.Cut(line, "\t"); ok && v == version && section != "" {
			skips = append(skips, section)
		}
	}
	return skips
}

func addReportSkip(dir, version, section string) {
	for _, skip := range reportSkips(dir, version) {
		if skip == section {
			return
		}
	}
	f, err := os.OpenFile(filepath.Join(dir, "skip"), os.O_CREATE|os.O_APPEND|os.O_WRONLY, 0o600)
	if err != nil {
		return
	}
	fmt.Fprintf(f, "%s\t%s\n", version, section)
	f.Close()
}

func pruneReports(dir string) {
	names, _ := filepath.Glob(filepath.Join(dir, "report-*.txt"))
	sort.Strings(names)
	for len(names) > reportKeep {
		_ = os.Remove(names[0])
		names = names[1:]
	}
}

func appVersion(assets string) string {
	data, err := os.ReadFile(filepath.Join(filepath.Dir(assets), "appinfo.json"))
	var info struct {
		Version string `json:"version"`
	}
	if err != nil || json.Unmarshal(data, &info) != nil || info.Version == "" {
		return "unknown"
	}
	return info.Version
}

type limitedBuffer struct {
	strings.Builder
	limit int
}

func (b *limitedBuffer) Write(p []byte) (int, error) {
	if room := b.limit - b.Len(); room > 0 {
		b.Builder.Write(p[:min(len(p), room)])
	}
	return len(p), nil
}

var reportModel = regexp.MustCompile(`"modelName" *: *"([A-Za-z0-9._-]+)"`)

// requestReport asks the TV for a report, waits for it and saves it. A path
// that is a directory gets the name tv-report-MODEL-DATE.txt.
func requestReport(ctx context.Context, id identity, tv savedTV, req request) error {
	call := func(r request) (response, error) {
		conn, _, err := connectTV(ctx, id, tv)
		if err != nil {
			return response{}, err
		}
		defer conn.Close()
		_ = conn.SetDeadline(time.Now().Add(controlWait))
		if err := sendJSON(conn, r); err != nil {
			return response{}, err
		}
		return readResponse(conn)
	}
	options := "probe checks"
	if strings.Contains(req.Report, "hw-encoder") {
		options += " hw-encoder"
	}
	if _, err := call(request{Op: "report", Report: options}); err != nil {
		if err.Error() == "unknown woscap operation" {
			return errors.New("Update the app on the TV to make a TV report.")
		}
		return err
	}
	deadline := time.Now().Add(reportTimeout + 30*time.Second)
	step := ""
	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(time.Second):
		}
		reply, err := call(request{Op: "report-status"})
		if err != nil {
			return err
		}
		var state reportState
		if err := json.Unmarshal(reply.Data, &state); err != nil {
			return err
		}
		switch state.State {
		case "running":
			if state.Step != "" && state.Step != step {
				step = state.Step
				fmt.Printf("REPORT_STEP\t%s\n", step)
			}
		case "done", "failed":
			if state.Text == "" {
				return fmt.Errorf("The TV report failed: %s", state.Error)
			}
			return saveReport(req.reportPath, state.Text)
		default:
			return errors.New("The TV lost the report, perhaps because the app restarted. Try again.")
		}
		if time.Now().After(deadline) {
			return errors.New("The TV report did not finish.")
		}
	}
}

func saveReport(path, text string) error {
	if info, err := os.Stat(path); path == "" || (err == nil && info.IsDir()) {
		model := "tv"
		if match := reportModel.FindStringSubmatch(text); match != nil {
			model = match[1]
		}
		path = filepath.Join(path, "tv-report-"+model+"-"+time.Now().Format("20060102-150405")+".txt")
	}
	if err := os.WriteFile(path, []byte(text), 0o644); err != nil {
		return err
	}
	fmt.Printf("REPORT_SAVED\t%s\n", path)
	return nil
}
