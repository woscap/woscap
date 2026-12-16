package stream

import (
	"context"

	"woscap/internal/protocol"
)

// pressButton sends one remote button, opening the pointer socket if needed.
// A failed write closes the socket, so one retry reconnects after the TV's
// input service restarts.
func (c *controller) pressButton(ctx context.Context, name string) error {
	var err error
	for attempt := 0; attempt < 2; attempt++ {
		if err = c.openPointerSocket(ctx); err != nil {
			return err
		}
		if err = c.sendPointer(protocol.Request{Button: name}); err == nil {
			return nil
		}
	}
	return err
}
