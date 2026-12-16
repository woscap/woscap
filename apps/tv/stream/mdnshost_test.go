package stream

import (
	"context"
	"net"
	"os"
	"os/exec"
	"strings"
	"testing"

	"github.com/miekg/dns"
)

func TestMDNSAnswer(t *testing.T) {
	ip := net.ParseIP("192.168.1.30")
	wifi := net.ParseIP("192.168.1.31")
	lookup := func(name string) net.IP {
		switch strings.ToLower(name) {
		case "tv.local.":
			return ip
		case "tv-wlan0.local.":
			return wifi
		}
		return nil
	}
	ask := func(name string, qtype uint16) *dns.Msg {
		q := new(dns.Msg)
		q.Id = 7
		q.Question = []dns.Question{{Name: name, Qtype: qtype, Qclass: dns.ClassINET}}
		return q
	}
	if mdnsAnswer(ask("other.local.", dns.TypeA), lookup, false) != nil {
		t.Fatal("answered for another name")
	}
	reply := mdnsAnswer(ask("TV.local.", dns.TypeA), lookup, false)
	if reply == nil || len(reply.Answer) != 1 || reply.Id != 0 || len(reply.Question) != 0 {
		t.Fatalf("multicast reply %v", reply)
	}
	a, ok := reply.Answer[0].(*dns.A)
	if !ok || !a.A.Equal(ip) || a.Hdr.Name != "tv.local." || a.Hdr.Class != dns.ClassINET|mdnsCacheFlush || a.Hdr.Ttl != mdnsHostTTL {
		t.Fatalf("A record %v", reply.Answer[0])
	}
	if len(reply.Extra) != 1 || reply.Extra[0].Header().Rrtype != dns.TypeNSEC {
		t.Fatalf("missing NSEC: %v", reply.Extra)
	}
	if _, err := reply.Pack(); err != nil {
		t.Fatal(err)
	}
	reply = mdnsAnswer(ask("tv-wlan0.local.", dns.TypeA), lookup, false)
	if reply == nil || len(reply.Answer) != 1 || !reply.Answer[0].(*dns.A).A.Equal(wifi) {
		t.Fatalf("interface name reply %v", reply)
	}
	// Two of our names in one query: an answer for each, no duplicates.
	both := ask("tv.local.", dns.TypeA)
	both.Question = append(both.Question, dns.Question{Name: "tv.local.", Qtype: dns.TypeANY, Qclass: dns.ClassINET},
		dns.Question{Name: "tv-wlan0.local.", Qtype: dns.TypeA, Qclass: dns.ClassINET})
	if reply = mdnsAnswer(both, lookup, false); reply == nil || len(reply.Answer) != 2 || len(reply.Extra) != 2 {
		t.Fatalf("two names %v", reply)
	}
	reply = mdnsAnswer(ask("tv.local.", dns.TypeAAAA), lookup, false)
	if reply == nil || len(reply.Answer) != 1 || reply.Answer[0].Header().Rrtype != dns.TypeNSEC {
		t.Fatalf("AAAA reply %v", reply)
	}
	if mdnsAnswer(ask("tv.local.", dns.TypeTXT), lookup, false) != nil {
		t.Fatal("answered TXT")
	}
	reply = mdnsAnswer(ask("tv.local.", dns.TypeA), lookup, true)
	if reply.Id != 7 || len(reply.Question) != 1 || reply.Answer[0].Header().Class != dns.ClassINET ||
		reply.Answer[0].Header().Ttl != mdnsLegacyTTL {
		t.Fatalf("legacy reply %v", reply)
	}
}

func TestMDNSInterfaceNames(t *testing.T) {
	for name, want := range map[string]bool{"eth0": true, "wlan0": true, "enp7s0": true, "wlp2s0": true,
		"p2p0": false, "lo": false, "docker0": false, "br-5b61": false, "tailscale0": false} {
		if namedInterface.MatchString(name) != want {
			t.Errorf("%s named: want %v", name, want)
		}
	}
	if !wiredInterface.MatchString("eth0") || wiredInterface.MatchString("wlan0") {
		t.Error("wired interface match")
	}
}

// TestMDNSHostLive resolves the name through the computer's own resolver
// (avahi or systemd-resolved). Run with TV_STREAM_MDNS_LIVE=1.
func TestMDNSHostLive(t *testing.T) {
	if os.Getenv("TV_STREAM_MDNS_LIVE") == "" {
		t.Skip("set TV_STREAM_MDNS_LIVE=1")
	}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	host, err := startMDNSHost(ctx)
	if err != nil {
		t.Fatal(err)
	}
	t.Logf("name %s", host.Name())
	out, err := exec.Command("avahi-resolve-host-name", "-4", host.Name()).CombinedOutput()
	if err != nil || !strings.HasPrefix(string(out), host.Name()) {
		t.Fatalf("avahi-resolve: %v %s", err, out)
	}
	t.Logf("avahi: %s", strings.TrimSpace(string(out)))
	if out, err := exec.Command("getent", "hosts", host.Name()).CombinedOutput(); err == nil {
		t.Logf("getent: %s", strings.TrimSpace(string(out)))
	} else {
		t.Logf("getent failed (nss-mdns missing?): %v", err)
	}
	for iface := range host.interfaces {
		name := host.InterfaceName(iface)
		if found, err := net.InterfaceByName(iface); err != nil || interfaceIPv4(found.Index) == nil {
			t.Logf("%s: %s not answered, no IPv4 address", iface, name)
			continue
		}
		out, err := exec.Command("avahi-resolve-host-name", "-4", name).CombinedOutput()
		if err != nil || !strings.HasPrefix(string(out), name) {
			t.Fatalf("avahi-resolve %s: %v %s", name, err, out)
		}
		t.Logf("%s: %s", iface, strings.TrimSpace(string(out)))
	}
	// A second responder must not take the same name.
	ctx2, cancel2 := context.WithCancel(context.Background())
	defer cancel2()
	second, err := startMDNSHost(ctx2)
	if err != nil {
		t.Fatal(err)
	}
	if second.Name() == host.Name() {
		t.Fatalf("both took %s", host.Name())
	}
	t.Logf("second name %s", second.Name())
}
