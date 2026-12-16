package protocol

import (
	"bytes"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"math/big"
	"net"
	"os"
	"path/filepath"
	"time"
)

const (
	ControlPort  = "45820"
	ControlALPN  = "woscap-control/1"
	MediaALPN    = "woscap-media/1"
	Discovery    = "_woscap._tcp"
	ControlLimit = 128 << 10
	ControlWait  = 12 * time.Second
)

type Request struct {
	Op         string `json:"op"`
	Codec      string `json:"codec,omitempty"`
	Source     string `json:"source,omitempty"`
	Input      int    `json:"input,omitempty"`
	DX         int    `json:"dx,omitempty"`
	DY         int    `json:"dy,omitempty"`
	Click      bool   `json:"click,omitempty"`
	Button     string `json:"button,omitempty"`
	Quality    int    `json:"quality,omitempty"`
	Bitrate    int    `json:"bitrate,omitempty"`
	Audio      bool   `json:"audio,omitempty"`
	On         bool   `json:"on,omitempty"`
	Transport  string `json:"transport,omitempty"`
	GPUSlices  bool   `json:"gpuSlices,omitempty"`
	GPUOptions string `json:"gpuOptions,omitempty"`
	X264Direct bool   `json:"x264Direct,omitempty"`
	TileMotion bool   `json:"tileMotion,omitempty"`
	Session    []byte `json:"session,omitempty"`
	Message    []byte `json:"message,omitempty"`

	CaptureTiming bool `json:"captureTiming,omitempty"`

	// Absolute pointer target in the TV's 1920x1080 UI coordinates.
	Absolute bool `json:"absolute,omitempty"`
	X        int  `json:"x,omitempty"`
	Y        int  `json:"y,omitempty"`

	// TV report options: "probe", optionally with "hw-encoder" (report.go).
	Report string `json:"report,omitempty"`
}

type Response struct {
	Error   string          `json:"error,omitempty"`
	Port    int             `json:"port,omitempty"`
	Message []byte          `json:"message,omitempty"`
	Data    json.RawMessage `json:"data,omitempty"`
}

func SendJSON(w io.Writer, value any) error {
	data, err := json.Marshal(value)
	if err != nil {
		return err
	}
	if len(data) > ControlLimit {
		return errors.New("control message too large")
	}
	size := binary.BigEndian.AppendUint32(nil, uint32(len(data)))
	_, err = w.Write(append(size, data...))
	return err
}

func ReadJSON(r io.Reader, value any) error {
	var header [4]byte
	if _, err := io.ReadFull(r, header[:]); err != nil {
		return err
	}
	size := binary.BigEndian.Uint32(header[:])
	if size == 0 || size > ControlLimit {
		return errors.New("invalid control message size")
	}
	data := make([]byte, size)
	if _, err := io.ReadFull(r, data); err != nil {
		return err
	}
	return json.Unmarshal(data, value)
}

type Identity struct {
	Key  ed25519.PrivateKey `json:"key"`
	Cert []byte             `json:"cert"`
}

func (id Identity) certificate() tls.Certificate {
	return tls.Certificate{Certificate: [][]byte{id.Cert}, PrivateKey: id.Key}
}

func (id Identity) Public() ed25519.PublicKey {
	return id.Key.Public().(ed25519.PublicKey)
}

func ReadState(path string, value any) error {
	data, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	return json.Unmarshal(data, value)
}

func WriteState(path string, value any) error {
	data, err := json.Marshal(value)
	if err != nil {
		return err
	}
	file, err := os.CreateTemp(filepath.Dir(path), ".state-")
	if err != nil {
		return err
	}
	defer os.Remove(file.Name())
	if _, err = file.Write(data); err == nil {
		err = file.Sync()
	}
	if closeErr := file.Close(); err == nil {
		err = closeErr
	}
	if err != nil {
		return err
	}
	return os.Rename(file.Name(), path)
}

func LoadIdentity(dir string) (Identity, error) {
	var id Identity
	if err := os.MkdirAll(dir, 0700); err != nil {
		return id, err
	}
	path := filepath.Join(dir, "identity.json")
	err := ReadState(path, &id)
	if err == nil {
		if len(id.Key) != ed25519.PrivateKeySize || len(id.Cert) == 0 {
			return id, errors.New("invalid stored identity")
		}
		return id, nil
	}
	if !os.IsNotExist(err) {
		return id, err
	}
	pub, key, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		return id, err
	}
	serial, err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
	if err != nil {
		return id, err
	}
	template := &x509.Certificate{
		SerialNumber: serial, NotBefore: time.Now().Add(-24 * time.Hour),
		NotAfter: time.Now().AddDate(20, 0, 0), KeyUsage: x509.KeyUsageDigitalSignature,
	}
	cert, err := x509.CreateCertificate(rand.Reader, template, template, pub, key)
	if err != nil {
		return id, err
	}
	id = Identity{Key: key, Cert: cert}
	// A concurrent first launch must not replace the identity used by its peer.
	tmp, err := os.MkdirTemp(dir, ".identity-")
	if err != nil {
		return id, err
	}
	defer os.RemoveAll(tmp)
	staged := filepath.Join(tmp, "identity.json")
	if err := WriteState(staged, id); err != nil {
		return id, err
	}
	if err := os.Link(staged, path); err != nil {
		if os.IsExist(err) {
			return LoadIdentity(dir)
		}
		return id, err
	}
	return id, nil
}

func PeerKey(state tls.ConnectionState) ed25519.PublicKey {
	if len(state.PeerCertificates) == 1 {
		key, _ := state.PeerCertificates[0].PublicKey.(ed25519.PublicKey)
		return key
	}
	return nil
}

// During pairing CPace authenticates the otherwise unknown certificate.
// Every other connection requires the exact public key established during pairing.
func TLSConfig(id Identity, alpn string, server bool, pinned ed25519.PublicKey) *tls.Config {
	config := &tls.Config{
		Certificates: []tls.Certificate{id.certificate()},
		NextProtos:   []string{alpn}, MinVersion: tls.VersionTLS13,
		SessionTicketsDisabled: true,
		InsecureSkipVerify:     !server, // VerifyConnection pins the paired public key.
		VerifyConnection: func(state tls.ConnectionState) error {
			key := PeerKey(state)
			if len(key) != ed25519.PublicKeySize || (len(pinned) != 0 && !bytes.Equal(key, pinned)) {
				return errors.New("unexpected woscap identity")
			}
			return nil
		},
	}
	if server {
		config.ClientAuth = tls.RequireAnyClientCert
	}
	return config
}

func Fingerprint(key []byte) string { return hex.EncodeToString(key) }

func Endpoint(ip, port string) string { return net.JoinHostPort(ip, port) }
