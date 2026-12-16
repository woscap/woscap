package command

import (
	"context"
	"errors"
	"fmt"
	"os"
	"os/signal"
	"syscall"

	"github.com/quic-go/quic-go"
)

func Main(run func(context.Context, []string) error) {
	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer cancel()
	if err := run(ctx, os.Args[1:]); err != nil && ctx.Err() == nil {
		var remote *quic.ApplicationError
		if errors.As(err, &remote) && remote.ErrorMessage != "" {
			fmt.Fprintln(os.Stderr, "woscap:", remote.ErrorMessage)
		} else {
			fmt.Fprintln(os.Stderr, "woscap:", err)
		}
		os.Exit(1)
	}
}
