package cli

import (
	"path/filepath"
	"testing"
)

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
