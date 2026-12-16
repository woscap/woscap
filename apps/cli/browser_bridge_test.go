package cli

import (
	"testing"

	"woscap/internal/protocol"
)

func TestPointerQueueCoalescesMovesAndKeepsClickOrder(t *testing.T) {
	p := protocol.NewPointerQueue()
	p.Move(1, 1)
	if _, ok := p.Next(); ok {
		t.Fatal("a closed queue must drop moves")
	}
	if p.Push(protocol.Request{Button: "HOME"}) {
		t.Fatal("a closed queue must refuse buttons so the bridge sends them alone")
	}

	p.SetOpen(true)
	p.Move(10, 10)
	p.Move(20, 20) // replaces the first: only the newest position waits
	p.Push(protocol.Request{Click: true})
	p.Move(30, 30)
	p.Push(protocol.Request{Button: "BACK"})

	want := []protocol.Request{
		{Absolute: true, X: 20, Y: 20}, // the click took the pending move first
		{Click: true},
		{Button: "BACK"}, // queued items go before the newest move
		{Absolute: true, X: 30, Y: 30},
	}
	for i, expected := range want {
		got, ok := p.Next()
		if !ok || got.Absolute != expected.Absolute || got.X != expected.X || got.Y != expected.Y ||
			got.Click != expected.Click || got.Button != expected.Button {
			t.Fatalf("item %d: got %+v (%v), want %+v", i, got, ok, expected)
		}
	}
	if _, ok := p.Next(); ok {
		t.Fatal("queue should be empty")
	}

	for i := 0; i < 20; i++ {
		p.Push(protocol.Request{Button: "UP"})
	}
	count := 0
	for _, ok := p.Next(); ok; _, ok = p.Next() {
		count++
	}
	if count != 16 {
		t.Fatalf("queue kept %d buttons, want the limit of 16", count)
	}
}
