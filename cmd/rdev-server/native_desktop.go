package main

import (
	"encoding/json"
	"errors"
	"os"

	"rdev/internal/server"
)

func nativeDesktopICEFromEnv() (server.NativeDesktopICEConfig, error) {
	config := server.NativeDesktopICEConfig{
		TurnURL:          os.Getenv("RDEV_NX_TURN_URL"),
		TurnSharedSecret: os.Getenv("RDEV_NX_TURN_SHARED_SECRET"),
	}
	raw := os.Getenv("RDEV_NX_DEVICE_TURN_URLS")
	if raw == "" {
		return config, nil
	}
	if err := json.Unmarshal([]byte(raw), &config.DeviceTurnURLs); err != nil {
		return config, errors.New("RDEV_NX_DEVICE_TURN_URLS must be a JSON object of device IDs and TURN URLs")
	}
	config.DeviceTurnSecret = os.Getenv("RDEV_NX_DEVICE_TURN_SHARED_SECRET")
	if config.DeviceTurnSecret == "" {
		return config, errors.New("RDEV_NX_DEVICE_TURN_SHARED_SECRET is required with RDEV_NX_DEVICE_TURN_URLS")
	}
	return config, nil
}
