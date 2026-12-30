package a2mon

import (
	"errors"
	"fmt"
	"net"
	"testing"
	"time"
)

func readRequest(peer net.Conn) (*Frame, error) {
	var d Decoder
	var b [1]byte
	for {
		if _, err := peer.Read(b[:]); err != nil {
			return nil, err
		}
		if f := d.Feed(b[0]); f != nil {
			return f, nil
		}
	}
}

func TestBaudPrepareDoesNotRetryLostAck(t *testing.T) {
	host, peer := net.Pipe()
	defer host.Close()
	defer peer.Close()
	c := NewClient(host)
	c.Timeout = 20 * time.Millisecond
	result := make(chan error, 1)
	go func() {
		peer.SetDeadline(time.Now().Add(time.Second))
		f, err := readRequest(peer)
		if err != nil {
			result <- err
			return
		}
		if f.Cmd != CmdBaud || len(f.Payload) != 5 || f.Payload[0] != BaudPrepare {
			result <- fmt.Errorf("unexpected prepare request: %+v", f)
			return
		}
		peer.SetReadDeadline(time.Now().Add(80 * time.Millisecond))
		var b [1]byte
		_, err = peer.Read(b[:])
		if !isTimeout(err) {
			result <- fmt.Errorf("a second write followed a lost ACK: %v", err)
			return
		}
		result <- nil
	}()
	if _, err := c.Baud(BaudPrepare, [4]byte{1, 2, 3, 4}); err == nil {
		t.Fatal("accepted prepare without ACK")
	}
	if err := <-result; err != nil {
		t.Fatal(err)
	}
}

func TestExitAndRestoreSwitchesBeforeWaitingForPrompt(t *testing.T) {
	host, peer := net.Pipe()
	defer host.Close()
	defer peer.Close()
	c := NewClient(host)
	c.Timeout = time.Second
	switched := make(chan struct{})
	result := make(chan error, 1)
	go func() {
		peer.SetDeadline(time.Now().Add(time.Second))
		f, err := readRequest(peer)
		if err != nil {
			result <- err
			return
		}
		if f.Cmd != CmdExit {
			result <- fmt.Errorf("unexpected exit request: %+v", f)
			return
		}
		if _, err = peer.Write(Encode(f.Seq, f.Cmd|0x80, []byte{StOK})); err != nil {
			result <- err
			return
		}
		select {
		case <-switched:
		case <-time.After(time.Second):
			result <- errors.New("host never restored its baud")
			return
		}
		_, err = peer.Write([]byte{0x8d, 0x8a, 0xdd})
		result <- err
	}()
	if err := c.ExitAndRestore(func() error { close(switched); return nil }); err != nil {
		t.Fatal(err)
	}
	if err := <-result; err != nil {
		t.Fatal(err)
	}
}
