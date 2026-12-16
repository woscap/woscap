package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestLastReportSection(t *testing.T) {
	for _, test := range []struct {
		text     string
		section  string
		finished bool
	}{
		{"woscap-report 1\n[cpu]\nx\nstatus: done\n[gpu]\nhalf", "gpu", false},
		{"woscap-report 1\n[cpu]\nstatus: done\n", "cpu", true},
		{"woscap-report 1\n[cpu]\nstatus: done\n\n[end]\n", "", true},
		{"", "", true},
	} {
		section, finished := lastReportSection(test.text)
		if section != test.section || finished != test.finished {
			t.Errorf("%q: got %q %v, want %q %v", test.text, section, finished, test.section, test.finished)
		}
	}
}

func TestReportArgs(t *testing.T) {
	if args, err := reportArgs("probe hw-encoder"); err != nil || len(args) != 1 || args[0] != "--hw-encoder" {
		t.Fatalf("got %v %v", args, err)
	}
	if args, err := reportArgs("probe checks"); err != nil || len(args) != 1 || args[0] != "--checks" {
		t.Fatalf("got %v %v", args, err)
	}
	if _, err := reportArgs("probe benchmark; rm -rf /"); err == nil {
		t.Fatal("accepted an unknown option")
	}
}

func writeProbe(t *testing.T, body string) string {
	t.Helper()
	path := filepath.Join(t.TempDir(), "woscap-probe")
	if err := os.WriteFile(path, []byte("#!/bin/sh\n"+body), 0o755); err != nil {
		t.Fatal(err)
	}
	return path
}

func TestMakeReportSkipsUnfinishedSection(t *testing.T) {
	dir := t.TempDir()
	// An earlier run stopped inside [vulkan], as if the TV had restarted.
	partial := "woscap-report 1\n[cpu]\nstatus: done\n[vulkan]\nlibrary: x\n"
	if err := os.WriteFile(filepath.Join(dir, "running.txt"), []byte(partial), 0o600); err != nil {
		t.Fatal(err)
	}
	probe := writeProbe(t, `echo "woscap-report 1"; echo "skip=$WOSCAP_PROBE_SKIP args=$*"; echo "[end]"`)
	text, err := makeReport(probe, []string{"--hw-encoder"}, dir, "1.0")
	if err != nil {
		t.Fatal(err)
	}
	for _, want := range []string{"skip=vulkan args=--hw-encoder", "[previous run, unfinished]", "unfinished_section: vulkan"} {
		if !strings.Contains(text, want) {
			t.Errorf("report lacks %q:\n%s", want, text)
		}
	}
	if _, err := os.Stat(filepath.Join(dir, "running.txt")); !os.IsNotExist(err) {
		t.Error("finished run left running.txt")
	}
	// The skip holds for this version only.
	if skips := reportSkips(dir, "1.0"); len(skips) != 1 || skips[0] != "vulkan" {
		t.Errorf("skips for 1.0: %v", skips)
	}
	if skips := reportSkips(dir, "1.1"); len(skips) != 0 {
		t.Errorf("skips for 1.1: %v", skips)
	}
}

func TestMakeReportKeepsThree(t *testing.T) {
	dir := t.TempDir()
	for _, name := range []string{"report-20260101-000000.txt", "report-20260102-000000.txt", "report-20260103-000000.txt"} {
		if err := os.WriteFile(filepath.Join(dir, name), nil, 0o600); err != nil {
			t.Fatal(err)
		}
	}
	probe := writeProbe(t, `echo "woscap-report 1"; echo oops >&2; exit 3`)
	text, err := makeReport(probe, nil, dir, "1.0")
	if err != nil {
		t.Fatalf("a probe that printed a report should not fail the run: %v", err)
	}
	if !strings.Contains(text, "[probe errors]\noops") || !strings.Contains(text, "[probe exit]") {
		t.Errorf("missing errors:\n%s", text)
	}
	names, _ := filepath.Glob(filepath.Join(dir, "report-*.txt"))
	if len(names) != reportKeep || filepath.Base(names[0]) != "report-20260102-000000.txt" {
		t.Errorf("kept %v", names)
	}
}

func TestSaveReportNamesFileByModel(t *testing.T) {
	dir := t.TempDir()
	if err := saveReport(dir, `{"modelName":"OLED55B5PUA","returnValue":true}`); err != nil {
		t.Fatal(err)
	}
	names, _ := filepath.Glob(filepath.Join(dir, "tv-report-OLED55B5PUA-*.txt"))
	if len(names) != 1 {
		t.Fatalf("saved %v", names)
	}
}
