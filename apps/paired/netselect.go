package main

// Prototype (claude-platform report): automatic TV address selection.
//
// The TV advertises one "a=IP,KIND,MBPS" TXT hint per interface. The desktop
// ranks every advertised address and races TLS dials to the best few, so the
// pinned key, not the address, decides which TV answered.

import (
	"context"
	"crypto/tls"
	"errors"
	"net"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"time"
)

// addressHint describes one TV interface address.
type addressHint struct {
	IP   string
	Kind string // "eth", "usb", "wifi" or ""
	Mbps int    // 0 when unknown (Wi-Fi reports no speed in sysfs)
}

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

func parseAddressTXT(records []string) map[string]addressHint {
	hints := map[string]addressHint{}
	for _, record := range records {
		value, ok := strings.CutPrefix(record, "a=")
		if !ok {
			continue
		}
		fields := strings.Split(value, ",")
		if len(fields) != 3 || net.ParseIP(fields[0]).To4() == nil {
			continue
		}
		speed, _ := strconv.Atoi(fields[2])
		hints[fields[0]] = addressHint{IP: fields[0], Kind: fields[1], Mbps: speed}
	}
	return hints
}

// onLocalSubnet reports whether ip is directly reachable from one of local's prefixes.
func onLocalSubnet(ip net.IP, local []*net.IPNet) bool {
	for _, network := range local {
		if network.Contains(ip) {
			return true
		}
	}
	return false
}

func localPrefixes() []*net.IPNet {
	var prefixes []*net.IPNet
	addresses, _ := net.InterfaceAddrs()
	for _, address := range addresses {
		if _, network, err := net.ParseCIDR(address.String()); err == nil && network.IP.To4() != nil &&
			!network.IP.IsLoopback() {
			prefixes = append(prefixes, network)
		}
	}
	return prefixes
}

// rankAddresses orders candidate TV addresses: same subnet as the computer
// first, then wired over Wi-Fi, then faster links. Ties keep advertised order.
func rankAddresses(candidates []string, hints map[string]addressHint, local []*net.IPNet) []string {
	score := func(address string) int {
		s := 0
		if ip := net.ParseIP(address); ip != nil && onLocalSubnet(ip, local) {
			s += 1 << 20
		}
		hint := hints[address]
		switch hint.Kind {
		case "eth", "usb":
			s += 1 << 16
		}
		return s + min(hint.Mbps, 1<<15)
	}
	ranked := append([]string{}, candidates...)
	sort.SliceStable(ranked, func(i, j int) bool { return score(ranked[i]) > score(ranked[j]) })
	return ranked
}

// raceDial dials candidates Happy-Eyeballs style: the first immediately,
// each next one after stagger or as soon as an earlier attempt fails.
// The pinned TLS key authenticates whichever address wins.
func raceDial(ctx context.Context, candidates []string, stagger time.Duration,
	dialOne func(context.Context, string) (*tls.Conn, error)) (*tls.Conn, string, error) {
	if len(candidates) == 0 {
		return nil, "", errors.New("no TV address to try")
	}
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	type result struct {
		conn    *tls.Conn
		address string
		err     error
	}
	results := make(chan result, len(candidates))
	started, finished := 0, 0
	var firstErr error
	start := func() {
		address := candidates[started]
		started++
		go func() {
			conn, err := dialOne(ctx, address)
			results <- result{conn, address, err}
		}()
	}
	start()
	timer := time.NewTimer(stagger)
	defer timer.Stop()
	for finished < len(candidates) {
		select {
		case r := <-results:
			finished++
			if r.err == nil {
				cancel()
				// Close any later winners.
				go func(remaining int) {
					for i := 0; i < remaining; i++ {
						if late := <-results; late.conn != nil {
							late.conn.Close()
						}
					}
				}(started - finished)
				return r.conn, r.address, nil
			}
			if firstErr == nil {
				firstErr = r.err
			}
			if started == finished && started < len(candidates) {
				start()
				timer.Reset(stagger)
			}
		case <-timer.C:
			if started < len(candidates) {
				start()
				timer.Reset(stagger)
			}
		case <-ctx.Done():
			return nil, "", ctx.Err()
		}
	}
	return nil, "", firstErr
}
