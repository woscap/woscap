package stream

// Host names for the TV on the local network, so a browser can open
// http://tv.local instead of the TV's address.
//
// The zeroconf package advertises the control service but does not answer
// host name (A) queries, and the name webOS's own avahi publishes
// (LGwebOSTV-XXXX-1.local) is neither ours nor easy to type. This responder
// shares UDP 5353 with avahi and the service advert (SO_REUSEADDR; every
// socket receives the multicast queries) and answers only for its own name.
//
// At start it probes each name (RFC 6762 section 8.1) and takes tv-2,
// tv-3, ... when another device already answers for it, so two TVs on one
// network get different names. Answers look the address up when asked, so
// a DHCP change needs nothing.
//
// tv.local answers with the TV's wired address when the asker is on the
// wired network, otherwise with the address of the interface the query
// arrived on. A TV with Ethernet and Wi-Fi on one network hears each query
// twice, and would otherwise answer with both addresses, leaving the
// browser to pick Wi-Fi. Each Ethernet or Wi-Fi interface also gets a name
// of its own, tv-eth0.local or tv-wlan0.local, that always answers with
// that interface's address, so the TV can show which address is which.

import (
	"context"
	"errors"
	"fmt"
	"log"
	"net"
	"regexp"
	"strings"
	"syscall"
	"time"

	"github.com/miekg/dns"
	"golang.org/x/net/ipv4"
)

const (
	mdnsHostBase   = "tv"
	mdnsHostTTL    = 120 // seconds; RFC 6762 recommends 120 for host records
	mdnsLegacyTTL  = 10  // for one-shot (legacy unicast) queries
	mdnsCacheFlush = 1 << 15
)

var mdnsGroup = &net.UDPAddr{IP: net.IPv4(224, 0, 0, 251), Port: 5353}

type mdnsHost struct {
	conn       *ipv4.PacketConn
	name       string            // fully qualified, lower case: "tv.local."
	interfaces map[string]string // interface name -> its own host name, fully qualified
}

// Name is the host name without the trailing dot, for display.
func (m *mdnsHost) Name() string { return strings.TrimSuffix(m.name, ".") }

// InterfaceName is the host name of one interface without the trailing
// dot, or "" when it has none.
func (m *mdnsHost) InterfaceName(iface string) string {
	return strings.TrimSuffix(m.interfaces[iface], ".")
}

// namedInterface reports whether an interface gets a host name of its own:
// Ethernet and Wi-Fi, not Wi-Fi Direct, bridges or tunnels.
var namedInterface = regexp.MustCompile(`^(eth|en|wlan|wl)[a-z0-9]*$`)

// wiredInterface reports whether an interface is Ethernet.
var wiredInterface = regexp.MustCompile(`^(eth|en)[a-z0-9]*$`)

// startMDNSHost probes for a free name, then answers for it until ctx ends.
func startMDNSHost(ctx context.Context) (*mdnsHost, error) {
	config := net.ListenConfig{Control: func(_, _ string, raw syscall.RawConn) error {
		var setErr error
		err := raw.Control(func(fd uintptr) {
			setErr = syscall.SetsockoptInt(int(fd), syscall.SOL_SOCKET, syscall.SO_REUSEADDR, 1)
		})
		if err != nil {
			return err
		}
		return setErr
	}}
	packet, err := config.ListenPacket(ctx, "udp4", ":5353")
	if err != nil {
		return nil, err
	}
	conn := ipv4.NewPacketConn(packet)
	if err := conn.SetControlMessage(ipv4.FlagInterface, true); err != nil {
		packet.Close()
		return nil, err
	}
	_ = conn.SetMulticastTTL(255)
	_ = conn.SetMulticastLoopback(true)
	if joinMDNS(conn) == 0 {
		packet.Close()
		return nil, errors.New("no multicast interface")
	}
	m := &mdnsHost{conn: conn, interfaces: map[string]string{}}
	if m.name, err = m.claim(mdnsHostBase); err != nil {
		packet.Close()
		return nil, err
	}
	// Names for interfaces that exist now, with or without an address yet:
	// Wi-Fi may connect after boot. Names never change while running.
	interfaces, _ := net.Interfaces()
	for _, iface := range interfaces {
		if !namedInterface.MatchString(iface.Name) || iface.Flags&net.FlagMulticast == 0 {
			continue
		}
		name, err := m.claim(mdnsHostBase + "-" + iface.Name)
		if err != nil {
			log.Printf("No host name for %s: %v", iface.Name, err)
			continue
		}
		m.interfaces[iface.Name] = name
	}
	go func() { <-ctx.Done(); packet.Close() }()
	go m.serve(ctx)
	go func() {
		// Join interfaces that come up later, such as Wi-Fi after boot.
		for {
			select {
			case <-ctx.Done():
				return
			case <-time.After(30 * time.Second):
				joinMDNS(conn)
			}
		}
	}()
	return m, nil
}

// claim probes base.local, then base-2.local, ..., and returns the first
// name nobody answers for.
func (m *mdnsHost) claim(base string) (string, error) {
	for n := 1; n <= 20; n++ {
		name := base + ".local."
		if n > 1 {
			name = fmt.Sprintf("%s-%d.local.", base, n)
		}
		taken, err := m.probe(name)
		if err != nil {
			return "", err
		}
		if !taken {
			return name, nil
		}
	}
	return "", errors.New("no free host name")
}

// joinMDNS joins the mDNS group on every multicast interface that is up and
// returns how many are joined. Joining twice fails harmlessly.
func joinMDNS(conn *ipv4.PacketConn) int {
	interfaces, _ := net.Interfaces()
	joined := 0
	for _, iface := range interfaces {
		if iface.Flags&net.FlagUp == 0 || iface.Flags&net.FlagMulticast == 0 || iface.Flags&net.FlagLoopback != 0 {
			continue
		}
		if interfaceIPv4(iface.Index) == nil {
			continue
		}
		err := conn.JoinGroup(&iface, mdnsGroup)
		if err == nil || errors.Is(err, syscall.EADDRINUSE) {
			joined++
		}
	}
	return joined
}

// probe asks three times, 250 ms apart, whether anyone answers for name.
func (m *mdnsHost) probe(name string) (bool, error) {
	query := new(dns.Msg)
	query.Question = []dns.Question{{Name: name, Qtype: dns.TypeANY, Qclass: dns.ClassINET}}
	wire, err := query.Pack()
	if err != nil {
		return false, err
	}
	buffer := make([]byte, 9000)
	for range 3 {
		if _, err := m.conn.WriteTo(wire, nil, mdnsGroup); err != nil {
			return false, err
		}
		deadline := time.Now().Add(250 * time.Millisecond)
		_ = m.conn.SetReadDeadline(deadline)
		for time.Now().Before(deadline) {
			n, _, _, err := m.conn.ReadFrom(buffer)
			if err != nil {
				break // deadline
			}
			var msg dns.Msg
			if msg.Unpack(buffer[:n]) == nil && msg.Response && answersFor(&msg, name) {
				_ = m.conn.SetReadDeadline(time.Time{})
				return true, nil
			}
		}
	}
	_ = m.conn.SetReadDeadline(time.Time{})
	return false, nil
}

func answersFor(msg *dns.Msg, name string) bool {
	for _, rr := range append(append([]dns.RR{}, msg.Answer...), msg.Extra...) {
		if strings.EqualFold(rr.Header().Name, name) {
			return true
		}
	}
	return false
}

func (m *mdnsHost) serve(ctx context.Context) {
	buffer := make([]byte, 9000)
	for {
		n, cm, from, err := m.conn.ReadFrom(buffer)
		if err != nil {
			if ctx.Err() != nil {
				return
			}
			if errors.Is(err, net.ErrClosed) {
				return
			}
			continue
		}
		source, ok := from.(*net.UDPAddr)
		if !ok {
			continue
		}
		var query dns.Msg
		if query.Unpack(buffer[:n]) != nil || query.Response || query.Opcode != dns.OpcodeQuery {
			continue
		}
		ifIndex := 0
		if cm != nil {
			ifIndex = cm.IfIndex
		}
		reply := mdnsAnswer(&query, func(name string) net.IP {
			return m.lookup(name, ifIndex, source.IP)
		}, source.Port != 5353)
		if reply == nil {
			continue
		}
		wire, err := reply.Pack()
		if err != nil {
			continue
		}
		target := mdnsGroup
		if source.Port != 5353 {
			// A one-shot resolver (RFC 6762 section 6.7) wants a unicast reply.
			target = source
		}
		var out *ipv4.ControlMessage
		if ifIndex != 0 {
			out = &ipv4.ControlMessage{IfIndex: ifIndex}
		}
		if _, err := m.conn.WriteTo(wire, out, target); err != nil {
			log.Printf("mDNS answer: %v", err)
		}
	}
}

// lookup returns the address to answer for name, or nil when name is not
// ours or its interface has no address. ifIndex is the interface the query
// arrived on, source the asker.
func (m *mdnsHost) lookup(name string, ifIndex int, source net.IP) net.IP {
	name = strings.ToLower(name)
	if name == m.name {
		if ip := wiredFacing(source); ip != nil {
			return ip
		}
		if ip := interfaceIPv4(ifIndex); ip != nil {
			return ip
		}
		return addressFacing(source)
	}
	for iface, own := range m.interfaces {
		if name == own {
			if found, err := net.InterfaceByName(iface); err == nil {
				return interfaceIPv4(found.Index)
			}
			return nil
		}
	}
	return nil
}

// mdnsAnswer builds the reply to query, or nil when it asks for none of
// our names. lookup gives the address of a name, nil for names not ours.
// legacy marks a one-shot query from a port other than 5353, which gets
// the query's ID, its question and a short TTL.
func mdnsAnswer(query *dns.Msg, lookup func(name string) net.IP, legacy bool) *dns.Msg {
	class, ttl := uint16(dns.ClassINET|mdnsCacheFlush), uint32(mdnsHostTTL)
	if legacy {
		class, ttl = dns.ClassINET, mdnsLegacyTTL
	}
	reply := &dns.Msg{}
	reply.Response = true
	reply.Authoritative = true
	for _, q := range query.Question {
		if q.Qclass&^mdnsCacheFlush != dns.ClassINET {
			continue
		}
		ip := lookup(q.Name)
		if ip == nil {
			continue
		}
		name := strings.ToLower(q.Name)
		if legacy {
			reply.Question = append(reply.Question, q)
		}
		a := &dns.A{Hdr: dns.RR_Header{Name: name, Rrtype: dns.TypeA, Class: class, Ttl: ttl}, A: ip.To4()}
		// The name has an A record and nothing else; say so, so a resolver
		// that also asked for AAAA does not wait for one (RFC 6762 section 6.1).
		nsec := &dns.NSEC{Hdr: dns.RR_Header{Name: name, Rrtype: dns.TypeNSEC, Class: class, Ttl: ttl},
			NextDomain: name, TypeBitMap: []uint16{dns.TypeA}}
		switch q.Qtype {
		case dns.TypeA, dns.TypeANY:
			reply.Answer = append(reply.Answer, a)
			reply.Extra = append(reply.Extra, nsec)
		case dns.TypeAAAA:
			reply.Answer = append(reply.Answer, nsec)
		}
	}
	if len(reply.Answer) == 0 {
		return nil
	}
	if legacy {
		reply.Id = query.Id
	}
	reply.Answer = dedupeRR(reply.Answer)
	reply.Extra = dedupeRR(slicesWithout(reply.Extra, reply.Answer))
	return reply
}

func dedupeRR(records []dns.RR) []dns.RR {
	var out []dns.RR
	for _, rr := range records {
		if !containsRR(out, rr) {
			out = append(out, rr)
		}
	}
	return out
}

func slicesWithout(records, remove []dns.RR) []dns.RR {
	var out []dns.RR
	for _, rr := range records {
		if !containsRR(remove, rr) {
			out = append(out, rr)
		}
	}
	return out
}

func containsRR(records []dns.RR, rr dns.RR) bool {
	for _, other := range records {
		if other.String() == rr.String() {
			return true
		}
	}
	return false
}

// interfaceIPv4 returns the first usable IPv4 address of an interface.
func interfaceIPv4(index int) net.IP {
	if index == 0 {
		return nil
	}
	iface, err := net.InterfaceByIndex(index)
	if err != nil {
		return nil
	}
	addresses, _ := iface.Addrs()
	for _, address := range addresses {
		if network, ok := address.(*net.IPNet); ok {
			if ip := network.IP.To4(); ip != nil && ip.IsGlobalUnicast() {
				return ip
			}
		}
	}
	return nil
}

// wiredFacing returns the TV's Ethernet address on the subnet of peer, or
// nil when no Ethernet interface is on it.
func wiredFacing(peer net.IP) net.IP {
	interfaces, _ := net.Interfaces()
	for _, iface := range interfaces {
		if !wiredInterface.MatchString(iface.Name) || iface.Flags&net.FlagUp == 0 {
			continue
		}
		addresses, _ := iface.Addrs()
		for _, address := range addresses {
			if network, ok := address.(*net.IPNet); ok && network.IP.To4() != nil && network.Contains(peer) {
				return network.IP.To4()
			}
		}
	}
	return nil
}

// addressFacing returns the TV's IPv4 address on the subnet of peer.
func addressFacing(peer net.IP) net.IP {
	addresses, _ := net.InterfaceAddrs()
	for _, address := range addresses {
		if network, ok := address.(*net.IPNet); ok && network.IP.To4() != nil && network.Contains(peer) {
			return network.IP.To4()
		}
	}
	return nil
}
