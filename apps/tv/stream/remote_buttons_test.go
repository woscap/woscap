package stream

import (
	"testing"

	"woscap/internal/protocol"
)

func TestRejectUnlistedButton(t *testing.T) {
	c := &controller{}
	if err := c.sendPointer(protocol.Request{Button: "HOME\ntype:click"}); err == nil {
		t.Fatal("sendPointer accepted an unlisted button name")
	}
}
