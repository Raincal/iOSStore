// SPDX-License-Identifier: MIT
//
// iosstore-mint makes the 16-byte iPhone key for an Apple account by running
// ipadecrypt's credential minting against a jailbroken iPhone over SSH.
//
// build-minter.sh copies this file into a pinned ipadecrypt checkout (as
// cmd/iosstore-mint) so it can use ipadecrypt's internal credmint package,
// with device.go standing in for the settings types credmint needs.
//
// Input, one JSON object on stdin:
//
//	{"host": "...", "port": 22, "user": "mobile", "password": "...", "dsid": "..."}
//
// Output, JSON lines on stdout: {"step": "...", "detail": "..."} as each step
// starts, then {"credential": "<32 hex chars>"} on success, otherwise
// {"error": "..."} and exit status 1.
package main

import (
	"context"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"os/signal"
	"syscall"
	"time"

	"github.com/londek/ipadecrypt/internal/credmint"
	config "github.com/londek/ipadecrypt/internal/iosstoredevice"
)

type request struct {
	Host     string `json:"host"`
	Port     int    `json:"port"`
	User     string `json:"user"`
	Password string `json:"password"`
	DSID     string `json:"dsid"`
}

type response struct {
	Step       string `json:"step,omitempty"`
	Detail     string `json:"detail,omitempty"`
	Credential string `json:"credential,omitempty"`
	Error      string `json:"error,omitempty"`
}

func reply(r response) {
	_ = json.NewEncoder(os.Stdout).Encode(r)
	if r.Error != "" {
		os.Exit(1)
	}
}

func main() {
	data, err := io.ReadAll(io.LimitReader(os.Stdin, 64*1024))
	if err != nil {
		reply(response{Error: fmt.Sprintf("read request: %v", err)})
	}

	var req request
	if err := json.Unmarshal(data, &req); err != nil {
		reply(response{Error: fmt.Sprintf("parse request: %v", err)})
	}

	if req.Host == "" {
		reply(response{Error: "no iPhone address given"})
	}

	if req.User == "" {
		req.User = "mobile"
	}

	dev := config.Device{
		Host: req.Host,
		Port: req.Port,
		User: req.User,
		Auth: config.DeviceAuth{Kind: "password", Password: req.Password},
	}

	// Stop cleanly when the app cancels, so credmint still tidies up the iPhone.
	// If SSH cleanup stalls (for example, the iPhone left Wi-Fi), exit anyway.
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	ctx, cancel := context.WithTimeout(ctx, 10*time.Minute)
	defer cancel()

	finished := make(chan struct{})
	defer close(finished)
	go func() {
		select {
		case <-ctx.Done():
			select {
			case <-finished:
			case <-time.After(8 * time.Second):
				os.Exit(130)
			}
		case <-finished:
		}
	}()

	credmint.Progress = func(step, detail string) {
		_ = json.NewEncoder(os.Stdout).Encode(response{Step: step, Detail: detail})
	}

	credential, err := credmint.Mint(ctx, dev, req.DSID, false)
	if err != nil {
		reply(response{Error: err.Error()})
	}

	reply(response{Credential: hex.EncodeToString(credential)})
}
