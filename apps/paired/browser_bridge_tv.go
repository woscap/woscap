//go:build tvcontrol || tvworker

package main

import (
	"context"
	"errors"
)

// The browser bridge runs on the PC only. Keeping it out of the TV builds
// keeps HTTP/3 and WebTransport out of the controller and worker binaries.
func runBrowserBridge(context.Context, string, []string) error {
	return errors.New("the browser bridge runs on the PC")
}

func runPlayerPage(context.Context, []string) error {
	return errors.New("the player page runs on the PC")
}
