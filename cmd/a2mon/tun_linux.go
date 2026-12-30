package main

import (
	"context"
	"errors"
	"fmt"
	"net"
	"os"
	"os/signal"
	"syscall"
	"time"

	"golang.org/x/sys/unix"

	"apple2-lab/internal/a2mon"
	"apple2-lab/internal/serialtrace"
)

type tunReport struct {
	Network        a2mon.NetStats  `json:"network"`
	TCP            *a2mon.TCPStats `json:"tcp,omitempty"`
	Monitor        a2mon.TopStats  `json:"monitor"`
	Engine         *a2mon.HSStatus `json:"engine,omitempty"`
	Management     ipTiming        `json:"management"`
	ActiveMgmt     ipTiming        `json:"management_queued_during_ip"`
	Exchanges      uint64          `json:"exchanges"`
	Rejected       uint64          `json:"rejected_by_target"`
	HostDrops      uint64          `json:"input_oversized"`
	InjectionDrops uint64          `json:"host_receive_backpressure_drops"`
	MaxPacketWork  time.Duration   `json:"max_link_exchange_ns"`
	MaxCreditInUse uint64          `json:"max_link_credits_in_use"`
	MaxActiveGap   time.Duration   `json:"max_active_management_gap_ns"`
	MaxFlight      uint8           `json:"sampled_max_target_pending_bytes"`
}

// Existing TUN device. The namespace creator sets its addresses, ownership,
// MTU, and queue length. This process can run without network capabilities.
func attachTUN(name string, mtu int) (int, error) {
	iface, err := net.InterfaceByName(name)
	if err != nil {
		return -1, err
	}
	if iface.MTU != mtu || iface.Flags&net.FlagPointToPoint == 0 || iface.Flags&net.FlagUp == 0 {
		return -1, fmt.Errorf("%s must be an up point-to-point interface with MTU %d", name, mtu)
	}
	req, err := unix.NewIfreq(name)
	if err != nil {
		return -1, err
	}
	req.SetUint16(unix.IFF_TUN | unix.IFF_NO_PI)
	fd, err := unix.Open("/dev/net/tun", unix.O_RDWR|unix.O_CLOEXEC|unix.O_NONBLOCK, 0)
	if err != nil {
		return -1, err
	}
	if err := unix.IoctlIfreq(fd, unix.TUNSETIFF, req); err != nil {
		unix.Close(fd)
		return -1, err
	}
	return fd, nil
}

func bridgeTUN(c *a2mon.Client, name, capture string, top bool, duration time.Duration, nativeTCP bool, activePort uint16, mtu, rate int) (rep tunReport, failure error) {
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	if duration > 0 {
		timed, cancel := context.WithTimeout(ctx, duration)
		defer cancel()
		ctx = timed
	}
	fd, err := attachTUN(name, mtu)
	if err != nil {
		return rep, err
	}
	defer unix.Close(fd)
	cap, err := openRawCapture(capture)
	if err != nil {
		return rep, err
	}
	defer func() { failure = errors.Join(failure, cap.close()) }()
	if top {
		if _, err := c.Dashboard(a2mon.TopOn); err != nil {
			return rep, err
		}
	}
	stats, err := c.NetStats()
	if err != nil || stats.Address != appleIP {
		return rep, fmt.Errorf("TUN peer %s, expected %s: %w", stats.Address, appleIP, err)
	}
	transcript.Emit(serialtrace.Event{Kind: "session", Operation: "Native IPv4 TUN online", Address: stats.Address.String(),
		Text: name + " carries complete IPv4 datagrams to the NMOS 6502"})
	fmt.Printf("TUN ready: %s peer %s MTU %d\n", name, stats.Address, mtu)

	inject := func(reply []byte) error {
		if len(reply) == 0 {
			return nil
		}
		if err := cap.packet(reply); err != nil {
			return err
		}
		n, err := unix.Write(fd, reply)
		if errors.Is(err, unix.EAGAIN) || errors.Is(err, unix.ENOBUFS) {
			rep.InjectionDrops++
			return nil
		}
		if err == nil && n != len(reply) {
			return fmt.Errorf("short TUN write: %d of %d", n, len(reply))
		}
		return err
	}
	if activePort != 0 {
		packet, err := c.TCPConnect(49201, activePort)
		if err != nil {
			return rep, err
		}
		if err := inject(packet); err != nil {
			return rep, err
		}
	}
	lastClock := time.Now()
	advanceClock := func() error {
		ticks := min(time.Since(lastClock)/(100*time.Millisecond), 255)
		if !nativeTCP || ticks < 3 {
			return nil
		}
		lastClock = lastClock.Add(ticks * 100 * time.Millisecond)
		packet, err := c.TCPPoll(byte(ticks))
		if err != nil {
			return err
		}
		return inject(packet)
	}
	var (
		management, activeManagement []time.Duration
		lastMgmt                     time.Time
		lastDraw                     time.Time
		activeStart                  time.Time
		sinceMgmt                    int
	)
	pollManagement := func(active bool) error {
		start := time.Now()
		var err error
		rep.Network, err = c.NetStats()
		if err != nil {
			return err
		}
		if nativeTCP {
			stats, err := c.TCPStats()
			if err != nil {
				return err
			}
			rep.TCP = &stats
			rep.MaxFlight = max(rep.MaxFlight, stats.Buffered)
		}
		if active {
			rep.MaxActiveGap = max(rep.MaxActiveGap, time.Since(lastMgmt))
		}
		if len(management) < 4096 {
			management = append(management, time.Since(start))
		}
		if active && len(activeManagement) < 4096 {
			activeManagement = append(activeManagement, time.Since(activeStart))
		}
		sinceMgmt, lastMgmt = 0, time.Now()
		if top && rate == 115200 && time.Since(lastDraw) >= time.Second {
			if err := c.HSRedraw(); err != nil {
				return err
			}
			lastDraw = time.Now()
		}
		transcript.Emit(serialtrace.Event{Kind: "target_counters", Mode: "a2mon", Operation: "IPv4 bridge counters",
			Counters: map[string]uint64{"ip_host_oversize_drops": rep.HostDrops,
				"ip_host_receive_backpressure_drops": rep.InjectionDrops, "ip_bridge_credits_peak": rep.MaxCreditInUse}})
		return nil
	}
	lastMgmt = time.Now()
	defer func() {
		if len(management) != 0 {
			rep.Management = timing(management, 0)
		}
		if len(activeManagement) != 0 {
			rep.ActiveMgmt = timing(activeManagement, 0)
		}
	}()
	// One synchronous transaction. The Linux TUN queue provides bounded
	// backpressure. After at most four IP packets, grant management a turn.
	buf := make([]byte, mtu+1)
	poll := []unix.PollFd{{Fd: int32(fd), Events: unix.POLLIN}}
	for ctx.Err() == nil {
		if err := advanceClock(); err != nil {
			return rep, err
		}
		if time.Since(lastMgmt) >= 5*time.Second {
			if err := pollManagement(false); err != nil {
				return rep, err
			}
		}
		nReady, err := unix.Poll(poll, 200)
		if errors.Is(err, unix.EINTR) {
			continue
		}
		if err != nil {
			return rep, err
		}
		if nReady == 0 {
			continue
		}
		if poll[0].Revents&unix.POLLIN == 0 {
			return rep, fmt.Errorf("TUN unavailable, poll events %#x", poll[0].Revents)
		}
		n, err := unix.Read(fd, buf)
		if errors.Is(err, unix.EAGAIN) || errors.Is(err, unix.EINTR) {
			continue
		}
		if err != nil {
			return rep, err
		}
		if n > mtu {
			rep.HostDrops++
			continue
		}
		packet := buf[:n]
		if err := cap.packet(packet); err != nil {
			return rep, err
		}
		activeStart = time.Now()
		packetStart := activeStart
		reply, result, err := c.IPv4Datagram(packet, func() error {
			if err := advanceClock(); err != nil {
				return err
			}
			if time.Since(lastMgmt) >= 250*time.Millisecond {
				if err := pollManagement(true); err != nil {
					return err
				}
			}
			activeStart = time.Now()
			return ctx.Err()
		})
		rep.MaxPacketWork = max(rep.MaxPacketWork, time.Since(packetStart))
		if err != nil {
			if ctx.Err() != nil {
				break
			}
			return rep, err
		}
		rep.MaxCreditInUse = 1
		rep.Exchanges++
		sinceMgmt++
		if result != a2mon.IPReply && result != a2mon.IPQuiet {
			rep.Rejected++
		} else if err := inject(reply); err != nil {
			return rep, err
		}
		if sinceMgmt == 4 {
			if err := pollManagement(true); err != nil {
				return rep, err
			}
		}
	}
	if err := pollManagement(false); err != nil {
		return rep, err
	}
	rep.Monitor, err = c.Dashboard(a2mon.TopSnapshot)
	if err == nil && rate == 115200 {
		rep.Engine, err = c.HSInfo()
	}
	return rep, err
}
