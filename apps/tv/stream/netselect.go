package stream

import (
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

func interfaceKind(name string) string {
	switch interfaceLabel(name) {
	case "Built-in Ethernet", "Ethernet":
		return "eth"
	case "USB Ethernet":
		return "usb"
	case "Wi-Fi":
		return "wifi"
	}
	return ""
}

func linkSpeed(name string) int {
	raw, err := os.ReadFile(filepath.Join("/sys/class/net", name, "speed"))
	if err != nil {
		return 0
	}
	n, err := strconv.Atoi(strings.TrimSpace(string(raw)))
	if err != nil || n <= 0 {
		return 0
	}
	return n
}

// addressTXT lists TXT records for the controller's mDNS advertisement.
func addressTXT() []string {
	var text []string
	for _, network := range localInterfaces() {
		kind, speed := interfaceKind(network.Name), linkSpeed(network.Name)
		for _, ip := range network.Addresses {
			text = append(text, "a="+ip+","+kind+","+strconv.Itoa(speed))
		}
	}
	return text
}
