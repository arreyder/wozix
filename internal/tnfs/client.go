// Package tnfs is a minimal TNFS (UDP) client: enough to verify what a
// FujiNet will see from our tnfsd -- mount, list, and read files.
//
// Wire format: FujiNetWIFI/tnfsd tnfs-protocol.md. Every request carries
// a 4-byte header (connection id LE16, sequence, command); responses echo
// it and add a status byte. One request is in flight at a time.
package tnfs

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"net"
	"time"
)

const (
	cmdMount    = 0x00
	cmdUmount   = 0x01
	cmdOpenDir  = 0x10
	cmdReadDir  = 0x11
	cmdCloseDir = 0x12
	cmdOpen     = 0x29
	cmdRead     = 0x21
	cmdClose    = 0x23

	statusOK  = 0x00
	statusEOF = 0x21

	oRDONLY = 0x0001
	maxRead = 512 // stay well inside a 532-byte TNFS datagram
)

// Error is a non-zero TNFS status.
type Error struct {
	Cmd    byte
	Status byte
}

func (e *Error) Error() string { return fmt.Sprintf("tnfs cmd %#02x: status %#02x", e.Cmd, e.Status) }

// Client is one mounted session.
type Client struct {
	conn    net.Conn
	id      uint16
	seq     byte
	Version uint16
	Timeout time.Duration
	Retries int
}

// Mount dials addr (host:port, UDP) and mounts path anonymously.
func Mount(addr, path string) (*Client, error) {
	conn, err := net.Dial("udp", addr)
	if err != nil {
		return nil, err
	}
	c := &Client{conn: conn, Timeout: time.Second, Retries: 3}
	req := []byte{0x02, 0x01} // protocol version 1.2 (LSB minor, MSB major)
	req = append(append(req, path...), 0, 0, 0)
	resp, err := c.do(cmdMount, req)
	if err != nil {
		conn.Close()
		return nil, err
	}
	if len(resp) >= 2 {
		c.Version = binary.LittleEndian.Uint16(resp)
	}
	return c, nil
}

// do sends one command and returns the payload after the status byte.
func (c *Client) do(cmd byte, body []byte) ([]byte, error) {
	c.seq++
	pkt := make([]byte, 4, 4+len(body))
	binary.LittleEndian.PutUint16(pkt, c.id)
	pkt[2], pkt[3] = c.seq, cmd
	pkt = append(pkt, body...)
	buf := make([]byte, 1024)
	for attempt := 0; attempt <= c.Retries; attempt++ {
		if _, err := c.conn.Write(pkt); err != nil {
			return nil, err
		}
		c.conn.SetReadDeadline(time.Now().Add(c.Timeout))
		for {
			n, err := c.conn.Read(buf)
			if err != nil {
				var ne net.Error
				if errors.As(err, &ne) && ne.Timeout() {
					break // retransmit with the same sequence number
				}
				return nil, err
			}
			if n < 5 || buf[2] != c.seq || buf[3] != cmd {
				continue // stale or foreign datagram
			}
			respID := binary.LittleEndian.Uint16(buf)
			if cmd != cmdMount && respID != c.id {
				continue // wrong session id
			}
			if cmd == cmdMount {
				c.id = respID
			}
			if buf[4] != statusOK {
				return nil, &Error{Cmd: cmd, Status: buf[4]}
			}
			return append([]byte(nil), buf[5:n]...), nil
		}
	}
	return nil, fmt.Errorf("tnfs cmd %#02x: no response after %d attempts", cmd, c.Retries+1)
}

// ReadFile returns the whole content of path on the mounted filesystem.
func (c *Client) ReadFile(path string) ([]byte, error) {
	open := []byte{byte(oRDONLY), byte(oRDONLY >> 8), 0, 0}
	resp, err := c.do(cmdOpen, append(append(open, path...), 0))
	if err != nil {
		return nil, err
	}
	if len(resp) < 1 {
		return nil, errors.New("tnfs open: short response")
	}
	fd := resp[0]
	defer c.do(cmdClose, []byte{fd})
	var out bytes.Buffer
	for {
		req := []byte{fd, 0, 0}
		binary.LittleEndian.PutUint16(req[1:], maxRead)
		resp, err := c.do(cmdRead, req)
		var te *Error
		if errors.As(err, &te) && te.Status == statusEOF {
			return out.Bytes(), nil
		}
		if err != nil {
			return nil, err
		}
		if len(resp) < 2 {
			return nil, errors.New("tnfs read: short response")
		}
		n := int(binary.LittleEndian.Uint16(resp))
		if n == 0 || len(resp) < 2+n {
			if n == 0 {
				return out.Bytes(), nil
			}
			return nil, errors.New("tnfs read: truncated datagram")
		}
		out.Write(resp[2 : 2+n])
	}
}

// ReadDir lists the names in a directory (including . and ..).
func (c *Client) ReadDir(path string) ([]string, error) {
	resp, err := c.do(cmdOpenDir, append([]byte(path), 0))
	if err != nil {
		return nil, err
	}
	if len(resp) < 1 {
		return nil, errors.New("tnfs opendir: short response")
	}
	h := resp[0]
	defer c.do(cmdCloseDir, []byte{h})
	var names []string
	for {
		resp, err := c.do(cmdReadDir, []byte{h})
		var te *Error
		if errors.As(err, &te) && te.Status == statusEOF {
			return names, nil
		}
		if err != nil {
			return nil, err
		}
		if len(resp) == 0 {
			return nil, errors.New("tnfs readdir: short response")
		}
		names = append(names, string(bytes.TrimRight(resp, "\x00")))
	}
}

// Close unmounts and releases the socket.
func (c *Client) Close() error {
	_, err := c.do(cmdUmount, nil)
	c.conn.Close()
	return err
}
