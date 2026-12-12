package main

import (
	"context"
	"errors"
	"fmt"
	"io"
	"log"
	"os"
	"path/filepath"
	"strings"
	"time"
)

func validateCaptureSource(req request) error {
	switch req.Source {
	case "", "hdmi":
		return nil
	case "auto", "ui":
		if req.Codec == "h264-gpu-60" && strings.Contains(":"+req.GPUOptions+":", ":direct=1:") {
			return errors.New("TV UI capture requires a shared-ring encoder profile")
		}
		return nil
	default:
		return errors.New("capture source must be hdmi, auto, or ui")
	}
}

func readyHDMI(ctx context.Context) (int, error) {
	ctx, cancel := context.WithTimeout(ctx, 2*time.Second)
	defer cancel()
	port, err := foregroundHDMI(ctx)
	if err != nil || port == 0 {
		return 0, err
	}
	ready, err := hdmiSignal(ctx, port)
	if !ready || err != nil {
		return 0, err
	}
	return port, nil
}

func runCaptureSources(ctx context.Context, sender <-chan error, source, binary string, args []string, dir string) error {
	port, failedPort := 0, 0
	if source == "auto" {
		port, _ = readyHDMI(ctx)
	}
	// The capture process reads the UI framebuffer itself when the firmware
	// allows it; otherwise this process feeds it Luna screenshots.
	framebuffer := true
	for ctx.Err() == nil {
		next, failed, err := runCaptureSource(ctx, sender, source, port, failedPort, &framebuffer, binary, args, dir)
		if err != nil {
			return err
		}
		if failed {
			failedPort = port
		} else {
			failedPort = 0
		}
		port = next
	}
	return ctx.Err()
}

func runCaptureSource(ctx context.Context, sender <-chan error, source string, port, failedPort int, framebuffer *bool, binary string, args []string, dir string) (next int, failed bool, err error) {
	captureCtx, stop := context.WithCancel(ctx)
	defer stop()
	mode := "keep-ring"
	var input, output *os.File
	if port == 0 && *framebuffer {
		mode = "ui-framebuffer"
		log.Print("Capture source: TV UI framebuffer")
	} else if port == 0 {
		mode = "ui"
		input, output, err = os.Pipe()
		if err != nil {
			return 0, false, err
		}
		defer output.Close()
		log.Print("Capture source: TV UI")
	} else {
		log.Printf("Capture source: HDMI %d", port)
	}
	process, err := startChildWithEnv(captureCtx, binary, nil, nil, input, append(args, mode)...)
	if input != nil {
		input.Close()
	}
	if err != nil {
		return 0, false, err
	}
	var uiDone <-chan error
	if output != nil {
		done := make(chan error, 1)
		uiDone = done
		go func() {
			defer close(done)
			done <- captureUIFrames(captureCtx, output, filepath.Join(dir, "ui.rgb"))
		}()
	}
	defer func() {
		stop()
		if output != nil {
			output.Close()
			<-uiDone
		}
		<-process
	}()
	poll := time.NewTicker(600 * time.Millisecond)
	defer poll.Stop()
	for {
		select {
		case <-ctx.Done():
			return 0, false, ctx.Err()
		case err := <-sender:
			if err == nil {
				err = errors.New("sender stopped")
			}
			return 0, false, fmt.Errorf("sender exited: %w", err)
		case err := <-process:
			if port != 0 {
				log.Printf("HDMI capture stopped; switching to TV UI: %v", err)
				return 0, true, nil
			}
			if mode == "ui-framebuffer" {
				log.Printf("TV UI framebuffer capture stopped; using Luna screenshots: %v", err)
				*framebuffer = false
				return 0, false, nil
			}
			if err == nil {
				err = errors.New("capture process stopped")
			}
			return 0, false, fmt.Errorf("TV UI capture exited: %w", err)
		case err := <-uiDone:
			return 0, false, err
		case <-poll.C:
			if source == "ui" {
				continue
			}
			current, err := readyHDMI(ctx)
			if err == nil && current != port && (current == 0 || current != failedPort) {
				return current, false, nil
			}
			if err == nil && current == 0 {
				failedPort = 0
			}
		}
	}
}

func captureUIFrames(ctx context.Context, output io.Writer, path string) error {
	const width, height = 1920, 1080
	frame := make([]byte, width*height*3)
	params := map[string]any{"path": path, "method": "GRAPHIC", "format": "RGB", "width": width, "height": height}
	methods := []string{"com.webos.service.capture/executeOneShot", "com.webos.service.tv.capture/executeOneShot"}
	// Request up to 30 unique UI frames per second. The one-shot Luna call and
	// its file transfer may take longer; NewTicker drops missed ticks instead
	// of queueing stale captures behind the current request.
	tick := time.NewTicker(time.Second / 30)
	defer tick.Stop()
	for ctx.Err() == nil {
		var captureErr error
		for i, method := range methods {
			_, captureErr = luna(ctx, method, params)
			if captureErr == nil {
				methods = methods[i : i+1]
				break
			}
		}
		if captureErr != nil {
			return fmt.Errorf("TV UI capture unavailable: %w", captureErr)
		}
		file, err := os.Open(path)
		if err != nil {
			return err
		}
		info, err := file.Stat()
		if err == nil && info.Size() != int64(len(frame)) {
			err = fmt.Errorf("TV UI capture returned %d bytes, expected %d", info.Size(), len(frame))
		}
		if err == nil {
			_, err = io.ReadFull(file, frame)
		}
		file.Close()
		_ = os.Remove(path)
		if err != nil {
			return err
		}
		if _, err := output.Write(frame); err != nil {
			return err
		}
		select {
		case <-ctx.Done():
		case <-tick.C:
		}
	}
	return ctx.Err()
}
