package a2mon

import (
	"encoding/binary"
	"fmt"

	"apple2-lab/internal/serialtrace"
)

const (
	CmdTop      = 0x0d
	TopOff      = 0
	TopOn       = 1
	TopSnapshot = 2
	TopProgress = 3
)

type TopStats struct {
	Enabled  bool     `json:"enabled"`
	RX       uint32   `json:"rx_bytes"`
	TX       uint32   `json:"tx_bytes"`
	Read     uint32   `json:"read_bytes"`
	Written  uint32   `json:"written_bytes"`
	UART     uint16   `json:"uart_errors"`
	Overruns uint16   `json:"uart_overruns"`
	CRC      uint16   `json:"crc_failures"`
	Replays  uint16   `json:"reply_replays"`
	VBL      uint16   `json:"vbl_edges_observed"`
	Draws    uint16   `json:"fields_drawn"`
	Command  byte     `json:"command"`
	Last     byte     `json:"last_command"`
	Call     uint16   `json:"call_address"`
	Progress Progress `json:"progress"`
}

type Progress struct {
	Address uint16 `json:"address"`
	Done    uint16 `json:"done"`
	Total   uint16 `json:"total"`
	UpBPS   uint16 `json:"upload_bytes_per_second"`
	DownBPS uint16 `json:"download_bytes_per_second"`
}

func (c *Client) Dashboard(action byte) (TopStats, error) {
	return c.dashboard([]byte{action})
}

func (c *Client) SetProgress(p Progress) (TopStats, error) {
	body, err := binary.Append([]byte{TopProgress}, binary.LittleEndian, p)
	if err != nil {
		return TopStats{}, err
	}
	return c.dashboard(body)
}

func (c *Client) dashboard(body []byte) (TopStats, error) {
	var s TopStats
	b, err := c.Do(CmdTop, body)
	if err != nil {
		return s, err
	}
	n, err := binary.Decode(b, binary.LittleEndian, &s)
	if err != nil || n != len(b) {
		return s, fmt.Errorf("unexpected A2TOP snapshot length %d: %v", len(b), err)
	}
	if c.trace != nil {
		c.trace.Emit(serialtrace.Event{Kind: "target_counters", Mode: "a2mon", Operation: "Read dashboard counters",
			Counters: map[string]uint64{"uart_rx_bytes": uint64(s.RX), "uart_tx_bytes": uint64(s.TX),
				"memory_read_bytes": uint64(s.Read), "memory_written_bytes": uint64(s.Written),
				"uart_errors": uint64(s.UART), "uart_overruns": uint64(s.Overruns), "request_crc_errors": uint64(s.CRC),
				"reply_replays": uint64(s.Replays), "vbl_edges_observed": uint64(s.VBL), "fields_drawn": uint64(s.Draws)}})
	}
	return s, nil
}
