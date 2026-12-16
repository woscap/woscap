package protocol

import "regexp"

type HDMIInput struct {
	Port      int    `json:"port"`
	Label     string `json:"label"`
	Connected *bool  `json:"hdmiPlugIn"`
	Signal    *bool  `json:"hdmiSignalExist"`
}

type HDMISnapshot struct {
	Current int         `json:"current"`
	Devices []HDMIInput `json:"devices"`
}

var HDMIName = regexp.MustCompile(`(?i)^(?:com\.webos\.app\.hdmi|HDMI_?)([1-4])$`)
