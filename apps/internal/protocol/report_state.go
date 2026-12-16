package protocol

import "time"

type ReportState struct {
	State string `json:"state"` // idle, running, done or failed
	Step  string `json:"step,omitempty"`
	Text  string `json:"text,omitempty"`
	Error string `json:"error,omitempty"`
}

const ReportTimeout = 5 * time.Minute // every check may use its full time limit
