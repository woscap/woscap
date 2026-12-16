package main

import (
	"context"

	"woscap/internal/command"
	"woscap/tv/stream"
)

func main() {
	command.Main(func(ctx context.Context, args []string) error {
		return stream.RunControl(ctx, args, false)
	})
}
