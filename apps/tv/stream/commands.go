package stream

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"os"
	"path/filepath"
	"time"

	"woscap/internal/protocol"
)

func RunControl(ctx context.Context, args []string, host bool) error {
	if len(args) == 0 {
		return errors.New("specify a TV service action")
	}
	switch args[0] {
	case "interfaces":
		if len(args) != 1 {
			return errors.New("usage: woscap-control interfaces")
		}
		return json.NewEncoder(os.Stdout).Encode(localInterfaces())
	case "serve":
		if len(args) != 3 && len(args) != 4 {
			return errors.New("usage: serve STATE_DIR ASSET_DIR [LISTEN_ADDRESS]")
		}
		listen := "0.0.0.0:" + protocol.ControlPort
		if len(args) == 4 {
			listen = args[3]
		}
		return runServer(ctx, args[1], args[2], listen, host)
	case "worker":
		return errors.New("use the separate streaming executable")
	case "check":
		return errors.New("usage: woscap-worker check ASSET_DIR NAME")
	case "local":
		if len(args) < 3 || len(args) > 4 {
			return errors.New("usage: local STATE_DIR pair|pair-cancel|computers|forget|browsers|browser-forget|browser-origins|version [ARG]")
		}
		conn, err := net.DialTimeout("unix", filepath.Join(args[1], "control.sock"), time.Second)
		if err != nil {
			return err
		}
		defer conn.Close()
		conn.SetDeadline(time.Now().Add(protocol.ControlWait))
		req := protocol.Request{Op: args[2]}
		if len(args) == 4 {
			req.Message = []byte(args[3])
		}
		if err := protocol.SendJSON(conn, req); err != nil {
			return err
		}
		reply, err := protocol.ReadResponse(conn)
		if err != nil {
			return err
		}
		if len(reply.Data) > 0 {
			fmt.Println(string(reply.Data))
		} else {
			fmt.Println("{}")
		}
		return nil
	default:
		return errors.New("unknown TV service action")
	}
}

func RunWorker(ctx context.Context, args []string) error {
	if len(args) == 0 {
		return errors.New("specify a TV service action")
	}
	switch args[0] {
	case "worker":
		if len(args) != 3 {
			return errors.New("invalid worker arguments")
		}
		return runWorker(ctx, args[1], args[2])
	case "check":
		if len(args) != 3 {
			return errors.New("usage: woscap-worker check ASSET_DIR NAME")
		}
		runCheck(ctx, args[1], args[2], acquireCapture, os.Stdout)
		return nil
	case "interfaces":
		return errors.New("usage: woscap-control interfaces")
	case "serve":
		return errors.New("stream worker cannot serve control requests")
	case "local":
		return errors.New("stream worker has no local control interface")
	default:
		return errors.New("unknown TV service action")
	}
}
