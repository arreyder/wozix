//go:build linux

package main

import (
	"fmt"
	"os"
	"unsafe"

	"syscall"
)

// openTUN creates (or attaches to) a TUN interface with IFF_TUN|IFF_NO_PI, so
// reads and writes are bare IPv4 datagrams. It needs CAP_NET_ADMIN; the
// zero-root peer mode is the default when -tun is empty.
//
// The interface is brought up by the caller (see scripts/a2slipd-nat-helper.sh):
//
//	ip addr add 198.51.100.1/24 dev a2slip
//	ip link set a2slip up
func openTUN(name string) (*os.File, error) {
	fd, err := syscall.Open("/dev/net/tun", syscall.O_RDWR, 0)
	if err != nil {
		return nil, fmt.Errorf("open /dev/net/tun: %w (is the tun module loaded?)", err)
	}
	var ifr [syscall.IFNAMSIZ + 64]byte
	copy(ifr[:syscall.IFNAMSIZ-1], name)
	// ifr_flags sits right after the name field in struct ifreq.
	*(*uint16)(unsafe.Pointer(&ifr[syscall.IFNAMSIZ])) = syscall.IFF_TUN | syscall.IFF_NO_PI
	if _, _, errno := syscall.Syscall(syscall.SYS_IOCTL, uintptr(fd), uintptr(syscall.TUNSETIFF),
		uintptr(unsafe.Pointer(&ifr[0]))); errno != 0 {
		syscall.Close(fd)
		return nil, fmt.Errorf("TUNSETIFF %s: %w", name, errno)
	}
	return os.NewFile(uintptr(fd), "/dev/net/tun"), nil
}
