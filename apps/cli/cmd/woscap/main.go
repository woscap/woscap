package main

import (
	"context"

	"woscap/cli"
	"woscap/internal/command"
	"woscap/tv/stream"
)

func main() {
	command.Main(func(ctx context.Context, args []string) error {
		if len(args) != 0 {
			switch args[0] {
			case "interfaces", "serve", "local":
				return stream.RunControl(ctx, args, true)
			case "worker", "check":
				return stream.RunWorker(ctx, args)
			}
		}
		return cli.Run(ctx, args)
	})
}
