package wpuhil

import (
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"hash/adler32"
	"hash/crc32"
	"testing"
	"time"
)

func testModuleImage(id uint32) []byte {
	// MockBackend accepts any staged bytes; keep a non-empty image with a
	// recognizable size so the control-plane LOAD frames are exercised.
	img := make([]byte, 64)
	copy(img, []byte("WPU1-mock"))
	binary.LittleEndian.PutUint32(img[8:12], id)
	return img
}

func loadForTest(t *testing.T, fp *FastPlane, ids ...uint32) {
	t.Helper()
	for _, id := range ids {
		if err := fp.LoadModule(id, testModuleImage(id)); err != nil {
			t.Fatalf("load %08x: %v", id, err)
		}
	}
}

func setMailbox(fp *FastPlane, id uint32, n int) {
	for i := 0; i < 4; i++ {
		fp.Write(FastRegMod0+byte(i), byte(id>>(8*i)))
	}
	fp.Write(FastRegLenLo, byte(n))
	fp.Write(FastRegLenHi, byte(n>>8))
}

func runJob(t *testing.T, fp *FastPlane, id uint32, data []byte) (uint32, []byte) {
	t.Helper()
	if len(data) > 0 {
		if _, err := fp.BurstWrite(data); err != nil {
			t.Fatalf("burst write: %v", err)
		}
	}
	setMailbox(fp, id, len(data))
	fp.Write(FastRegCtrl, FastCtrlStart)
	if st := fp.Status(); st != FastStatusDone {
		t.Fatalf("job %08x status=%02x want done", id, st)
	}
	out := fp.BurstRead(fp.BurstAvailable())
	return fp.Result(), out
}

func TestFastPlaneIdentityAndWorkloads(t *testing.T) {
	m := NewMockBackend()
	fp := NewFastPlane(m, time.Second)
	if fp.Read(FastRegID0) != FastID0 || fp.Read(FastRegID1) != FastID1 {
		t.Fatalf("identity %02x %02x", fp.Read(FastRegID0), fp.Read(FastRegID1))
	}
	if fp.Read(FastRegABILo) != 1 || fp.Read(FastRegABIHi) != 0 {
		t.Fatalf("abi %02x %02x", fp.Read(FastRegABILo), fp.Read(FastRegABIHi))
	}
	loadForTest(t, fp, ModuleCRC32, ModuleAdler32, ModuleRLECompress, ModuleRLEDecompress, ModuleSHA256)

	// CRC32
	res, out := runJob(t, fp, ModuleCRC32, []byte("123456789"))
	if res != 0xCBF43926 || len(out) != 0 {
		t.Fatalf("crc32 res=%08x out=%x", res, out)
	}
	// Adler32 (raw payload, bridge adds the module's u32 length prefix)
	data := []byte("hello adler32 payload")
	res, _ = runJob(t, fp, ModuleAdler32, data)
	if res != adler32.Checksum(data) {
		t.Fatalf("adler32 %08x want %08x", res, adler32.Checksum(data))
	}
	// RLE compress + decompress round trip with variable output through FIFO.
	rleData := bytes.Repeat([]byte{7, 7, 7, 9, 1, 2, 2}, 40)
	wantPairs := rleEncode(rleData)
	res, pairs := runJob(t, fp, ModuleRLECompress, rleData)
	if int(res) != len(wantPairs) || !bytes.Equal(pairs, wantPairs) {
		t.Fatalf("rle compress res=%d len(out)=%d want %d", res, len(pairs), len(wantPairs))
	}
	res, back := runJob(t, fp, ModuleRLEDecompress, pairs)
	if int(res) != len(rleData) || !bytes.Equal(back, rleData) {
		t.Fatalf("rle decompress res=%d len(out)=%d want %d", res, len(back), len(rleData))
	}
	// SHA-256 digest returned through the burst FIFO.
	msg := []byte("abc")
	res, dig := runJob(t, fp, ModuleSHA256, msg)
	want := sha256.Sum256(msg)
	if !bytes.Equal(dig, want[:]) {
		t.Fatalf("sha256 digest %x want %x", dig, want[:])
	}
	if res != binary.LittleEndian.Uint32(want[:4]) {
		t.Fatalf("sha256 result regs %08x", res)
	}
	if fp.C.Loads != 5 || fp.C.Execs != 5 {
		t.Fatalf("counters loads=%d execs=%d", fp.C.Loads, fp.C.Execs)
	}
	if m.Transacts == 0 {
		t.Fatal("no bridge transactions")
	}
}

func TestFastPlaneErrorsAndReset(t *testing.T) {
	m := NewMockBackend()
	fp := NewFastPlane(m, time.Second)
	// No module loaded -> ERR|NO_MODULE.
	if _, err := fp.BurstWrite([]byte("abc")); err != nil {
		t.Fatal(err)
	}
	setMailbox(fp, ModuleCRC32, 3)
	fp.Write(FastRegCtrl, FastCtrlStart)
	if st := fp.Status(); st != FastStatusErr|FastErrNoModule {
		t.Fatalf("no module status=%02x", st)
	}
	loadForTest(t, fp, ModuleCRC32)
	// Length mismatch.
	if _, err := fp.BurstWrite([]byte("abc")); err != nil {
		t.Fatal(err)
	}
	setMailbox(fp, ModuleCRC32, 2)
	fp.Write(FastRegCtrl, FastCtrlStart)
	if st := fp.Status(); st != FastStatusErr|FastErrLength {
		t.Fatalf("length status=%02x", st)
	}
	// Overflow of the burst input FIFO.
	big := make([]byte, FastMaxInput+1)
	if _, err := fp.BurstWrite(big); err != ErrFastOverflow {
		t.Fatalf("overflow err=%v", err)
	}
	// Clear DONE/ERR then reset wipes mailbox and FIFOs.
	fp.Write(FastRegCtrl, FastCtrlReset)
	if fp.Status() != 0 || fp.Read(FastRegMod0) != 0 || fp.BurstAvailable() != 0 {
		t.Fatalf("reset did not clear state")
	}
	fp.Write(FastRegLenLo, 0x34)
	fp.Write(FastRegLenHi, 0x12)
	if fp.Read(FastRegLenLo) != 0x34 || fp.Read(FastRegLenHi) != 0x12 {
		t.Fatal("mailbox length readback")
	}
	// Unload over the control plane -> no module.
	if err := fp.UnloadModule(ModuleCRC32); err != nil {
		t.Fatal(err)
	}
	fp.Write(FastRegCtrl, FastCtrlReset)
	setMailbox(fp, ModuleCRC32, 0)
	fp.Write(FastRegCtrl, FastCtrlStart)
	if st := fp.Status(); st != FastStatusErr|FastErrNoModule {
		t.Fatalf("after unload status=%02x", st)
	}
	if err := fp.ResetControlPlane(); err != nil {
		t.Fatal(err)
	}
}

func TestFastPlaneExtendedWindowAndReplay(t *testing.T) {
	id := uint32(ModuleCRC32)
	m := NewMockBackend()
	fp := NewFastPlane(m, time.Second)
	loadForTest(t, fp, ModuleCRC32)
	// Drive a job through the extended window (mailbox regs + FIFO port).
	payload := []byte("window-path-payload")
	for i, b := range payload {
		fp.WriteWindow(uint16(FastFIFOPage+i), b)
	}
	for i := 0; i < 4; i++ {
		fp.WriteWindow(uint16(FastRegMod0+i), byte(id>>(8*i)))
	}
	fp.WriteWindow(FastRegLenLo, byte(len(payload)))
	fp.WriteWindow(FastRegLenHi, byte(len(payload)>>8))
	fp.WriteWindow(FastRegCtrl, FastCtrlStart)
	if fp.ReadWindow(FastRegStatus) != FastStatusDone {
		t.Fatalf("window status=%02x", fp.Read(FastRegStatus))
	}
	want := crc32.ChecksumIEEE(payload)
	var got uint32
	for i := 0; i < 4; i++ {
		got |= uint32(fp.ReadWindow(uint16(FastRegRes0+i))) << (8 * i)
	}
	if got != want {
		t.Fatalf("window result %08x want %08x", got, want)
	}

	// Replay corpus round-trip and determinism.
	m2 := NewMockBackend()
	fp2 := NewFastPlane(m2, time.Second)
	corpus := FastReplayCorpus{Name: "go-fast", Steps: []FastReplayStep{
		{Name: "reset", Op: "reset"},
		{Name: "load", Op: "load", ModuleID: uint32pLocal(ModuleCRC32), ImageHex: hex.EncodeToString(testModuleImage(ModuleCRC32))},
		{Name: "len-lo", Op: "write_reg", Offset: intpLocal(int(FastRegLenLo)), Value: intpLocal(9)},
		{Name: "len-hi", Op: "write_reg", Offset: intpLocal(int(FastRegLenHi)), Value: intpLocal(0)},
		{Name: "mod0", Op: "write_reg", Offset: intpLocal(int(FastRegMod0)), Value: intpLocal(int(ModuleCRC32 & 0xff))},
		{Name: "mod1", Op: "write_reg", Offset: intpLocal(int(FastRegMod1)), Value: intpLocal(int((ModuleCRC32 >> 8) & 0xff))},
		{Name: "mod2", Op: "write_reg", Offset: intpLocal(int(FastRegMod2)), Value: intpLocal(int((ModuleCRC32 >> 16) & 0xff))},
		{Name: "mod3", Op: "write_reg", Offset: intpLocal(int(FastRegMod3)), Value: intpLocal(int((ModuleCRC32 >> 24) & 0xff))},
		{Name: "fifo-in", Op: "fifo_write", DataHex: hex.EncodeToString([]byte("123456789"))},
		{Name: "start", Op: "write_reg", Offset: intpLocal(int(FastRegCtrl)), Value: intpLocal(FastCtrlStart)},
		{Name: "status", Op: "read_reg", Offset: intpLocal(int(FastRegStatus)), ExpectValue: intpLocal(FastStatusDone)},
		{Name: "res0", Op: "read_reg", Offset: intpLocal(int(FastRegRes0)), ExpectValue: intpLocal(0x26)},
		{Name: "res1", Op: "read_reg", Offset: intpLocal(int(FastRegRes1)), ExpectValue: intpLocal(0x39)},
		{Name: "res2", Op: "read_reg", Offset: intpLocal(int(FastRegRes2)), ExpectValue: intpLocal(0xf4)},
		{Name: "res3", Op: "read_reg", Offset: intpLocal(int(FastRegRes3)), ExpectValue: intpLocal(0xcb)},
	}}
	rep1 := ReplayFast(fp2, corpus)
	if !rep1.OK() || rep1.Passed != len(corpus.Steps) {
		for _, s := range rep1.Steps {
			if !s.Pass {
				t.Errorf("step %s: %s", s.Name, s.Detail)
			}
		}
		t.Fatalf("fast replay failed: %+v", rep1)
	}
	// JSON load validation.
	blob := []byte(`{"name":"x","steps":[{"name":"r","op":"reset"},{"name":"bad","op":"bogus"}]}`)
	if _, err := LoadFastCorpus(blob); err == nil {
		t.Fatal("unknown op accepted")
	}
	bad := []byte(`{"name":"x","steps":[{"name":"r","op":"write_reg","offset":99,"value":1}]}`)
	if _, err := LoadFastCorpus(bad); err == nil {
		t.Fatal("offset overflow accepted")
	}
}

func intpLocal(v int) *int          { return &v }
func uint32pLocal(v uint32) *uint32 { return &v }
