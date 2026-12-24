package client

import "rdev/internal/deviceidentity"

func DefaultClientID(server string) (string, error) {
	return deviceidentity.DefaultClientID(server)
}
