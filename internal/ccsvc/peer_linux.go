//go:build linux

package ccsvc

import (
	"context"
	"net"
	"syscall"

	"golang.org/x/sys/unix"
)

// watchPeerDisconnect monitors conn for peer TCP reset/hangup (POLLERR|POLLHUP)
// after the request has been read. It intentionally does NOT treat POLLRDHUP /
// TCP half-close (CloseWrite / shutdown(SHUT_WR)) as a disconnect, because A2CC
// v1 clients (apps/maux/cc.c and service_test.go) half-close their write side
// immediately after REC_REQ_END while waiting to read the response.
//
// When a peer aborts the connection (RST / closed pipe), cancel is invoked
// promptly so queued or active sandboxed compilations release resources.
func watchPeerDisconnect(conn net.Conn, cancel context.CancelFunc) func() {
	sc, ok := conn.(syscall.Conn)
	if !ok {
		return func() {}
	}
	raw, err := sc.SyscallConn()
	if err != nil {
		return func() {}
	}
	stopCh := make(chan struct{})
	doneCh := make(chan struct{})
	go func() {
		defer close(doneCh)
		for {
			select {
			case <-stopCh:
				return
			default:
			}
			var revents int16
			var pollErr error
			ctrlErr := raw.Control(func(fd uintptr) {
				fds := []unix.PollFd{{Fd: int32(fd), Events: 0}}
				n, err := unix.Poll(fds, 50)
				if err != nil && err != unix.EINTR {
					pollErr = err
					return
				}
				if n > 0 {
					revents = fds[0].Revents
				}
			})
			if ctrlErr != nil || pollErr != nil || revents&(unix.POLLERR|unix.POLLHUP|unix.POLLNVAL) != 0 {
				cancel()
				return
			}
		}
	}()
	return func() {
		close(stopCh)
		<-doneCh
	}
}
