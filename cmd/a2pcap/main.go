// a2pcap captures every frame on one network interface into a pcap file
// (AF_PACKET, no libpcap). emu-run.sh -U runs it inside the container on
// the TAP that carries the emulated Uthernet (scripts/net-probe.sh), so
// the image needs no tcpdump; read the file with tcpdump -r on the host.
//
//	a2pcap IFACE OUT.pcap SECONDS
package main

import (
	"encoding/binary"
	"net"
	"os"
	"strconv"
	"syscall"
	"time"
)

func htons(v uint16) uint16 { return v<<8 | v>>8 }

func main() {
	ifname, out := os.Args[1], os.Args[2]
	secs, _ := strconv.Atoi(os.Args[3])
	var ifi *net.Interface
	for i := 0; i < 100; i++ { // the TAP may not exist yet
		if x, err := net.InterfaceByName(ifname); err == nil {
			ifi = x
			break
		}
		time.Sleep(100 * time.Millisecond)
	}
	if ifi == nil {
		panic("no interface " + ifname)
	}
	fd, err := syscall.Socket(syscall.AF_PACKET, syscall.SOCK_RAW, int(htons(syscall.ETH_P_ALL)))
	if err != nil {
		panic(err)
	}
	if err := syscall.Bind(fd, &syscall.SockaddrLinklayer{Protocol: htons(syscall.ETH_P_ALL), Ifindex: ifi.Index}); err != nil {
		panic(err)
	}
	tv := syscall.Timeval{Sec: 1}
	syscall.SetsockoptTimeval(fd, syscall.SOL_SOCKET, syscall.SO_RCVTIMEO, &tv)
	f, err := os.Create(out)
	if err != nil {
		panic(err)
	}
	hdr := make([]byte, 24)
	binary.LittleEndian.PutUint32(hdr[0:], 0xa1b2c3d4)
	binary.LittleEndian.PutUint16(hdr[4:], 2)
	binary.LittleEndian.PutUint16(hdr[6:], 4)
	binary.LittleEndian.PutUint32(hdr[16:], 65535)
	binary.LittleEndian.PutUint32(hdr[20:], 1) // Ethernet
	f.Write(hdr)
	buf := make([]byte, 65536)
	end := time.Now().Add(time.Duration(secs) * time.Second)
	for time.Now().Before(end) {
		n, _, err := syscall.Recvfrom(fd, buf, 0)
		if err != nil || n <= 0 {
			continue
		}
		now := time.Now()
		rec := make([]byte, 16)
		binary.LittleEndian.PutUint32(rec[0:], uint32(now.Unix()))
		binary.LittleEndian.PutUint32(rec[4:], uint32(now.Nanosecond()/1000))
		binary.LittleEndian.PutUint32(rec[8:], uint32(n))
		binary.LittleEndian.PutUint32(rec[12:], uint32(n))
		f.Write(rec)
		f.Write(buf[:n])
		f.Sync()
	}
}
