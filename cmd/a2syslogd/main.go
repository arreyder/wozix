// Command a2syslogd is a small RFC 3164 UDP syslog collector for Apple II
// lab use. It listens for "<pri>..." datagrams (the timestamp is optional,
// since an Apple IIe may lack an RTC), stamps host UTC receipt time, and
// appends JSONL (plus optional human-readable lines) to the output file.
//
//	a2syslogd -listen 127.0.0.1:1514 -out syslog.jsonl [-human] [-stdout]
package main

import (
	"context"
	"flag"
	"fmt"
	"io"
	"os"
	"os/signal"
	"syscall"

	"apple2-lab/internal/syslogd"
)

func main() {
	listen := flag.String("listen", "127.0.0.1:1514", "UDP address to listen on (use 0.0.0.0:514 for the standard port)")
	out := flag.String("out", "syslogd.jsonl", "output file (JSONL, appended)")
	human := flag.Bool("human", false, "also append human-readable lines to the output file")
	stdout := flag.Bool("stdout", false, "also print human-readable lines to stdout")
	tz := flag.String("tz", os.Getenv("TZ"), "POSIX TZ for human timestamps (JSONL stays UTC)")
	flag.Parse()

	if err := syslogd.SetTZ(*tz); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}

	var mirror io.Writer
	if *stdout {
		mirror = os.Stdout
	}
	srv, err := syslogd.New(*listen, *out, *human, mirror)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	fmt.Printf("a2syslogd: listening on %s -> %s\n", srv.Addr(), *out)
	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()
	if err := srv.Run(ctx); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	st := srv.Stats()
	fmt.Fprintf(os.Stderr, "a2syslogd: shutdown received=%d logged=%d dropped=%d malformed=%d\n",
		st.Received, st.Logged, st.Dropped, st.Malformed)
}
