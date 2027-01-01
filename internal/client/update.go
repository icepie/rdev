package client

import (
	"context"
	"log"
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
		log.Printf("remote update applied (%s -> %s); restarting client", res.CurrentVersion, res.TargetVersion)
		time.Sleep(300 * time.Millisecond)
		c.releaseInstanceLock()
		if restartErr := updater.RestartSelf(); restartErr != nil {
			log.Printf("remote update restart failed: %v", restartErr)
		}
	}
}
