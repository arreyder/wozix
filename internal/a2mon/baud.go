package a2mon

import "fmt"

const (
	CmdBaud     = 0x0e
	BaudQuery   = 0
	BaudPrepare = 1
	BaudConfirm = 2
)

type BaudState struct {
	Command      byte `json:"command"`
	Control      byte `json:"control"`
	EntryCommand byte `json:"entry_command"`
	EntryControl byte `json:"entry_control"`
	State        byte `json:"state"`
}

// Baud sends a negotiation phase once. Prepare may already have committed
// if its acknowledgement was lost, so the caller owns watchdog recovery.
func (c *Client) Baud(action byte, nonce [4]byte) (BaudState, error) {
	b := []byte{action}
	if action != BaudQuery {
		b = append(b, nonce[:]...)
	}
	d, err := c.do(CmdBaud, b, 0)
	if err != nil {
		return BaudState{}, err
	}
	if len(d) != 5 {
		return BaudState{}, fmt.Errorf("baud status length %d", len(d))
	}
	return BaudState{Command: d[0], Control: d[1], EntryCommand: d[2], EntryControl: d[3], State: d[4]}, nil
}
