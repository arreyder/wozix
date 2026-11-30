package netgw

import (
	"bytes"
	"net/http"
	"net/http/httptest"
	"testing"

	"apple2-lab/internal/a2mon"
)

func reply(t *testing.T, d *Device, seq, cmd byte, p []byte) (byte, []byte) {
	t.Helper()
	var dec a2mon.Decoder
	for _, b := range d.Handle(&a2mon.Frame{Seq: seq, Cmd: cmd, Payload: p}) {
		if f := dec.Feed(b); f != nil {
			if f.Cmd != cmd|0x80 || f.Seq != seq {
				t.Fatalf("reply cmd %x seq %d", f.Cmd, f.Seq)
			}
			return f.Payload[0], f.Payload[1:]
		}
	}
	t.Fatal("no reply frame")
	return 0, nil
}

func TestHTTPGetLikeFujiNet(t *testing.T) {
	body := bytes.Repeat([]byte("0123456789"), 60) // 600 bytes: three READs
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/hello" {
			http.NotFound(w, r)
			return
		}
		w.Write(body)
	}))
	defer srv.Close()
	d := &Device{}
	if st, _ := reply(t, d, 1, CmdOpen, append([]byte{4, 0}, "N:"+srv.URL+"/hello"...)); st != StSuccess {
		t.Fatalf("open status %d", st)
	}
	st, s := reply(t, d, 2, CmdStatus, nil)
	if st != StSuccess || int(s[0])|int(s[1])<<8 != 600 || s[2] != 1 || s[3] != StSuccess {
		t.Fatalf("status %d % x", st, s)
	}
	var got []byte
	for seq := byte(3); ; seq++ {
		st, data := reply(t, d, seq, CmdRead, []byte{0, 1}) // ask 256
		if st == StEOF {
			break
		}
		if st != StSuccess || len(data) > MaxRead {
			t.Fatalf("read status %d len %d", st, len(data))
		}
		got = append(got, data...)
	}
	if !bytes.Equal(got, body) {
		t.Fatalf("body %d bytes", len(got))
	}
	if _, s := reply(t, d, 20, CmdStatus, nil); s[0]|s[1] != 0 || s[3] != StEOF {
		t.Fatalf("drained status % x", s)
	}
	// a repeated sequence number replays, it does not read again
	first := d.Handle(&a2mon.Frame{Seq: 30, Cmd: CmdStatus})
	again := d.Handle(&a2mon.Frame{Seq: 30, Cmd: CmdClose})
	if !bytes.Equal(first, again) || !d.open {
		t.Fatal("duplicate sequence number was executed")
	}
	if st, _ := reply(t, d, 31, CmdClose, nil); st != StSuccess {
		t.Fatal("close")
	}
	if st, _ := reply(t, d, 32, CmdRead, []byte{1, 0}); st != StNotConnected {
		t.Fatalf("read after close: %d", st)
	}
	if st, _ := reply(t, d, 33, CmdOpen, append([]byte{4, 0}, "N:"+srv.URL+"/nope"...)); st != StFileNotFound {
		t.Fatalf("404 -> %d", st)
	}
	if st, _ := reply(t, d, 34, CmdOpen, append([]byte{4, 0}, "N:TNFS://host/x"...)); st != StInvalidDevspec {
		t.Fatalf("non-HTTP devicespec -> %d", st)
	}
}
