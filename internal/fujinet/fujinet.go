// Package fujinet drives a FujiNet's web API to point a host slot at our
// TNFS server and mount published images.
//
// Endpoints and parameters are taken from FujiNetWIFI/fujinet-firmware
// lib/http/mgHttpService.cpp + httpServiceBrowse.cpp at 6912b45 (read
// 2026-11-29); NOT yet exercised against a physical FujiNet:
//
//	POST /hosts?hostslot=H&hostname=NAME           set TNFS host slot H (0-7)
//	GET  /mount?hostslot=H&deviceslot=D&mode=M&filename=PATH   M: 1 read, 2 write
//	GET  /unmount?deviceslot=D                     eject
//
// The firmware answers 200 in both cases and signals errors by serving
// error_page.html with <li> items, so Mount/Eject inspect the body.
package fujinet

import (
	"context"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"regexp"
	"strconv"
	"strings"
	"time"
)

// Client talks to one FujiNet.
type Client struct {
	Base string // e.g. http://fujinet.local
	HTTP *http.Client
}

// New returns a client with a short timeout (the ESP32 is slow but local).
func New(base string) *Client {
	return &Client{Base: strings.TrimRight(base, "/"), HTTP: &http.Client{Timeout: 15 * time.Second}}
}

var liRe = regexp.MustCompile(`(?s)<li>(.*?)</li>`)

func (c *Client) do(ctx context.Context, method, path string, q url.Values) (string, error) {
	if c == nil || c.HTTP == nil {
		return "", fmt.Errorf("fujinet %s %s: nil client", method, path)
	}
	if strings.TrimSpace(c.Base) == "" {
		return "", fmt.Errorf("fujinet %s %s: empty base URL", method, path)
	}
	req, err := http.NewRequestWithContext(ctx, method, c.Base+path+"?"+q.Encode(), nil)
	if err != nil {
		return "", err
	}
	resp, err := c.HTTP.Do(req)
	if err != nil {
		return "", err
	}
	defer resp.Body.Close()
	b, _ := io.ReadAll(io.LimitReader(resp.Body, 1<<20))
	if resp.StatusCode != http.StatusOK {
		return "", fmt.Errorf("fujinet %s %s: %s", method, path, resp.Status)
	}
	body := string(b)
	if m := liRe.FindAllStringSubmatch(body, -1); len(m) > 0 {
		var msgs []string
		for _, x := range m {
			msgs = append(msgs, strings.TrimSpace(x[1]))
		}
		return body, fmt.Errorf("fujinet %s: %s", path, strings.Join(msgs, "; "))
	}
	return body, nil
}

// SetHost points host slot (0-7) at hostname (our TNFS server, "host" or
// "host:port"). Returns the 8 host slots as the FujiNet reports them.
func (c *Client) SetHost(ctx context.Context, slot int, hostname string) ([]string, error) {
	if slot < 0 || slot > 7 {
		return nil, fmt.Errorf("host slot %d out of range 0-7", slot)
	}
	if strings.TrimSpace(hostname) == "" {
		return nil, fmt.Errorf("hostname is empty")
	}
	body, err := c.do(ctx, http.MethodPost, "/hosts", url.Values{"hostslot": {strconv.Itoa(slot)}, "hostname": {hostname}})
	if err != nil {
		return nil, err
	}
	hosts := strings.Split(strings.TrimRight(body, "\n"), "\n")
	if slot >= len(hosts) || hosts[slot] != hostname {
		return hosts, fmt.Errorf("fujinet did not take host slot %d = %q (reports %q)", slot, hostname, hosts)
	}
	return hosts, nil
}

// Mount mounts path (on host slot hostSlot) into deviceSlot. Read-only
// unless write is set.
func (c *Client) Mount(ctx context.Context, hostSlot, deviceSlot int, path string, write bool) error {
	if strings.TrimSpace(path) == "" {
		return fmt.Errorf("mount path is empty")
	}
	if strings.IndexByte(path, 0) >= 0 {
		return fmt.Errorf("mount path contains NUL")
	}
	mode := "1"
	if write {
		mode = "2"
	}
	_, err := c.do(ctx, http.MethodGet, "/mount", url.Values{"hostslot": {strconv.Itoa(hostSlot)},
		"deviceslot": {strconv.Itoa(deviceSlot)}, "mode": {mode}, "filename": {path}})
	return err
}

// Eject empties deviceSlot.
func (c *Client) Eject(ctx context.Context, deviceSlot int) error {
	_, err := c.do(ctx, http.MethodGet, "/unmount", url.Values{"deviceslot": {strconv.Itoa(deviceSlot)}})
	return err
}
