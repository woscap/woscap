package main

import (
	"fmt"
	"time"
)

// webOS accelerates each pointer move message on each axis separately, and
// the result does not depend on the time between messages. Measured on the B5
// (webOS 25) with a mousemove hook in the TV app, in its 1920x1080 UI
// coordinates: a move of 2 goes 2 px, 5 goes 11, 10 goes 31, and 20 or more is
// capped at 58. Moves are therefore built only from these steps, so the
// controller knows where the cursor ends up.
var pointerSteps = []struct{ in, out int }{{40, 58}, {10, 31}, {5, 11}, {2, 2}}

const (
	pointerWidth  = 1920
	pointerHeight = 1080
	// After a pause, re-pin the cursor in case the remote moved it.
	pointerRepinAfter = 5 * time.Second
	// After a longer pause webOS idles its input handling. The first events
	// that follow are merged into one movement, capped at 58 px, so a re-pin
	// burst falls short and every later move is off (measured on the B5: fine
	// after 20 s idle, 264 px off after 30 s). A small move first wakes it;
	// 100 ms was enough, 0 ms was not.
	pointerWakeAfter = 15 * time.Second
	pointerWakeDelay = 150 * time.Millisecond
	// A pointer stream closes after this long without a message; clients send
	// an empty keep-alive message more often than this.
	pointerStreamIdle = 60 * time.Second
	// The client also sends one each second, so that it learns when the TV
	// switches between HDMI and its own UI while the mouse is still.
	pointerStreamKeepAlive = time.Second
	pointerForegroundCheck = time.Second
)

// After a remote button webOS shows the cursor at the screen centre, wherever
// it was (measured on the B5 with UP, DOWN and RIGHT, 0.1 to 3 s after the key).
// The first move after the key loses its horizontal part when it also has a
// vertical part, so a horizontal-only step goes first.
const pointerCentreX, pointerCentreY = pointerWidth / 2, pointerHeight / 2

type pointerState struct {
	known bool
	x, y  int
	at    time.Time
	// A remote button re-centred the cursor and no move has followed yet.
	afterButton bool
}

// pointerAxis splits a distance into message inputs, and returns the distance
// they cover (within 1 px of the request).
func pointerAxis(distance int) (inputs []int, covered int) {
	sign := 1
	if distance < 0 {
		sign, distance = -1, -distance
	}
	for _, step := range pointerSteps {
		for distance-covered >= step.out {
			inputs = append(inputs, sign*step.in)
			covered += step.out
		}
	}
	return inputs, sign * covered
}

// movePointerTo moves the TV cursor to x, y. The caller holds pointerMu and has
// checked that the socket is open.
func (c *controller) movePointerTo(x, y int) error {
	x = min(max(x, 0), pointerWidth-1)
	y = min(max(y, 0), pointerHeight-1)
	if !c.pointer.known || time.Since(c.pointer.at) > pointerWakeAfter {
		if err := c.writePointerMessage(pointerMove(1, 0)); err != nil {
			return err
		}
		time.Sleep(pointerWakeDelay)
		c.pointer.known = false
	}
	if !c.pointer.known || time.Since(c.pointer.at) > pointerRepinAfter {
		// Pin the cursor to the top-left corner, which the screen edge clamps.
		for range (pointerWidth + pointerSteps[0].out - 1) / pointerSteps[0].out {
			if err := c.writePointerMessage(pointerMove(-pointerSteps[0].in, -pointerSteps[0].in)); err != nil {
				return err
			}
		}
		c.pointer = pointerState{known: true}
	}
	if c.pointer.afterButton {
		if err := c.writePointerMessage(pointerMove(pointerSteps[len(pointerSteps)-1].in, 0)); err != nil {
			return err
		}
		c.pointer.x += pointerSteps[len(pointerSteps)-1].out
		c.pointer.afterButton = false
	}
	dx, coveredX := pointerAxis(x - c.pointer.x)
	dy, coveredY := pointerAxis(y - c.pointer.y)
	for i := range max(len(dx), len(dy)) {
		var mx, my int
		if i < len(dx) {
			mx = dx[i]
		}
		if i < len(dy) {
			my = dy[i]
		}
		if err := c.writePointerMessage(pointerMove(mx, my)); err != nil {
			return err
		}
	}
	c.pointer.x += coveredX
	c.pointer.y += coveredY
	c.pointer.at = time.Now()
	return nil
}

func pointerMove(dx, dy int) string {
	return fmt.Sprintf("type:move\ndx:%d\ndy:%d\ndown:0\n\n", dx, dy)
}
