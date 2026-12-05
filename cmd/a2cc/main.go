// Command a2cc is the Linux-hosted remote cross-compilation service and build
// inspection/comparison CLI for maux on the Apple IIe.
//
//	a2cc serve   [-listen 127.0.0.1:7700] [-cache DIR] [-shared-root DIR] [-timeout 30s] [-jobs 4]
//	a2cc exec    -req FILE -resp FILE [-cache DIR] [-shared-root DIR]
//	a2cc list    [-cache DIR]
//	a2cc inspect [-cache DIR] <build-id>
//	a2cc compare [-cache DIR] <build-id-1> <build-id-2>
package main

import (
	"context"
	"encoding/json"
	"flag"
	"fmt"
	"net"
	"os"
	"os/signal"
	"path/filepath"
	"syscall"
	"time"

	"apple2-lab/internal/ccsvc"
)

func repoRoot() string {
	dir, _ := os.Getwd()
	for {
		if _, err := os.Stat(filepath.Join(dir, "go.mod")); err == nil {
			return dir
		}
		parent := filepath.Dir(dir)
		if parent == dir {
			return "."
		}
		dir = parent
	}
}

func usage() {
	fmt.Fprintln(os.Stderr, "usage: a2cc <serve|exec|list|inspect|compare> [flags]")
	os.Exit(2)
}

func main() {
	if len(os.Args) < 2 {
		usage()
	}
	root := repoRoot()
	defCache := filepath.Join(root, "build", "a2cc-cache")

	switch os.Args[1] {
	case "serve":
		fs := flag.NewFlagSet("serve", flag.ExitOnError)
		listen := fs.String("listen", "127.0.0.1:7700", "TCP listen address (loopback recommended)")
		cacheDir := fs.String("cache", defCache, "content-addressed build cache directory")
		tempDir := fs.String("temp-dir", "", "dedicated temporary job workspace directory (default <cache>/.jobs; swept on startup)")
		sharedRoot := fs.String("shared-root", "", "optional shared filesystem root for direct binary publication")
		timeout := fs.Duration("timeout", 30*time.Second, "per-job compile timeout")
		readTimeout := fs.Duration("read-timeout", 15*time.Second, "max duration to receive a TCP request")
		jobs := fs.Int("jobs", 4, "max concurrent compiles")
		maxQueue := fs.Int("max-queue", 16, "max queued unique compile requests waiting behind -jobs (-1 for no queue)")
		maxConns := fs.Int("max-conns", 0, "max concurrent TCP connections (0 = default max(2*(jobs+max-queue), 32))")
		maxCacheBytes := fs.Int64("max-cache-bytes", ccsvc.DefaultMaxCacheBytes, "max build cache size in bytes (-1 for unbounded)")
		maxCacheEntries := fs.Int("max-cache-entries", ccsvc.DefaultMaxCacheEntries, "max build cache entries (-1 for unbounded)")
		fs.Parse(os.Args[2:])
		jobTmp := *tempDir
		if jobTmp == "" {
			jobTmp = filepath.Join(*cacheDir, ".jobs")
		}

		svc, err := ccsvc.New(ccsvc.Config{
			Root: root, CacheDir: *cacheDir, TempDir: jobTmp, SharedRoot: *sharedRoot,
			MaxCacheBytes: *maxCacheBytes, MaxCacheEntries: *maxCacheEntries,
			Timeout: *timeout, ReadTimeout: *readTimeout,
			MaxJobs: *jobs, MaxQueue: *maxQueue, MaxConns: *maxConns,
		})
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		defer svc.Close()
		l, err := net.Listen("tcp4", *listen)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		fmt.Printf("a2cc listening on tcp://%s (sdk=%s cache=%s sandbox=bwrap+prlimit jobs=%d queue=%d conns=%d cache_max=%dB/%d)\n",
			l.Addr().String(), svc.SDKHash(), *cacheDir, svc.MaxJobs(), svc.MaxQueue(), svc.MaxConns(), svc.MaxCacheBytes(), svc.MaxCacheEntries())
		ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
		defer cancel()
		if err := svc.Serve(ctx, l); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}

	case "exec":
		fs := flag.NewFlagSet("exec", flag.ExitOnError)
		reqPath := fs.String("req", "", "A2CC v1 request file")
		respPath := fs.String("resp", "", "A2CC v1 response output file")
		cacheDir := fs.String("cache", defCache, "build cache directory")
		sharedRoot := fs.String("shared-root", "", "optional shared filesystem root")
		fs.Parse(os.Args[2:])
		if *reqPath == "" || *respPath == "" {
			fmt.Fprintln(os.Stderr, "a2cc exec: -req and -resp are required")
			os.Exit(2)
		}
		svc, err := ccsvc.New(ccsvc.Config{Root: root, CacheDir: *cacheDir, SharedRoot: *sharedRoot})
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		in, err := os.Open(*reqPath)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		defer in.Close()
		out, err := os.Create(*respPath)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		if err := svc.HandleStream(context.Background(), in, out); err != nil {
			out.Close()
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		if err := out.Close(); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}

	case "list":
		fs := flag.NewFlagSet("list", flag.ExitOnError)
		cacheDir := fs.String("cache", defCache, "build cache directory")
		fs.Parse(os.Args[2:])
		metas, err := ccsvc.ListBuildMetas(*cacheDir)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		fmt.Printf("%-16s  %-8s  %-4s  %6s  %6s  %4s  %s\n", "BUILD_ID", "COMPILER", "OPT", "RAW_B", "ZX02_B", "EXIT", "OUT")
		for _, m := range metas {
			fmt.Printf("%-16s  %-8s  %-4s  %6d  %6d  %4d  %s\n",
				m.BuildID, m.Compiler, m.Opt, m.RawSize, m.ZX02Size, m.ExitCode, m.OutName)
		}

	case "inspect":
		fs := flag.NewFlagSet("inspect", flag.ExitOnError)
		cacheDir := fs.String("cache", defCache, "build cache directory")
		fs.Parse(os.Args[2:])
		if fs.NArg() != 1 {
			fmt.Fprintln(os.Stderr, "usage: a2cc inspect [-cache DIR] <build-id>")
			os.Exit(2)
		}
		m, err := ccsvc.LoadBuildMeta(*cacheDir, fs.Arg(0))
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		b, _ := json.MarshalIndent(m, "", "  ")
		fmt.Println(string(b))

	case "compare":
		fs := flag.NewFlagSet("compare", flag.ExitOnError)
		cacheDir := fs.String("cache", defCache, "build cache directory")
		fs.Parse(os.Args[2:])
		if fs.NArg() != 2 {
			fmt.Fprintln(os.Stderr, "usage: a2cc compare [-cache DIR] <id1> <id2>")
			os.Exit(2)
		}
		m1, err := ccsvc.LoadBuildMeta(*cacheDir, fs.Arg(0))
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		m2, err := ccsvc.LoadBuildMeta(*cacheDir, fs.Arg(1))
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		fmt.Printf("| Metric | %s (%s %s) | %s (%s %s) |\n", m1.BuildID, m1.Compiler, m1.Opt, m2.BuildID, m2.Compiler, m2.Opt)
		fmt.Printf("|---|---:|---:|\n")
		fmt.Printf("| Raw BIN size | %d B | %d B |\n", m1.RawSize, m2.RawSize)
		fmt.Printf("| ZX02-4K wire size | %d B (%.1f%%) | %d B (%.1f%%) |\n",
			m1.ZX02Size, 100*float64(m1.ZX02Size)/float64(max(m1.RawSize, 1)),
			m2.ZX02Size, 100*float64(m2.ZX02Size)/float64(max(m2.RawSize, 1)))
		fmt.Printf("| Compile time | %d ms | %d ms |\n", m1.CompileMS, m2.CompileMS)
		fmt.Printf("| SDK hash | %s | %s |\n", m1.SDKHash, m2.SDKHash)
		fmt.Printf("| Symbol file | %s | %s |\n", m1.SymbolFile, m2.SymbolFile)
		fmt.Printf("| SHA-256 | %s | %s |\n", m1.SHA256[:16]+"...", m2.SHA256[:16]+"...")

	default:
		usage()
	}
}
