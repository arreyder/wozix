package target

import (
	"context"
	"fmt"
	"sync"
)

// Mock is a deterministic in-memory 64K machine for tests. It has no CPU:
// Execute "loads" a mailbox so the MCP flow can be exercised end to end.
type Mock struct {
	mu  sync.Mutex
	mem [65536]byte
}

func NewMock() *Mock { m := &Mock{}; m.Reset(context.Background()); return m }

func (m *Mock) Name() string { return "mock" }
func (m *Mock) Kind() string { return "mock" }

func (m *Mock) Status(context.Context) Status {
	return Status{Target: "mock", Kind: "mock", Available: true, Detail: "in-memory test double (no CPU)"}
}

func (m *Mock) Capabilities() map[Capability]CapInfo {
	c := map[Capability]CapInfo{}
	for _, k := range AllCapabilities {
		c[k] = CapInfo{Note: "not modelled by the mock"}
	}
	c[CapExecute] = CapInfo{Supported: true, Note: "writes a fixed HELLO mailbox; runs no code"}
	c[CapReadMemory] = CapInfo{Supported: true, Note: "live 64K array"}
	c[CapWriteMemory] = CapInfo{Supported: true, Note: "live 64K array; I/O page policy enforced"}
	c[CapReset] = CapInfo{Supported: true, Note: "clears memory"}
	return c
}

func (m *Mock) Execute(_ context.Context, req ExecRequest) (*ExecResult, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	copy(m.mem[0x300:], "A2LB\x02\x00\x00\x00MOCK")
	return &ExecResult{Screen: []string{"MOCK TARGET: " + req.Image}, Columns: 40, Switches: map[string]bool{"text": true}}, nil
}

func (m *Mock) ReadMemory(_ context.Context, addr uint16, n int) ([]byte, error) {
	if n <= 0 || int(addr)+n > 0x10000 {
		return nil, fmt.Errorf("bad range $%04X+%d", addr, n)
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	return append([]byte(nil), m.mem[int(addr):int(addr)+n]...), nil
}

func (m *Mock) WriteMemory(_ context.Context, addr uint16, data []byte, allowIO bool) error {
	if err := CheckWrite(addr, len(data), allowIO); err != nil {
		return err
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	copy(m.mem[addr:], data)
	return nil
}

func (m *Mock) Reset(context.Context) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.mem = [65536]byte{}
	return nil
}

func (m *Mock) Screenshot(context.Context) ([]byte, error) { return nil, Unsupported(m, CapScreenshot) }
