package bench

import (
	"encoding/hex"
	"testing"
)

const sample = `A2LAB cc65 sim65
null c 0000 101 7 4
arith c BFFB 151728 7 11
copy asm 0A00 ovf 7 4
str c AFE9 - 0 0
END 0
`

func TestParseOutput(t *testing.T) {
	r, err := ParseOutput(sample)
	if err != nil {
		t.Fatal(err)
	}
	if r.Toolchain != "cc65" || r.CycleSource != "sim65" || !r.Complete || r.Fails != 0 || len(r.Rows) != 4 {
		t.Fatalf("bad parse: %+v", r)
	}
	if *r.Rows[1].Cycles != 151728 || r.Rows[1].Cksum != 0xBFFB || r.Rows[1].SW != 11 {
		t.Errorf("row 1: %+v", r.Rows[1])
	}
	if !r.Rows[2].Ovf || r.Rows[2].Cycles != nil || r.Rows[3].Cycles != nil {
		t.Errorf("ovf/na handling wrong")
	}
}

func TestParseOutputIncomplete(t *testing.T) {
	r, err := ParseOutput("A2LAB llvm-mos mos-sim\nnull c 0000 47 2 0\n")
	if err != nil || r.Complete {
		t.Fatalf("expected incomplete run, got %+v %v", r, err)
	}
	if _, err := ParseOutput("garbage"); err == nil {
		t.Fatal("expected error without header")
	}
}

func TestDecodeMailbox(t *testing.T) {
	b := make([]byte, 128)
	copy(b, "A2LB")
	b[4], b[5], b[6], b[7] = 2, 0, 2, 2
	e := b[8:]
	e[0], e[1], e[2], e[3] = 1, 0, 0xFB, 0xBF
	e[4], e[5] = 0x10, 0x27 // 10000 cycles
	e[8], e[9] = 7, 11
	e2 := b[20:]
	e2[0], e2[1] = 4, 1
	e2[4], e2[5], e2[6], e2[7] = 0xFE, 0xFF, 0xFF, 0xFF
	m, err := DecodeMailbox(hex.EncodeToString(b))
	if err != nil {
		t.Fatal(err)
	}
	if !m.Valid || m.State != 2 || m.Tool != "cc65" || len(m.Rows) != 2 {
		t.Fatalf("%+v", m)
	}
	if m.Rows[0].Kernel != "arith" || *m.Rows[0].Cycles != 10000 || m.Rows[0].Cksum != 0xBFFB {
		t.Errorf("row0 %+v", m.Rows[0])
	}
	if m.Rows[1].Kernel != "copy" || m.Rows[1].Impl != "asm" || !m.Rows[1].Ovf {
		t.Errorf("row1 %+v", m.Rows[1])
	}

	p := make([]byte, 64)
	copy(p, "A2LB\x02\x00\x00\x01HELLO")
	m, _ = DecodeMailbox(hex.EncodeToString(p))
	if m.Payload != "HELLO" || m.Tool != "asm" {
		t.Errorf("payload %+v", m)
	}
}

func TestRegionCycles(t *testing.T) {
	marks := []Mark{{152, 0.5}, {1, 1.0}, {2, 1.001}, {3, 2.0}, {4, 2.5}}
	got := RegionCycles(marks, 1000000)
	if got[0] != 1000 || got[1] != 500000 || len(got) != 2 {
		t.Fatalf("%v", got)
	}
}
