package cli

import "testing"

func TestButtonRequests(t *testing.T) {
	req, err := parseSenderArgs([]string{"--button", "HOME"})
	if err != nil || req.Op != "button" || req.Button != "HOME" {
		t.Fatalf("--button HOME = %+v, %v", req, err)
	}
	if _, err := parseSenderArgs([]string{"--button", "POWER"}); err == nil {
		t.Fatal("--button accepted a button outside the allow-list")
	}
}
