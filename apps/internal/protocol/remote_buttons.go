package protocol

// Remote buttons a paired computer may press. They go through webOS's
// network input pointer socket as "type:button" messages, which the TV
// delivers as key events from its "Smart Remote RCU Input" device.
var RemoteButtons = map[string]bool{
	"HOME": true, "BACK": true, "ENTER": true, "EXIT": true,
	"UP": true, "DOWN": true, "LEFT": true, "RIGHT": true,
	"VOLUMEUP": true, "VOLUMEDOWN": true, "MUTE": true,
}
