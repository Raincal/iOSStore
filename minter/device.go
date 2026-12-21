// SPDX-License-Identifier: MIT
//
// Package iosstoredevice holds the SSH device settings that ipadecrypt's
// credmint package takes. It matches the fields of ipadecrypt's
// config.Device and config.DeviceAuth that credmint reads.
package iosstoredevice

type Device struct {
	Host string
	Port int
	User string
	Auth DeviceAuth
	UDID string
	USB  bool
}

type DeviceAuth struct {
	Kind          string
	Password      string
	KeyPath       string
	KeyPassphrase string
}
