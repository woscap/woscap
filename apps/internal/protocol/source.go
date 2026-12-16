package protocol

import (
	"errors"
	"strings"
)

func ValidateCaptureSource(req Request) error {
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
