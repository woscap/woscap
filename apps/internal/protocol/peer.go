package protocol

type Peer struct {
	Name string `json:"name"`
	Key  []byte `json:"key"`
}
