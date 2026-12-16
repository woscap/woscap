package cli

import (
	"testing"
)

func TestDiscoveryDisplayName(t *testing.T) {
	for _, tc := range []struct{ instance, want string }{
		{`woscap\ 013b6934`, "woscap 013b6934"},
		{`Salle\032Cin\195\169ma\.\032TV\\2`, `Salle Cinéma. TV\2`},
		{`Living\009Room\010TV\027`, "Living Room TV"},
		{``, "woscap"},
		{`unexpected.multiple.labels`, "woscap"},
	} {
		if got := discoveryDisplayName(tc.instance); got != tc.want {
			t.Errorf("discoveryDisplayName(%q) = %q, want %q", tc.instance, got, tc.want)
		}
	}
}
