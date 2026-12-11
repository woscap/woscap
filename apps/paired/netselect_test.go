package main

import (
	"context"
	"crypto/tls"
	"errors"
	"net"
	"reflect"
	"testing"
	"time"
)

func TestRankAddresses(t *testing.T) {
	_, lan, _ := net.ParseCIDR("192.168.1.0/24")
	hints := parseAddressTXT([]string{"id=x", "a=192.168.1.170,wifi,0", "a=192.168.1.166,eth,100", "a=10.0.0.5,usb,1000", "a=bad"})
	got := rankAddresses([]string{"192.168.1.170", "10.0.0.5", "192.168.1.166"}, hints, []*net.IPNet{lan})
	want := []string{"192.168.1.166", "192.168.1.170", "10.0.0.5"}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("got %v want %v", got, want)
	}
	// With the USB NIC on the computer's subnet too, the faster wired link wins.
	_, usb, _ := net.ParseCIDR("10.0.0.0/24")
	got = rankAddresses([]string{"192.168.1.170", "10.0.0.5", "192.168.1.166"}, hints, []*net.IPNet{lan, usb})
	if got[0] != "10.0.0.5" {
		t.Fatalf("got %v", got)
	}
}

func TestRaceDial(t *testing.T) {
	ok := &tls.Conn{}
	dial := func(delay time.Duration, fail bool) func(context.Context) (*tls.Conn, error) {
		return func(ctx context.Context) (*tls.Conn, error) {
			select {
			case <-time.After(delay):
			case <-ctx.Done():
				return nil, ctx.Err()
			}
			if fail {
				return nil, errors.New("refused")
			}
			return ok, nil
		}
	}
	plan := map[string]func(context.Context) (*tls.Conn, error){
		"a": dial(time.Second, false),         // black-holed address
		"b": dial(10*time.Millisecond, true),  // refused
		"c": dial(10*time.Millisecond, false), // reachable
	}
	start := time.Now()
	_, address, err := raceDial(context.Background(), []string{"a", "b", "c"}, 50*time.Millisecond,
		func(ctx context.Context, a string) (*tls.Conn, error) { return plan[a](ctx) })
	if err != nil || address != "c" {
		t.Fatalf("address %q err %v", address, err)
	}
	if elapsed := time.Since(start); elapsed > 500*time.Millisecond {
		t.Fatalf("race waited for the slow address: %v", elapsed)
	}
	_, _, err = raceDial(context.Background(), []string{"b"}, 50*time.Millisecond,
		func(ctx context.Context, a string) (*tls.Conn, error) { return plan[a](ctx) })
	if err == nil {
		t.Fatal("expected failure")
	}
}
