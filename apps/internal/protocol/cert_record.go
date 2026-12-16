package protocol

// certRecord is what a browser stores: a certificate's hash and validity,
// signed by the TV's identity.
type CertRecord struct {
	Hash      Base64URL `json:"hash"`
	NotBefore int64     `json:"notBefore"`
	NotAfter  int64     `json:"notAfter"`
	Signature Base64URL `json:"signature"`
}
