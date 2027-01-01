package client

import (
	"context"
	"log"
	"os"
	"strings"
	"time"

	"rdev/internal/protocol"
	"rdev/internal/updater"
)

func (c *Client) updaterAppOrDefault() string {
	if app := strings.TrimSpace(c.updaterApp); app != "" {
		return app
	}
	return "client"
}

func (c *Client) canonicalRestartArgs() []string {
	args := []string{"--server", c.serverURL}
	if id := strings.TrimSpace(c.requestedID); id != "" {
		args = append(args, "--id", id)
	} else if id := strings.TrimSpace(c.clientID); id != "" {
		args = append(args, "--id", id)
	}
	if c.password != "" {
		args = append(args, "--password", c.password)
	}
	if name := strings.TrimSpace(c.displayName); name != "" {
		args = append(args, "--display-name", name)
	}
	if sh := strings.TrimSpace(c.shell); sh != "" {
		args = append(args, "--shell", sh)
	}
	return args
}

func (c *Client) handleClientUpdate(msg *protocol.Message) {
	if msg == nil {
		return
	}
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Minute)
	defer cancel()

	cfg := updater.Config{
		App:     c.updaterAppOrDefault(),
		Version: c.version,
		Enabled: true,
	}
	serverBaseURL := strings.TrimSpace(msg.UpdateServerURL)
	regURL, regServerOnly := c.UpdateServerTarget()
	if serverBaseURL == "" {
		serverBaseURL = regURL
	}
	opts := updater.Options{
		TargetVersion: msg.UpdateTarget,
		TargetFlavor:  msg.UpdateFlavor,
		ServerBaseURL: serverBaseURL,
		ServerOnly:    msg.ServerUpdateOnly || regServerOnly,
	}

	res, err := updater.CheckAndApplyWithOptions(ctx, cfg, opts)
	out := &protocol.ClientUpdateResult{
		Status:         res.Status,
		CurrentVersion: res.CurrentVersion,
		TargetVersion:  res.TargetVersion,
		TargetFlavor:   res.TargetFlavor,
		Message:        res.Message,
	}
	if err != nil {
		if out.Status == "" {
			out.Status = "error"
		}
		if out.Message == "" {
			out.Message = err.Error()
		}
		log.Printf("remote update failed: %v", err)
	}

	_ = c.send(&protocol.Message{
		Type:               protocol.MsgClientUpdateResult,
		RequestID:          msg.RequestID,
		ClientUpdateResult: out,
	})

	if res.Updated {
		log.Printf("remote update applied (%s -> %s, flavor=%s); restarting client", res.CurrentVersion, res.TargetVersion, res.TargetFlavor)
		time.Sleep(500 * time.Millisecond)
		c.releaseInstanceLock()
		restartArgs := os.Args[1:]
		if res.TargetFlavor != "" && res.TargetFlavor != "go" {
			restartArgs = c.canonicalRestartArgs()
		}
		if restartErr := updater.RestartWithArgs(res.ExecutablePath, restartArgs); restartErr != nil {
			log.Printf("remote update restart failed: %v", restartErr)
		}
	}
}
