package protocol

import (
	"errors"
	"io"
)

func ReadResponse(conn io.Reader) (Response, error) {
	var reply Response
	err := ReadJSON(conn, &reply)
	if err == nil && reply.Error != "" {
		err = errors.New(reply.Error)
	}
	return reply, err
}
