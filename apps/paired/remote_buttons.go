package main

import "context"

// Remote buttons a paired computer may press. They go through webOS's
// network input pointer socket as "type:button" messages, which the TV
// delivers as key events from its "Smart Remote RCU Input" device.
var remoteButtons = map[string]bool{
	"HOME": true, "BACK": true, "ENTER": true, "EXIT": true,
	"UP": true, "DOWN": true, "LEFT": true, "RIGHT": true,
	"VOLUMEUP": true, "VOLUMEDOWN": true, "MUTE": true,
}

// pressButton sends one remote button, opening the pointer socket if needed.
// A failed write closes the socket, so one retry reconnects after the TV's
// input service restarts.
func (c *controller) pressButton(ctx context.Context, name string) error {
	var err error
	for attempt := 0; attempt < 2; attempt++ {
		if err = c.openPointerSocket(ctx); err != nil {
			return err
		}
		if err = c.sendPointer(request{Button: name}); err == nil {
			return nil
		}
	}
	return err
}
