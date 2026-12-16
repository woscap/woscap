package cli

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"time"

	"woscap/internal/protocol"
)

var reportModel = regexp.MustCompile(`"modelName" *: *"([A-Za-z0-9._-]+)"`)

// requestReport asks the TV for a report, waits for it and saves it. A path
// that is a directory gets the name tv-report-MODEL-DATE.txt.
func requestReport(ctx context.Context, id protocol.Identity, tv savedTV, req senderOptions) error {
	call := func(r protocol.Request) (protocol.Response, error) {
		conn, _, err := ConnectTV(ctx, id, tv)
		if err != nil {
			return protocol.Response{}, err
		}
		defer conn.Close()
		_ = conn.SetDeadline(time.Now().Add(protocol.ControlWait))
		if err := protocol.SendJSON(conn, r); err != nil {
			return protocol.Response{}, err
		}
		return protocol.ReadResponse(conn)
	}
	options := "probe checks"
	if strings.Contains(req.Report, "hw-encoder") {
		options += " hw-encoder"
	}
	if _, err := call(protocol.Request{Op: "report", Report: options}); err != nil {
		if err.Error() == "unknown woscap operation" {
			return errors.New("Update the app on the TV to make a TV report.")
		}
		return err
	}
	deadline := time.Now().Add(protocol.ReportTimeout + 30*time.Second)
	step := ""
	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(time.Second):
		}
		reply, err := call(protocol.Request{Op: "report-status"})
		if err != nil {
			return err
		}
		var state protocol.ReportState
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
