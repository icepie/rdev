package client

import (
	"encoding/json"
	"errors"
)

type nativeCuaSession struct{}

func newNativeCuaSession() (*nativeCuaSession, error) {
	return nil, errors.New("embedded CUA is unavailable in the Go client; use the official cua-driver CLI (skill cua-driver/CLI.md) or rdev-client-rs")
}

func (*nativeCuaSession) request(json.RawMessage) (json.RawMessage, error) {
	return nil, errors.New("embedded CUA is unavailable in the Go client; use the official cua-driver CLI (skill cua-driver/CLI.md) or rdev-client-rs")
}

func (*nativeCuaSession) close() {}

func nativeCuaAvailable() bool { return false }
