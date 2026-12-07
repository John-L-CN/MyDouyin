package core

import "net"

// This file is the console port's part of the core: the pieces a core that
// serves another device on the LAN needs, which the Android TV app (one
// process, loopback only) never asks for. cmd/switchcore starts such a core;
// the Switch client in switch/ speaks to it.

// advertiseURL turns a listener address into the URL a client should use:
// a listener on every interface reports the address of the interface the
// default route leaves by, since "0.0.0.0" and "[::]" are not dialable.
func advertiseURL(addr string) string {
	if host, port, err := net.SplitHostPort(addr); err == nil {
		if ip := net.ParseIP(host); ip == nil || ip.IsUnspecified() {
			addr = net.JoinHostPort(lanIP(), port)
		}
	}
	return "http://" + addr
}

func firstNonEmpty(values ...string) string {
	for _, v := range values {
		if v != "" {
			return v
		}
	}
	return ""
}
