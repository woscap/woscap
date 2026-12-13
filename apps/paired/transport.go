package main

// Transport certificates for browsers (docs/browser-pairing.md).
//
// A browser can only reach the TV's self-signed WebTransport endpoints by
// pinning the certificate's SHA-256 hash (serverCertificateHashes), and
// browsers accept such a certificate only if it is valid for at most 14
// days. The TV therefore keeps a schedule of short certificates made in
// advance, always about three months ahead, and gives a signed-in browser
// all of their hashes. A browser used at least once every three months
// always holds the hash of the certificate the TV serves.
//
// The certificates are not trusted on their own. Each record is signed by
// the TV's long-term Ed25519 identity, the key that native pairing pins.

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"errors"
	"log"
	"math/big"
	"os"
	"path/filepath"
	"slices"
	"sync"
	"time"
)

const (
	// Browsers refuse a pinned certificate valid for longer than 14 days.
	transportValidity = 13 * 24 * time.Hour
	// A new certificate starts every 12 days, so neighbours overlap by a day.
	transportStep = 12 * 24 * time.Hour
	// How far ahead the schedule reaches.
	transportAhead = 92 * 24 * time.Hour
	// Expired certificates stay known this long, for clocks that differ.
	transportGrace = 24 * time.Hour
	// A certificate is served only once it has been valid this long, so a
	// browser whose clock is a little behind the TV's still accepts it.
	transportSettle = time.Hour
)

const (
	browserControlPort      = "45821" // UDP: WebTransport pairing, sign-in and controls
	browserCallbackPort     = "80"    // TCP: plain HTTP page that sends browsers to the player
	browserCallbackFallback = "45822" // TCP: the same, when port 80 cannot be bound
	browserMediaPort        = 45823   // UDP: WebTransport media from the stream worker
)

// b64u is bytes that JSON carries as unpadded base64url, the encoding the
// page uses.
type b64u []byte

func (b b64u) MarshalJSON() ([]byte, error) {
	return json.Marshal(base64.RawURLEncoding.EncodeToString(b))
}

func (b *b64u) UnmarshalJSON(data []byte) error {
	var text string
	if err := json.Unmarshal(data, &text); err != nil {
		return err
	}
	decoded, err := base64.RawURLEncoding.DecodeString(text)
	if err != nil {
		return err
	}
	*b = decoded
	return nil
}

type transportCert struct {
	DER       []byte `json:"der"`
	Key       []byte `json:"key"` // PKCS #8
	NotBefore int64  `json:"notBefore"`
	NotAfter  int64  `json:"notAfter"`
}

func (t transportCert) hash() []byte {
	sum := sha256.Sum256(t.DER)
	return sum[:]
}

func (t transportCert) valid(now time.Time) bool {
	return now.Unix() >= t.NotBefore && now.Unix() < t.NotAfter
}

// certRecord is what a browser stores: a certificate's hash and validity,
// signed by the TV's identity.
type certRecord struct {
	Hash      b64u  `json:"hash"`
	NotBefore int64 `json:"notBefore"`
	NotAfter  int64 `json:"notAfter"`
	Signature b64u  `json:"signature"`
}

func certRecordMessage(hash []byte, notBefore, notAfter int64) []byte {
	message := []byte("tv-stream/transport-cert/1")
	message = append(message, hash...)
	message = binary.BigEndian.AppendUint64(message, uint64(notBefore))
	return binary.BigEndian.AppendUint64(message, uint64(notAfter))
}

type transportStore struct {
	path string
	id   identity
	// readOnly stores belong to the stream worker, which serves the
	// controller's certificates but never changes them.
	readOnly bool

	mu    sync.Mutex
	certs []transportCert
	tls   map[string]*tls.Certificate // by hex hash
}

func openTransport(dir string, id identity, readOnly bool) (*transportStore, error) {
	t := &transportStore{path: filepath.Join(dir, "transport.json"), id: id, readOnly: readOnly, tls: map[string]*tls.Certificate{}}
	if err := readState(t.path, &t.certs); err != nil && !os.IsNotExist(err) {
		return nil, err
	}
	if !readOnly {
		// At boot the clock may not be set yet. The controller retries, and
		// getCertificate extends the schedule when nothing is valid.
		if err := t.ensure(time.Now()); err != nil {
			log.Printf("Browser certificates: %v", err)
		}
	}
	return t, nil
}

// earliestClock rejects a TV clock that has not been set from the network.
// A schedule made from 1970 would be useless for months.
var earliestClock = time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)

// ensure drops long-expired certificates and makes new ones until the
// schedule reaches transportAhead past now.
func (t *transportStore) ensure(now time.Time) error {
	if now.Before(earliestClock) {
		return errors.New("the TV's clock is not set")
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	changed := false
	kept := t.certs[:0]
	for _, cert := range t.certs {
		if time.Unix(cert.NotAfter, 0).Add(transportGrace).After(now) {
			kept = append(kept, cert)
		} else {
			changed = true
		}
	}
	t.certs = kept
	// Never regenerate a certificate a browser may already hold: only
	// extend the schedule from its end.
	start := now.Add(-transportSettle - time.Minute)
	if n := len(t.certs); n > 0 && time.Unix(t.certs[n-1].NotAfter, 0).After(now.Add(transportSettle)) {
		start = time.Unix(t.certs[n-1].NotBefore, 0).Add(transportStep)
	}
	for start.Before(now.Add(transportAhead)) {
		cert, err := newTransportCert(start)
		if err != nil {
			return err
		}
		t.certs = append(t.certs, cert)
		start = start.Add(transportStep)
		changed = true
	}
	if !changed {
		return nil
	}
	return writeState(t.path, t.certs)
}

func newTransportCert(start time.Time) (transportCert, error) {
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return transportCert{}, err
	}
	serial, err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 127))
	if err != nil {
		return transportCert{}, err
	}
	start = start.Truncate(time.Second)
	template := &x509.Certificate{
		SerialNumber: serial,
		Subject:      pkix.Name{CommonName: "TV Stream"},
		NotBefore:    start,
		NotAfter:     start.Add(transportValidity),
		KeyUsage:     x509.KeyUsageDigitalSignature,
		ExtKeyUsage:  []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
	}
	der, err := x509.CreateCertificate(rand.Reader, template, template, &key.PublicKey, key)
	if err != nil {
		return transportCert{}, err
	}
	pkcs8, err := x509.MarshalPKCS8PrivateKey(key)
	if err != nil {
		return transportCert{}, err
	}
	return transportCert{DER: der, Key: pkcs8, NotBefore: template.NotBefore.Unix(), NotAfter: template.NotAfter.Unix()}, nil
}

// current returns the certificates valid now, the one to serve first.
func (t *transportStore) current(now time.Time) []transportCert {
	t.mu.Lock()
	defer t.mu.Unlock()
	var valid []transportCert
	for _, cert := range t.certs {
		if cert.valid(now) {
			valid = append(valid, cert)
		}
	}
	// Serve the newest one that has settled; otherwise the newest valid one.
	slices.SortFunc(valid, func(a, b transportCert) int {
		aSettled, bSettled := now.Unix()-a.NotBefore >= int64(transportSettle.Seconds()), now.Unix()-b.NotBefore >= int64(transportSettle.Seconds())
		if aSettled != bSettled {
			if aSettled {
				return -1
			}
			return 1
		}
		return int(b.NotBefore - a.NotBefore)
	})
	return valid
}

func (t *transportStore) getCertificate(*tls.ClientHelloInfo) (*tls.Certificate, error) {
	valid := t.current(time.Now())
	if len(valid) == 0 {
		if t.readOnly {
			return nil, errors.New("no valid transport certificate")
		}
		if err := t.ensure(time.Now()); err != nil {
			return nil, err
		}
		if valid = t.current(time.Now()); len(valid) == 0 {
			return nil, errors.New("no valid transport certificate")
		}
	}
	cert := valid[0]
	key := string(cert.hash())
	t.mu.Lock()
	defer t.mu.Unlock()
	if parsed := t.tls[key]; parsed != nil {
		return parsed, nil
	}
	private, err := x509.ParsePKCS8PrivateKey(cert.Key)
	if err != nil {
		return nil, err
	}
	parsed := &tls.Certificate{Certificate: [][]byte{cert.DER}, PrivateKey: private}
	t.tls[key] = parsed
	return parsed, nil
}

// known reports whether every hash belongs to a certificate in the
// schedule, expired within the grace period or not.
func (t *transportStore) known(hashes [][]byte) bool {
	t.mu.Lock()
	defer t.mu.Unlock()
	if len(hashes) == 0 {
		return false
	}
	for _, hash := range hashes {
		found := false
		for _, cert := range t.certs {
			if bytes.Equal(cert.hash(), hash) {
				found = true
				break
			}
		}
		if !found {
			return false
		}
	}
	return true
}

// records returns signed records for every certificate not yet expired.
func (t *transportStore) records(now time.Time) []certRecord {
	t.mu.Lock()
	defer t.mu.Unlock()
	var out []certRecord
	for _, cert := range t.certs {
		if cert.NotAfter <= now.Unix() {
			continue
		}
		hash := cert.hash()
		out = append(out, certRecord{
			Hash: hash, NotBefore: cert.NotBefore, NotAfter: cert.NotAfter,
			Signature: ed25519.Sign(t.id.Key, certRecordMessage(hash, cert.NotBefore, cert.NotAfter)),
		})
	}
	return out
}

// pinList encodes the hashes a browser pinned, sorted, for transcripts.
func pinList(hashes [][]byte) []byte {
	sorted := slices.Clone(hashes)
	slices.SortFunc(sorted, bytes.Compare)
	return bytes.Join(sorted, nil)
}

// field is a 4-byte big-endian length followed by the bytes.
func field(b []byte) []byte {
	return append(binary.BigEndian.AppendUint32(nil, uint32(len(b))), b...)
}
