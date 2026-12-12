//go:build !tvcontrol && !tvworker

package main

import "testing"

func TestPointerQueueCoalescesMovesAndKeepsClickOrder(t *testing.T) {
	p := newPointerQueue()
	p.move(1, 1)
	if _, ok := p.next(); ok {
		t.Fatal("a closed queue must drop moves")
	}
	if p.push(request{Button: "HOME"}) {
		t.Fatal("a closed queue must refuse buttons so the bridge sends them alone")
	}

	p.setOpen(true)
	p.move(10, 10)
	p.move(20, 20) // replaces the first: only the newest position waits
	p.push(request{Click: true})
	p.move(30, 30)
	p.push(request{Button: "BACK"})

	want := []request{
		{Absolute: true, X: 20, Y: 20}, // the click took the pending move first
		{Click: true},
		{Button: "BACK"}, // queued items go before the newest move
		{Absolute: true, X: 30, Y: 30},
	}
	for i, expected := range want {
		got, ok := p.next()
		if !ok || got.Absolute != expected.Absolute || got.X != expected.X || got.Y != expected.Y ||
			got.Click != expected.Click || got.Button != expected.Button {
			t.Fatalf("item %d: got %+v (%v), want %+v", i, got, ok, expected)
		}
	}
	if _, ok := p.next(); ok {
		t.Fatal("queue should be empty")
	}

	for i := 0; i < 20; i++ {
		p.push(request{Button: "UP"})
	}
	count := 0
	for _, ok := p.next(); ok; _, ok = p.next() {
		count++
	}
	if count != 16 {
		t.Fatalf("queue kept %d buttons, want the limit of 16", count)
	}
}
