package cli

import (
	"testing"
)

func FuzzDiscoveryDisplayName(f *testing.F) {
	f.Add("woscap\\ 0123abcd")
	f.Add("\\000\\001")
	f.Fuzz(func(t *testing.T, s string) {
		name := discoveryDisplayName(s)
		for _, r := range name {
			if r < 0x20 || r == 0x7f {
				t.Fatalf("control character in display name %q", name)
			}
		}
	})
}
