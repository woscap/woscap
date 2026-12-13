package main

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/signal"
	"path/filepath"
	"syscall"
	"time"

	"github.com/quic-go/quic-go"
)

func run(ctx context.Context, args []string) error {
	if len(args) == 0 {
		return errors.New("usage: tv-stream-connect pair|discover|TV_IP")
	}
	switch args[0] {
	case "interfaces":
		if buildRole == "worker" || len(args) != 1 {
			return errors.New("usage: tv-stream-control interfaces")
		}
		return json.NewEncoder(os.Stdout).Encode(localInterfaces())
	case "serve":
		if buildRole == "worker" {
			return errors.New("stream worker cannot serve control requests")
		}
		if len(args) != 3 && len(args) != 4 {
			return errors.New("usage: serve STATE_DIR ASSET_DIR [LISTEN_ADDRESS]")
		}
		listen := "0.0.0.0:" + controlPort
		if len(args) == 4 {
			listen = args[3]
		}
		return runServer(ctx, args[1], args[2], listen)
	case "worker":
		if buildRole == "control" {
			return errors.New("use the separate streaming executable")
		}
		if len(args) != 3 {
			return errors.New("invalid worker arguments")
		}
		return runWorker(ctx, args[1], args[2])
	case "local":
		if buildRole == "worker" {
			return errors.New("stream worker has no local control interface")
		}
		if len(args) < 3 || len(args) > 4 {
			return errors.New("usage: local STATE_DIR pair|pair-cancel|computers|forget|browsers|browser-forget|browser-origins [ARG]")
		}
		conn, err := net.DialTimeout("unix", filepath.Join(args[1], "control.sock"), time.Second)
		if err != nil {
			return err
		}
		defer conn.Close()
		conn.SetDeadline(time.Now().Add(controlWait))
		req := request{Op: args[2]}
		if len(args) == 4 {
			req.Message = []byte(args[3])
		}
		if err := sendJSON(conn, req); err != nil {
			return err
		}
		reply, err := readResponse(conn)
		if err != nil {
			return err
		}
		if len(reply.Data) > 0 {
			fmt.Println(string(reply.Data))
		} else {
			fmt.Println("{}")
		}
		return nil
	case "pair":
		if buildRole != "desktop" {
			return errors.New("pair from the desktop client")
		}
		if len(args) != 2 {
			return errors.New("usage: pair TV_IP")
		}
		fmt.Fprint(os.Stderr, "Words shown on the TV: ")
		phrase, err := bufio.NewReader(os.Stdin).ReadString('\n')
		if err != nil && phrase == "" {
			return err
		}
		if err := pairTV(ctx, args[1], phrase); err != nil {
			return err
		}
		fmt.Println("Paired.")
		return nil
	case "browser":
		if buildRole != "desktop" || len(args) < 2 {
			return errors.New("usage: tv-stream-connect browser TV_IP [--port PORT]")
		}
		return runBrowserBridge(ctx, args[1], args[2:])
	case "player":
		if buildRole != "desktop" {
			return errors.New("usage: tv-stream-connect player [--port PORT]")
		}
		return runPlayerPage(ctx, args[1:])
	case "pointer-stream":
		if buildRole != "desktop" || len(args) != 2 {
			return errors.New("usage: tv-stream-connect pointer-stream TV_IP")
		}
		return runPointerStream(ctx, args[1])
	case "known":
		if buildRole != "desktop" || len(args) != 1 {
			return errors.New("list saved pairings from the desktop client")
		}
		addresses, err := knownTVs()
		for _, address := range addresses {
			fmt.Println(address)
		}
		return err
	case "discover":
		if buildRole != "desktop" {
			return errors.New("discover from the desktop client")
		}
		found, err := browse(ctx)
		if err != nil {
			return err
		}
		for _, tv := range found {
			if len(args) == 2 && args[1] == "--named" {
				fmt.Printf("%s\t%s\n", tv.Address, discoveryDisplayName(tv.Name))
			} else {
				fmt.Println(tv.Address)
			}
		}
		return nil
	default:
		if buildRole != "desktop" {
			return errors.New("unknown TV service action")
		}
		if len(args) < 2 {
			return errors.New("specify a TV operation")
		}
		return requestTV(ctx, args[0], args[1:])
	}
}

func main() {
	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer cancel()
	if os.Getenv("TVSTREAM_WATCH_PARENT") != "" && len(os.Args) > 2 && os.Args[2] == "--send-only" {
		go func() { _, _ = io.Copy(io.Discard, os.Stdin); cancel() }()
	}
	if err := run(ctx, os.Args[1:]); err != nil && ctx.Err() == nil {
		var remote *quic.ApplicationError
		if errors.As(err, &remote) && remote.ErrorMessage != "" {
			fmt.Fprintln(os.Stderr, "TV Stream:", remote.ErrorMessage)
		} else {
			fmt.Fprintln(os.Stderr, "TV Stream:", err)
		}
		os.Exit(1)
	}
}
