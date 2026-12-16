package stream

import (
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"testing"
	"time"

	"woscap/internal/protocol"
)

// TestBrowserVerifiesTransportRecords checks that the page (web/tvlink.js)
// accepts the certificate records this side signs. The two build the signed
// message separately; when they drift apart, every browser drops every
// record and its saved pairing can no longer sign in.
func TestBrowserVerifiesTransportRecords(t *testing.T) {
	node, err := exec.LookPath("node")
	if err != nil {
		t.Skip("node not found; the page's record check was not run")
	}
	dir := t.TempDir()
	id, err := protocol.LoadIdentity(dir)
	if err != nil {
		t.Fatal(err)
	}
	store, err := openTransport(dir, id, false)
	if err != nil {
		t.Fatal(err)
	}
	now := time.Now()
	if err := store.ensure(now); err != nil {
		t.Fatal(err)
	}
	records := store.records(now)
	if len(records) < 7 {
		t.Fatalf("%d records; the schedule should reach three months ahead", len(records))
	}
	fixture, err := json.Marshal(struct {
		TV      protocol.Base64URL    `json:"tv"`
		Now     int64                 `json:"now"`
		Records []protocol.CertRecord `json:"records"`
	}{protocol.Base64URL(id.Public()), now.Unix(), records})
	if err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(dir, "records.json")
	if err := os.WriteFile(path, fixture, 0o600); err != nil {
		t.Fatal(err)
	}
	out, err := exec.Command(node, filepath.Join("testdata", "tvlink_records.mjs"), path).CombinedOutput()
	if err != nil {
		t.Fatalf("the page rejected the TV's records: %v\n%s", err, out)
	}
	t.Logf("%s", out)
}
