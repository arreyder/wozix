package a2lsm

import (
	"bytes"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

const pyOracleHelper = `import base64
import importlib.util
import json
import sys

MODULE_PATH = sys.argv[1]
spec = importlib.util.spec_from_file_location("a2lsm_ref", MODULE_PATH)
lsm = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = lsm
spec.loader.exec_module(lsm)


def b64e(value):
    return base64.b64encode(bytes(value)).decode("ascii")


def b64d(value):
    return base64.b64decode(value.encode("ascii"), validate=True)


def files_json(fs):
    return {name: b64e(data) for name, data in sorted(fs.files.items())}


def scan_json(rows):
    return [[b64e(key), b64e(value)] for key, value in rows]


def codec():
    records = [
        (1, b"k", b"v"),
        (2, b"k", None),
        (3, b"e", b""),
        (4, b"k" * 32, b"v" * 128),
    ]
    frames = [lsm.encode_wal_record(lsm.WalRecord(seq, key, value))
              for seq, key, value in records]
    small = [(b"a", b"1"), (b"b", None), (b"c", b"")]
    multi = [(("%02d" % i).encode() + b"k" * 30, b"v" * 100)
             for i in range(20)]
    bloom_keys = [b"alpha", b"beta", b"gamma", b"delta"]
    bits = lsm.bloom_filter(bloom_keys)
    queries = [b"alpha", b"beta", b"gamma", b"delta",
               b"one", b"two", b"three", b"four", b"five", b"absent"]
    return {
        "wal_frames": [b64e(frame) for frame in frames],
        "wal_stream": b64e(b"".join(frames)),
        "sst_empty": b64e(lsm.encode_sstable(())),
        "sst_small": b64e(lsm.encode_sstable(
            tuple(lsm.Entry(k, v) for k, v in small))),
        "sst_multi": b64e(lsm.encode_sstable(
            tuple(lsm.Entry(k, v) for k, v in multi))),
        "bloom_bits": b64e(bits),
        "bloom_empty": b64e(lsm.bloom_filter(())),
        "bloom_maybe": {q.decode("ascii"): bool(lsm.bloom_maybe(bits, q))
                         for q in queries},
    }


def run_plan(plan):
    fs = lsm.MemoryFS()
    store = lsm.LsmStore(fs)
    trace = []
    try:
        for op in plan:
            kind = op["op"]
            if kind == "put":
                store.put(b64d(op["key"]), b64d(op["value"]))
                trace.append({"op": "put"})
            elif kind == "del":
                store.delete(b64d(op["key"]))
                trace.append({"op": "del"})
            elif kind == "get":
                value = store.get(b64d(op["key"]))
                trace.append({"value": None if value is None else b64e(value)})
            elif kind == "scan":
                start = None if op.get("start") is None else b64d(op["start"])
                end = None if op.get("end") is None else b64d(op["end"])
                trace.append({"entries": scan_json(store.scan(start, end))})
            elif kind == "flush":
                trace.append({"flush": store.flush()})
            elif kind == "stats":
                trace.append({"stats": store.stats()})
            else:
                raise ValueError("unknown plan op %r" % (kind,))
        return {"ok": True, "trace": trace, "files": files_json(fs),
                "stats": store.stats()}
    except Exception as exc:
        return {"ok": False, "error": str(exc), "trace": trace,
                "files": files_json(fs)}


def recover_one(case):
    fs = lsm.MemoryFS()
    for name, data in case["files"].items():
        fs.write(name, b64d(data))
    try:
        store = lsm.LsmStore(fs)
        return {"ok": True, "stats": store.stats(),
                "scan": scan_json(store.scan()), "files": files_json(fs)}
    except Exception as exc:
        return {"ok": False, "error": str(exc), "files": files_json(fs)}


payload = json.load(sys.stdin)
mode = payload["mode"]
if mode == "codec":
    out = codec()
elif mode == "scenario":
    out = run_plan(payload["plan"])
elif mode == "recover_batch":
    out = {"results": [recover_one(case) for case in payload["cases"]]}
else:
    raise ValueError("unknown mode %r" % (mode,))
sys.stdout.write(json.dumps(out, sort_keys=True, separators=(",", ":")))
`

func findPython(t *testing.T) string {
	t.Helper()
	py, err := exec.LookPath("python3")
	if err != nil {
		t.Fatalf("required oracle python3 not found (must not skip): %v", err)
	}
	return py
}

func repoRoot(t *testing.T) string {
	t.Helper()
	_, file, _, ok := runtime.Caller(0)
	if !ok {
		t.Fatal("runtime.Caller failed")
	}
	return filepath.Dir(filepath.Dir(filepath.Dir(file)))
}

func oracleHelperPath(t *testing.T) string {
	t.Helper()
	path := filepath.Join(t.TempDir(), "a2lsm_oracle_helper.py")
	if err := os.WriteFile(path, []byte(pyOracleHelper), 0o600); err != nil {
		t.Fatal(err)
	}
	return path
}

func runPythonOracle(t *testing.T, payload any) string {
	t.Helper()
	py := findPython(t)
	root := repoRoot(t)
	input, err := json.Marshal(payload)
	if err != nil {
		t.Fatal(err)
	}
	cmd := exec.Command(py, "-I", "-B", oracleHelperPath(t),
		filepath.Join(root, "tools", "a2lsm.py"))
	cmd.Stdin = bytes.NewReader(input)
	var stdout, stderr bytes.Buffer
	cmd.Stdout = &stdout
	cmd.Stderr = &stderr
	if err := cmd.Run(); err != nil {
		t.Fatalf("python oracle helper failed: %v\nstderr=%s\nstdout=%s",
			err, stderr.String(), stdout.String())
	}
	return strings.TrimSpace(stdout.String())
}

func canonicalJSON(value any) string {
	data, err := json.Marshal(value)
	if err != nil {
		panic(err)
	}
	return string(data)
}

func truncateForLog(s string) string {
	if len(s) > 1600 {
		return s[:1600] + "..."
	}
	return s
}

func b64e(data []byte) string {
	return base64.StdEncoding.EncodeToString(data)
}

func decodeB64(t *testing.T, text string) []byte {
	t.Helper()
	if text == "" {
		return []byte{}
	}
	data, err := base64.StdEncoding.DecodeString(text)
	if err != nil {
		t.Fatalf("bad base64 %q: %v", text, err)
	}
	if data == nil {
		data = []byte{}
	}
	return data
}

func filesJSON(fs *MemoryFS) map[string]string {
	out := make(map[string]string)
	for name, data := range fs.Files() {
		out[name] = b64e(data)
	}
	return out
}

func scanJSON(rows []Entry) [][]string {
	out := make([][]string, 0, len(rows))
	for _, row := range rows {
		out = append(out, []string{b64e(row.Key), b64e(row.Value)})
	}
	return out
}

func planPut(key, value []byte) map[string]any {
	return map[string]any{"op": "put", "key": b64e(key), "value": b64e(value)}
}

func planDel(key []byte) map[string]any {
	return map[string]any{"op": "del", "key": b64e(key)}
}

func planGet(key []byte) map[string]any {
	return map[string]any{"op": "get", "key": b64e(key)}
}

func planScan(start, end []byte) map[string]any {
	op := map[string]any{"op": "scan", "start": nil, "end": nil}
	if start != nil {
		op["start"] = b64e(start)
	}
	if end != nil {
		op["end"] = b64e(end)
	}
	return op
}

func planFlush() map[string]any { return map[string]any{"op": "flush"} }
func planStats() map[string]any { return map[string]any{"op": "stats"} }

func runScenario(t *testing.T, plan []map[string]any) map[string]any {
	t.Helper()
	fs := NewMemoryFS()
	store, err := NewStore(fs)
	if err != nil {
		t.Fatal(err)
	}
	trace := make([]any, 0, len(plan))
	fail := func(err error) map[string]any {
		return map[string]any{
			"ok": false, "error": err.Error(), "trace": trace, "files": filesJSON(fs),
		}
	}
	for _, op := range plan {
		kind, _ := op["op"].(string)
		switch kind {
		case "put":
			key := decodeB64(t, op["key"].(string))
			value := decodeB64(t, op["value"].(string))
			if err := store.Put(key, value); err != nil {
				return fail(err)
			}
			trace = append(trace, map[string]any{"op": "put"})
		case "del":
			key := decodeB64(t, op["key"].(string))
			if err := store.Delete(key); err != nil {
				return fail(err)
			}
			trace = append(trace, map[string]any{"op": "del"})
		case "get":
			key := decodeB64(t, op["key"].(string))
			value, ok, err := store.Get(key)
			if err != nil {
				return fail(err)
			}
			if !ok {
				trace = append(trace, map[string]any{"value": nil})
			} else {
				trace = append(trace, map[string]any{"value": b64e(value)})
			}
		case "scan":
			var start, end []byte
			if raw, ok := op["start"]; ok && raw != nil {
				start = decodeB64(t, raw.(string))
			}
			if raw, ok := op["end"]; ok && raw != nil {
				end = decodeB64(t, raw.(string))
			}
			rows, err := store.Scan(start, end)
			if err != nil {
				return fail(err)
			}
			trace = append(trace, map[string]any{"entries": scanJSON(rows)})
		case "flush":
			gen, err := store.Flush()
			if err != nil {
				return fail(err)
			}
			if gen == 0 {
				trace = append(trace, map[string]any{"flush": nil})
			} else {
				trace = append(trace, map[string]any{"flush": gen})
			}
		case "stats":
			stats, err := store.Stats()
			if err != nil {
				return fail(err)
			}
			trace = append(trace, map[string]any{"stats": stats})
		default:
			return fail(fmt.Errorf("unknown plan op %q", kind))
		}
	}
	stats, err := store.Stats()
	if err != nil {
		return fail(err)
	}
	return map[string]any{
		"ok": true, "trace": trace, "files": filesJSON(fs), "stats": stats,
	}
}

func runRecover(t *testing.T, files map[string][]byte) map[string]any {
	t.Helper()
	fs := NewMemoryFS()
	for name, data := range files {
		copied := make([]byte, len(data))
		copy(copied, data)
		if err := fs.Write(name, copied); err != nil {
			t.Fatal(err)
		}
	}
	store, err := NewStore(fs)
	if err != nil {
		return map[string]any{"ok": false, "error": err.Error(), "files": filesJSON(fs)}
	}
	rows, err := store.Scan(nil, nil)
	if err != nil {
		t.Fatal(err)
	}
	stats, err := store.Stats()
	if err != nil {
		t.Fatal(err)
	}
	return map[string]any{
		"ok": true, "stats": stats, "scan": scanJSON(rows), "files": filesJSON(fs),
	}
}

func caseFilesJSON(files map[string][]byte) map[string]string {
	out := make(map[string]string)
	for name, data := range files {
		out[name] = b64e(data)
	}
	return out
}

func cloneFiles(files map[string][]byte) map[string][]byte {
	out := make(map[string][]byte, len(files))
	for name, data := range files {
		copied := make([]byte, len(data))
		copy(copied, data)
		out[name] = copied
	}
	return out
}

func TestWalCodec(t *testing.T) {
	putFrame, err := EncodeWalRecord(WalRecord{Seq: 1, Key: []byte("k"), Value: []byte("v")})
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(putFrame[:8], []byte{1, 0, 0, 0, 1, 1, 1, 0}) {
		t.Fatalf("put header = %x", putFrame[:8])
	}
	if !bytes.Equal(putFrame[8:10], []byte("kv")) || len(putFrame) != 14 {
		t.Fatalf("put frame = %x", putFrame)
	}
	delFrame, err := EncodeWalRecord(WalRecord{Seq: 2, Key: []byte("k")})
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(delFrame[:8], []byte{2, 0, 0, 0, 2, 1, 0, 0}) {
		t.Fatalf("del header = %x", delFrame[:8])
	}
	emptyFrame, err := EncodeWalRecord(WalRecord{Seq: 3, Key: []byte("e"), Value: []byte{}})
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(emptyFrame[:8], []byte{3, 0, 0, 0, 1, 1, 0, 0}) {
		t.Fatalf("empty-put header = %x", emptyFrame[:8])
	}
	maxFrame, err := EncodeWalRecord(WalRecord{
		Seq: 4, Key: bytes.Repeat([]byte("k"), 32), Value: bytes.Repeat([]byte("v"), 128),
	})
	if err != nil || len(maxFrame) != 12+32+128 {
		t.Fatalf("max frame len=%d err=%v", len(maxFrame), err)
	}
	stream := append(append(append([]byte{}, putFrame...), delFrame...), emptyFrame...)
	records, used, err := DecodeWalRecords(stream)
	if err != nil || used != len(stream) || len(records) != 3 {
		t.Fatalf("decode = %d/%d/%v", len(records), used, err)
	}
	if records[1].Value != nil || records[2].Value == nil || len(records[2].Value) != 0 {
		t.Fatalf("tombstone/empty distinction lost: %#v", records)
	}
	ends := []int{len(putFrame), len(putFrame) + len(delFrame), len(stream)}
	for cut := 0; cut <= len(stream); cut++ {
		recs, n, err := DecodeWalRecords(stream[:cut])
		if err != nil {
			t.Fatalf("cut %d: %v", cut, err)
		}
		want := 0
		for _, end := range ends {
			if end <= cut {
				want++
			}
		}
		if len(recs) != want {
			t.Fatalf("cut %d: got %d records want %d", cut, len(recs), want)
		}
		wantUsed := 0
		if want > 0 {
			wantUsed = ends[want-1]
		}
		if n != wantUsed {
			t.Fatalf("cut %d: used %d want %d", cut, n, wantUsed)
		}
	}
	corrupt := append([]byte{}, stream...)
	corrupt[len(corrupt)-1] ^= 0xff
	recs, n, err := DecodeWalRecords(corrupt)
	if err != nil || len(recs) != 2 || n != ends[1] {
		t.Fatalf("bad CRC tail: recs=%d used=%d err=%v", len(recs), n, err)
	}
	if _, _, err := DecodeWalRecords(append(stream, []byte("garbage-tail")...)); err != nil {
		t.Fatalf("trailing garbage should stop cleanly: %v", err)
	}
	badHeader := []byte{1, 0, 0, 0, 3, 1, 0, 0}
	if recs, n, err := DecodeWalRecords(badHeader); err != nil || len(recs) != 0 || n != 0 {
		t.Fatalf("bad header: %d/%d/%v", len(recs), n, err)
	}
	badSeqA, _ := EncodeWalRecord(WalRecord{Seq: 2, Key: []byte("a"), Value: []byte("1")})
	badSeqB, _ := EncodeWalRecord(WalRecord{Seq: 2, Key: []byte("b"), Value: []byte("2")})
	if _, _, err := DecodeWalRecords(append(badSeqA, badSeqB...)); err == nil {
		t.Fatal("non-increasing sequence should error")
	}
	for _, rec := range []WalRecord{
		{Seq: 0, Key: []byte("k"), Value: []byte("v")},
		{Seq: 1, Key: []byte{}, Value: []byte("v")},
		{Seq: 1, Key: bytes.Repeat([]byte("k"), 33), Value: []byte("v")},
		{Seq: 1, Key: []byte("k"), Value: bytes.Repeat([]byte("v"), 129)},
	} {
		if _, err := EncodeWalRecord(rec); err == nil {
			t.Fatalf("expected encode error for %#v", rec)
		}
	}
}

func TestSSTableCodec(t *testing.T) {
	small := []Entry{
		{Key: []byte("a"), Value: []byte("1")},
		{Key: []byte("b"), Value: nil},
		{Key: []byte("c"), Value: []byte{}},
	}
	data, err := EncodeSSTable(small)
	if err != nil {
		t.Fatal(err)
	}
	if len(data) != SSTableHeaderSize+SSTableBlockSize+BloomBytes {
		t.Fatalf("small sstable len = %d", len(data))
	}
	if !bytes.Equal(data[0:6], []byte("A2SST1")) || data[6] != 1 || data[7] != 0 {
		t.Fatalf("bad header magic/version/reserved: %x", data[:8])
	}
	at := 24
	if !bytes.Equal(data[at:at+6], []byte{1, 1, 1, 0, 'a', '1'}) {
		t.Fatalf("entry a = %x", data[at:at+6])
	}
	at += 6
	if !bytes.Equal(data[at:at+5], []byte{2, 1, 0, 0, 'b'}) {
		t.Fatalf("entry b = %x", data[at:at+5])
	}
	at += 5
	if !bytes.Equal(data[at:at+5], []byte{1, 1, 0, 0, 'c'}) {
		t.Fatalf("entry c = %x", data[at:at+5])
	}
	for _, b := range data[at+5 : 24+SSTableBlockSize] {
		if b != 0 {
			t.Fatalf("nonzero padding at %d", at)
		}
	}
	decoded, err := DecodeSSTable(data)
	if err != nil {
		t.Fatal(err)
	}
	if len(decoded) != 3 || decoded[1].Value != nil || decoded[2].Value == nil || len(decoded[2].Value) != 0 {
		t.Fatalf("decoded distinction lost: %#v", decoded)
	}
	empty, err := EncodeSSTable(nil)
	if err != nil || len(empty) != SSTableHeaderSize+BloomBytes {
		t.Fatalf("empty sstable len=%d err=%v", len(empty), err)
	}
	if _, err := DecodeSSTable(empty); err != nil {
		t.Fatal(err)
	}
	many := make([]Entry, 20)
	for i := range many {
		many[i] = Entry{
			Key:   append([]byte(fmt.Sprintf("%02d", i)), bytes.Repeat([]byte("k"), 30)...),
			Value: bytes.Repeat([]byte("v"), 100),
		}
	}
	big, err := EncodeSSTable(many)
	if err != nil {
		t.Fatal(err)
	}
	blocks := int(uint32(big[14]) | uint32(big[15])<<8 | uint32(big[16])<<16 | uint32(big[17])<<24)
	if blocks <= 1 || len(big) != SSTableHeaderSize+blocks*SSTableBlockSize+BloomBytes {
		t.Fatalf("multi-block sstable blocks=%d len=%d", blocks, len(big))
	}
	if _, err := DecodeSSTable(big); err != nil {
		t.Fatal(err)
	}
	for _, bad := range [][]Entry{
		{{Key: []byte("b"), Value: []byte("1")}, {Key: []byte("a"), Value: []byte("2")}},
		{{Key: []byte("a"), Value: []byte("1")}, {Key: []byte("a"), Value: []byte("2")}},
		{{Key: nil, Value: []byte("1")}},
		{{Key: []byte("a"), Value: bytes.Repeat([]byte("x"), 129)}},
	} {
		if _, err := EncodeSSTable(bad); err == nil {
			t.Fatalf("expected encode error for %#v", bad)
		}
	}
	oversized := make([]Entry, 500)
	for i := range oversized {
		oversized[i] = Entry{Key: []byte(fmt.Sprintf("%04d", i)), Value: bytes.Repeat([]byte("x"), 128)}
	}
	if _, err := EncodeSSTable(oversized); err == nil {
		t.Fatal("oversized sstable should error")
	}
}

func TestSSTableCorruptionRejected(t *testing.T) {
	data, err := EncodeSSTable([]Entry{
		{Key: []byte("a"), Value: []byte("1")},
		{Key: []byte("b"), Value: []byte("2")},
	})
	if err != nil {
		t.Fatal(err)
	}
	mut := func(fn func([]byte) []byte) []byte {
		out := append([]byte{}, data...)
		return fn(out)
	}
	badInputs := [][]byte{
		{}, data[:23], append(append([]byte{}, data...), 0), data[:len(data)-1],
		mut(func(b []byte) []byte { copy(b[0:6], "BADMAG"); return b }),
		mut(func(b []byte) []byte { b[6] = 2; return b }),
		mut(func(b []byte) []byte { b[7] = 1; return b }),
		mut(func(b []byte) []byte { b[8] = 0; b[9] = 2; return b }),
		mut(func(b []byte) []byte { b[18] = 16; b[19] = 0; return b }),
		mut(func(b []byte) []byte { b[23] = 1; return b }),
		mut(func(b []byte) []byte { b[11] = 99; return b }),
		mut(func(b []byte) []byte { b[SSTableHeaderSize+SSTableBlockSize] ^= 1; return b }),
		mut(func(b []byte) []byte { b[SSTableHeaderSize+10] = 1; return b }),
		mut(func(b []byte) []byte { b[0] = 0; return b }),
	}
	for i, bad := range badInputs {
		if _, err := DecodeSSTable(bad); err == nil {
			t.Fatalf("bad input %d was accepted", i)
		}
	}
	badCount := append([]byte{}, data...)
	badCount[10] = 7
	if _, err := DecodeSSTable(badCount); err == nil {
		t.Fatal("wrong entry count accepted")
	}
	nonCanon := append([]byte{}, data[:24]...)
	nonCanon = append(nonCanon, make([]byte, SSTableBlockSize)...)
	nonCanon = append(nonCanon, data[24:]...)
	nonCanon[14] = 2
	if _, err := DecodeSSTable(nonCanon); err == nil {
		t.Fatal("non-canonical trailing block accepted")
	}
}

func TestBloomFilter(t *testing.T) {
	keys := [][]byte{[]byte("alpha"), []byte("beta"), []byte("gamma"), []byte("delta")}
	bits, err := BloomFilter(keys)
	if err != nil || len(bits) != BloomBytes {
		t.Fatalf("bloom len=%d err=%v", len(bits), err)
	}
	again, _ := BloomFilter(keys)
	if !bytes.Equal(bits, again) {
		t.Fatal("bloom not deterministic")
	}
	empty, _ := BloomFilter(nil)
	if !bytes.Equal(empty, make([]byte, BloomBytes)) {
		t.Fatal("empty bloom not zero")
	}
	for _, key := range keys {
		ok, err := BloomMaybe(bits, key)
		if err != nil || !ok {
			t.Fatalf("bloom miss for %q: %v", key, err)
		}
	}
	falseCount := 0
	for _, key := range [][]byte{[]byte("one"), []byte("two"), []byte("three"), []byte("four"), []byte("five"), []byte("absent")} {
		ok, err := BloomMaybe(bits, key)
		if err != nil {
			t.Fatal(err)
		}
		if !ok {
			falseCount++
		}
	}
	if falseCount == 0 {
		t.Fatal("bloom answered true for every absent key")
	}
	if ok, err := BloomMaybe(empty, []byte("anything")); err != nil || ok {
		t.Fatalf("empty bloom maybe=%v err=%v", ok, err)
	}
	if _, err := BloomMaybe(make([]byte, 31), []byte("x")); err == nil {
		t.Fatal("short bloom accepted")
	}
	if _, err := BloomMaybe(bits, nil); err == nil {
		t.Fatal("empty key accepted")
	}
	if _, err := BloomFilter([][]byte{bytes.Repeat([]byte("x"), 33)}); err == nil {
		t.Fatal("oversized key accepted")
	}
}

func TestEngineOperationsAndValidation(t *testing.T) {
	fs := NewMemoryFS()
	store, err := NewStore(fs)
	if err != nil {
		t.Fatal(err)
	}
	if err := store.Put([]byte("b"), []byte("2")); err != nil {
		t.Fatal(err)
	}
	if err := store.Put([]byte("a"), []byte("1")); err != nil {
		t.Fatal(err)
	}
	if err := store.Put([]byte("c"), []byte{}); err != nil {
		t.Fatal(err)
	}
	if value, ok, err := store.Get([]byte("a")); err != nil || !ok || string(value) != "1" {
		t.Fatalf("get a=%q/%v/%v", value, ok, err)
	}
	if value, ok, err := store.Get([]byte("c")); err != nil || !ok || value == nil || len(value) != 0 {
		t.Fatalf("get c=%q/%v/%v", value, ok, err)
	}
	if _, ok, err := store.Get([]byte("zz")); err != nil || ok {
		t.Fatalf("get zz=%v/%v", ok, err)
	}
	if err := store.Put([]byte("a"), []byte("9")); err != nil {
		t.Fatal(err)
	}
	if err := store.Delete([]byte("b")); err != nil {
		t.Fatal(err)
	}
	if err := store.Delete([]byte("missing")); err != nil {
		t.Fatal(err)
	}
	rows, err := store.Scan(nil, nil)
	if err != nil || len(rows) != 2 || string(rows[0].Key) != "a" || string(rows[1].Key) != "c" {
		t.Fatalf("scan all = %#v err=%v", rows, err)
	}
	rows, err = store.Scan([]byte("a"), []byte("c"))
	if err != nil || len(rows) != 1 || string(rows[0].Key) != "a" {
		t.Fatalf("scan a-c = %#v err=%v", rows, err)
	}
	if rows, err = store.Scan([]byte("b"), nil); err != nil || len(rows) != 1 || string(rows[0].Key) != "c" {
		t.Fatalf("scan b- = %#v err=%v", rows, err)
	}
	if rows, err = store.Scan(nil, []byte("b")); err != nil || len(rows) != 1 || string(rows[0].Key) != "a" {
		t.Fatalf("scan -b = %#v err=%v", rows, err)
	}
	if rows, err = store.Scan([]byte("a"), []byte("a")); err != nil || len(rows) != 0 {
		t.Fatalf("scan a-a = %#v err=%v", rows, err)
	}
	if rows, err = store.Scan([]byte("z"), []byte("zz")); err != nil || len(rows) != 0 {
		t.Fatalf("scan z-zz = %#v err=%v", rows, err)
	}
	stats, err := store.Stats()
	if err != nil {
		t.Fatal(err)
	}
	if stats["sstables"] != 0 || stats["memtable_entries"] != 4 || stats["live_keys"] != 2 {
		t.Fatalf("stats = %#v", stats)
	}
	for _, key := range [][]byte{nil, bytes.Repeat([]byte("k"), 33)} {
		if err := store.Put(key, []byte("v")); err == nil {
			t.Fatalf("put bad key accepted: %v", key)
		}
		if _, _, err := store.Get(key); err == nil {
			t.Fatalf("get bad key accepted: %v", key)
		}
		if err := store.Delete(key); err == nil {
			t.Fatalf("del bad key accepted: %v", key)
		}
	}
	if err := store.Put([]byte("k"), bytes.Repeat([]byte("v"), 129)); err == nil {
		t.Fatal("put oversized value accepted")
	}
	if err := store.Put([]byte("k"), nil); err == nil {
		t.Fatal("put nil value accepted")
	}
	if _, err := store.Scan(bytes.Repeat([]byte("a"), 33), nil); err == nil {
		t.Fatal("scan oversized start accepted")
	}
	if _, err := store.Scan(nil, []byte("x")); err != nil {
		t.Fatal(err)
	}
	if _, err := store.Scan([]byte("z"), []byte("a")); err == nil {
		t.Fatal("scan reverse bounds accepted")
	}
	if _, err := NewStore(nil); err == nil {
		t.Fatal("nil FS accepted")
	}
}

func TestFlushCompactionAndLimits(t *testing.T) {
	fs := NewMemoryFS()
	store, _ := NewStore(fs)
	if gen, err := store.Flush(); err != nil || gen != 0 {
		t.Fatalf("empty flush = %d/%v", gen, err)
	}
	if err := store.Put([]byte("a"), []byte("1")); err != nil {
		t.Fatal(err)
	}
	if err := store.Put([]byte("b"), []byte("2")); err != nil {
		t.Fatal(err)
	}
	gen, err := store.Flush()
	if err != nil || gen != 1 {
		t.Fatalf("flush gen=%d err=%v", gen, err)
	}
	if _, exists, _ := fs.Read("wal.log"); exists {
		t.Fatal("wal.log exists after flush")
	}
	if names, _ := fs.Listdir(); len(names) != 1 || names[0] != "sst-00000001.sst" {
		t.Fatalf("files after flush = %v", names)
	}

	auto := NewMemoryFS()
	autoStore, _ := NewStore(auto)
	for i := 0; i < 63; i++ {
		if err := autoStore.Put([]byte(fmt.Sprintf("k%03d", i)), []byte("v")); err != nil {
			t.Fatal(err)
		}
	}
	stats, _ := autoStore.Stats()
	if stats["sstables"] != 0 {
		t.Fatalf("flushed early: %#v", stats)
	}
	if err := autoStore.Put([]byte("k063"), []byte("v")); err != nil {
		t.Fatal(err)
	}
	stats, _ = autoStore.Stats()
	if stats["sstables"] != 1 || stats["memtable_entries"] != 0 {
		t.Fatalf("64-entry auto flush failed: %#v", stats)
	}
	rows, _ := autoStore.Scan(nil, nil)
	if len(rows) != 64 {
		t.Fatalf("scan after auto flush = %d", len(rows))
	}

	byBytes := NewMemoryFS()
	bytesStore, _ := NewStore(byBytes)
	for i := 0; i < 30; i++ {
		if err := bytesStore.Put([]byte(fmt.Sprintf("%04d", i)), bytes.Repeat([]byte("x"), 128)); err != nil {
			t.Fatal(err)
		}
	}
	stats, _ = bytesStore.Stats()
	if stats["sstables"] != 0 {
		t.Fatalf("flushed early by bytes: %#v", stats)
	}
	if err := bytesStore.Put([]byte("0030"), bytes.Repeat([]byte("x"), 128)); err != nil {
		t.Fatal(err)
	}
	stats, _ = bytesStore.Stats()
	if stats["sstables"] != 1 || stats["memtable_entries"] != 0 {
		t.Fatalf("4096-byte auto flush failed: %#v", stats)
	}

	cfs := NewMemoryFS()
	cstore, _ := NewStore(cfs)
	mustPut := func(k, v string) {
		t.Helper()
		if err := cstore.Put([]byte(k), []byte(v)); err != nil {
			t.Fatal(err)
		}
	}
	mustDel := func(k string) {
		t.Helper()
		if err := cstore.Delete([]byte(k)); err != nil {
			t.Fatal(err)
		}
	}
	mustFlush := func() int {
		t.Helper()
		gen, err := cstore.Flush()
		if err != nil {
			t.Fatal(err)
		}
		return gen
	}
	mustPut("a", "old")
	mustPut("b", "old")
	mustFlush()
	mustPut("a", "new")
	mustFlush()
	mustDel("b")
	mustFlush()
	mustPut("c", "1")
	mustFlush()
	stats, _ = cstore.Stats()
	if fmt.Sprint(stats["sst_generations"]) != "[1 2 3 4]" {
		t.Fatalf("generations after 4 flushes: %v", stats["sst_generations"])
	}
	if value, ok, _ := cstore.Get([]byte("a")); !ok || string(value) != "new" {
		t.Fatalf("get a = %q/%v", value, ok)
	}
	if _, ok, _ := cstore.Get([]byte("b")); ok {
		t.Fatal("tombstoned b visible")
	}
	if rows, _ := cstore.Scan(nil, nil); len(rows) != 2 {
		t.Fatalf("scan before compaction = %#v", rows)
	}
	mustPut("d", "2")
	if gen := mustFlush(); gen != 5 {
		t.Fatalf("flush 5 gen=%d", gen)
	}
	stats, _ = cstore.Stats()
	if fmt.Sprint(stats["sst_generations"]) != "[1 2 3 6]" || stats["sstables"] != 4 {
		t.Fatalf("compaction generations = %#v", stats)
	}
	if names, _ := cfs.Listdir(); fmt.Sprint(names) != "[sst-00000001.sst sst-00000002.sst sst-00000003.sst sst-00000006.sst]" {
		t.Fatalf("files after compaction = %v", names)
	}
	mustDel("a")
	if gen := mustFlush(); gen != 7 {
		t.Fatalf("flush 7 gen=%d", gen)
	}
	stats, _ = cstore.Stats()
	if fmt.Sprint(stats["sst_generations"]) != "[1 2 3 8]" {
		t.Fatalf("compaction generations 2 = %#v", stats["sst_generations"])
	}
	merged, _, _ := cfs.Read("sst-00000008.sst")
	entries, err := DecodeSSTable(merged)
	if err != nil || len(entries) != 3 || !entries[0].Tombstone() || string(entries[0].Key) != "a" {
		t.Fatalf("merged tombstone = %#v err=%v", entries, err)
	}
	recovered, err := NewStore(cfs.Clone())
	if err != nil {
		t.Fatal(err)
	}
	if rows, _ := recovered.Scan(nil, nil); len(rows) != 2 || string(rows[0].Key) != "c" {
		t.Fatalf("recovered rows = %#v", rows)
	}
}

func TestRecoveryStaleTmpAndOpenErrors(t *testing.T) {
	fs := NewMemoryFS()
	store, _ := NewStore(fs)
	if err := store.Put([]byte("k"), []byte("v")); err != nil {
		t.Fatal(err)
	}
	if _, err := store.Flush(); err != nil {
		t.Fatal(err)
	}
	if err := fs.Write("sst-00000009.tmp", []byte("partial")); err != nil {
		t.Fatal(err)
	}
	if err := fs.Write("wal.log.tmp", []byte("partial")); err != nil {
		t.Fatal(err)
	}
	if err := fs.Write("unrelated.note", []byte("keep me")); err != nil {
		t.Fatal(err)
	}
	recovered, err := NewStore(fs)
	if err != nil {
		t.Fatal(err)
	}
	if value, ok, _ := recovered.Get([]byte("k")); !ok || string(value) != "v" {
		t.Fatalf("recovered get = %q/%v", value, ok)
	}
	names, _ := fs.Listdir()
	for _, name := range names {
		if strings.HasSuffix(name, ".tmp") {
			t.Fatalf("stale tmp survived: %s", name)
		}
	}
	if note, exists, _ := fs.Read("unrelated.note"); !exists || string(note) != "keep me" {
		t.Fatal("unrelated file removed")
	}
	for _, name := range []string{"sst-00000009.tmp", "wal.log.tmp", "unrelated.note"} {
		_ = fs.Unlink(name)
	}
	if err := fs.Write("sst-00000001.sst", []byte("corrupt")); err != nil {
		t.Fatal(err)
	}
	if _, err := NewStore(fs); err == nil {
		t.Fatal("corrupt sstable accepted")
	}
	zero := NewMemoryFS()
	emptySST, _ := EncodeSSTable(nil)
	if err := zero.Write("sst-00000000.sst", emptySST); err != nil {
		t.Fatal(err)
	}
	if _, err := NewStore(zero); err == nil {
		t.Fatal("zero generation accepted")
	}
	huge := NewMemoryFS()
	if err := huge.Write("wal.log", bytes.Repeat([]byte("x"), MaxWALBytes+1)); err != nil {
		t.Fatal(err)
	}
	if _, err := NewStore(huge); err == nil {
		t.Fatal("oversized WAL accepted")
	}
	badSeq := NewMemoryFS()
	frame, _ := EncodeWalRecord(WalRecord{Seq: 2, Key: []byte("k"), Value: []byte("v")})
	if err := badSeq.Write("wal.log", frame); err != nil {
		t.Fatal(err)
	}
	if _, err := NewStore(badSeq); err == nil {
		t.Fatal("WAL starting at seq 2 accepted")
	}
	maxFS := NewMemoryFS()
	maxStore, _ := NewStore(maxFS)
	if err := maxStore.Put(bytes.Repeat([]byte("k"), 32), bytes.Repeat([]byte("v"), 128)); err != nil {
		t.Fatal(err)
	}
	reopened, err := NewStore(maxFS.Clone())
	if err != nil {
		t.Fatal(err)
	}
	if value, ok, _ := reopened.Get(bytes.Repeat([]byte("k"), 32)); !ok || len(value) != 128 {
		t.Fatalf("max entry recovery failed: len=%d ok=%v", len(value), ok)
	}
}

type recordingFS struct {
	*MemoryFS
	record    bool
	snapshots []map[string][]byte
}

func (r *recordingFS) snap() {
	if r.record {
		r.snapshots = append(r.snapshots, r.Files())
	}
}

func (r *recordingFS) Write(name string, data []byte) error {
	if err := r.MemoryFS.Write(name, data); err != nil {
		return err
	}
	r.snap()
	return nil
}

func (r *recordingFS) Append(name string, data []byte) error {
	if err := r.MemoryFS.Append(name, data); err != nil {
		return err
	}
	r.snap()
	return nil
}

func (r *recordingFS) Rename(src, dst string) error {
	if err := r.MemoryFS.Rename(src, dst); err != nil {
		return err
	}
	r.snap()
	return nil
}

func (r *recordingFS) Unlink(name string) error {
	if err := r.MemoryFS.Unlink(name); err != nil {
		return err
	}
	r.snap()
	return nil
}

func TestCrashSnapshotsReplay(t *testing.T) {
	replay := func(snapshots []map[string][]byte, expected []Entry) {
		t.Helper()
		if len(snapshots) == 0 {
			t.Fatal("no snapshots recorded")
		}
		for i, snap := range snapshots {
			fs := NewMemoryFS()
			for name, data := range snap {
				copied := make([]byte, len(data))
				copy(copied, data)
				if err := fs.Write(name, copied); err != nil {
					t.Fatal(err)
				}
			}
			store, err := NewStore(fs)
			if err != nil {
				t.Fatalf("snapshot %d open: %v", i, err)
			}
			rows, err := store.Scan(nil, nil)
			if err != nil || canonicalJSON(scanJSON(rows)) != canonicalJSON(scanJSON(expected)) {
				t.Fatalf("snapshot %d rows=%s err=%v", i, canonicalJSON(scanJSON(rows)), err)
			}
			if err := store.Put([]byte("z-after"), []byte("ok")); err != nil {
				t.Fatalf("snapshot %d post-put: %v", i, err)
			}
		}
	}
	fs := &recordingFS{MemoryFS: NewMemoryFS()}
	store, _ := NewStore(fs)
	for i := 0; i < 5; i++ {
		if err := store.Put([]byte(fmt.Sprintf("k%d", i)), []byte(fmt.Sprintf("v%d", i))); err != nil {
			t.Fatal(err)
		}
	}
	expected, _ := store.Scan(nil, nil)
	fs.snapshots = nil
	fs.record = true
	if _, err := store.Flush(); err != nil {
		t.Fatal(err)
	}
	fs.record = false
	replay(fs.snapshots, expected)

	cfs := &recordingFS{MemoryFS: NewMemoryFS()}
	cstore, _ := NewStore(cfs)
	for i := 0; i < 4; i++ {
		if err := cstore.Put([]byte(fmt.Sprintf("a%d", i)), []byte(fmt.Sprintf("v%d", i))); err != nil {
			t.Fatal(err)
		}
		if _, err := cstore.Flush(); err != nil {
			t.Fatal(err)
		}
	}
	if err := cstore.Put([]byte("a4"), []byte("v4")); err != nil {
		t.Fatal(err)
	}
	expected, _ = cstore.Scan(nil, nil)
	cfs.snapshots = nil
	cfs.record = true
	if _, err := cstore.Flush(); err != nil {
		t.Fatal(err)
	}
	cfs.record = false
	replay(cfs.snapshots, expected)
}

func TestCodecDifferentialAgainstPython(t *testing.T) {
	pyRaw := runPythonOracle(t, map[string]any{"mode": "codec"})
	var py struct {
		WalFrames  []string        `json:"wal_frames"`
		WalStream  string          `json:"wal_stream"`
		SSTEmpty   string          `json:"sst_empty"`
		SSTSmall   string          `json:"sst_small"`
		SSTMulti   string          `json:"sst_multi"`
		BloomBits  string          `json:"bloom_bits"`
		BloomEmpty string          `json:"bloom_empty"`
		BloomMaybe map[string]bool `json:"bloom_maybe"`
	}
	if err := json.Unmarshal([]byte(pyRaw), &py); err != nil {
		t.Fatalf("decode python codec response: %v\n%s", err, truncateForLog(pyRaw))
	}
	records := []WalRecord{
		{Seq: 1, Key: []byte("k"), Value: []byte("v")},
		{Seq: 2, Key: []byte("k")},
		{Seq: 3, Key: []byte("e"), Value: []byte{}},
		{Seq: 4, Key: bytes.Repeat([]byte("k"), 32), Value: bytes.Repeat([]byte("v"), 128)},
	}
	frames := make([]string, 0, len(records))
	stream := make([]byte, 0)
	for _, rec := range records {
		frame, err := EncodeWalRecord(rec)
		if err != nil {
			t.Fatal(err)
		}
		frames = append(frames, b64e(frame))
		stream = append(stream, frame...)
	}
	small := []Entry{
		{Key: []byte("a"), Value: []byte("1")},
		{Key: []byte("b"), Value: nil},
		{Key: []byte("c"), Value: []byte{}},
	}
	multi := make([]Entry, 20)
	for i := range multi {
		multi[i] = Entry{
			Key:   append([]byte(fmt.Sprintf("%02d", i)), bytes.Repeat([]byte("k"), 30)...),
			Value: bytes.Repeat([]byte("v"), 100),
		}
	}
	emptySST, _ := EncodeSSTable(nil)
	smallSST, _ := EncodeSSTable(small)
	multiSST, _ := EncodeSSTable(multi)
	bloomKeys := [][]byte{[]byte("alpha"), []byte("beta"), []byte("gamma"), []byte("delta")}
	bloomBits, _ := BloomFilter(bloomKeys)
	bloomEmpty, _ := BloomFilter(nil)
	queries := []string{"alpha", "beta", "gamma", "delta", "one", "two", "three", "four", "five", "absent"}
	bloomMaybe := make(map[string]bool)
	for _, query := range queries {
		ok, err := BloomMaybe(bloomBits, []byte(query))
		if err != nil {
			t.Fatal(err)
		}
		bloomMaybe[query] = ok
	}
	got := map[string]any{
		"wal_frames": frames, "wal_stream": b64e(stream),
		"sst_empty": b64e(emptySST), "sst_small": b64e(smallSST),
		"sst_multi": b64e(multiSST), "bloom_bits": b64e(bloomBits),
		"bloom_empty": b64e(bloomEmpty), "bloom_maybe": bloomMaybe,
	}
	if canonicalJSON(got) != pyRaw {
		t.Fatalf("codec differential mismatch\nGo: %s\nPy: %s",
			truncateForLog(canonicalJSON(got)), truncateForLog(pyRaw))
	}
	goFrames := make([]string, len(py.WalFrames))
	for i, frame := range py.WalFrames {
		goFrames[i] = b64e(decodeB64(t, frame))
	}
	if canonicalJSON(goFrames) != canonicalJSON(frames) || py.WalStream != b64e(stream) {
		t.Fatal("wal frame hex differential mismatch")
	}
	decodedWAL, used, err := DecodeWalRecords(decodeB64(t, py.WalStream))
	if err != nil || used != len(stream) || len(decodedWAL) != len(records) {
		t.Fatalf("decode python WAL failed: %d/%d/%v", len(decodedWAL), used, err)
	}
	if decodedWAL[1].Value != nil || decodedWAL[2].Value == nil || len(decodedWAL[2].Value) != 0 {
		t.Fatalf("python WAL tombstone/empty mismatch: %#v", decodedWAL)
	}
	for name, want := range map[string][]Entry{"small": small, "multi": multi, "empty": nil} {
		var encoded string
		switch name {
		case "small":
			encoded = py.SSTSmall
		case "multi":
			encoded = py.SSTMulti
		default:
			encoded = py.SSTEmpty
		}
		entries, err := DecodeSSTable(decodeB64(t, encoded))
		if err != nil || len(entries) != len(want) {
			t.Fatalf("decode python SST %s: len=%d err=%v", name, len(entries), err)
		}
		if name == "small" && (entries[1].Value != nil || entries[2].Value == nil || len(entries[2].Value) != 0) {
			t.Fatalf("python SST tombstone/empty mismatch: %#v", entries)
		}
	}
	if !bytes.Equal(decodeB64(t, py.BloomBits), bloomBits) || !bytes.Equal(decodeB64(t, py.BloomEmpty), bloomEmpty) {
		t.Fatal("bloom bytes differential mismatch")
	}
	for query, want := range py.BloomMaybe {
		if bloomMaybe[query] != want {
			t.Fatalf("bloom_maybe[%s] Go=%v Py=%v", query, bloomMaybe[query], want)
		}
	}
}

func TestScenarioDifferentialAgainstPython(t *testing.T) {
	plans := map[string][]map[string]any{
		"basic": {
			planPut([]byte("b"), []byte("2")),
			planPut([]byte("a"), []byte("1")),
			planPut([]byte("c"), []byte{}),
			planGet([]byte("a")), planGet([]byte("c")), planGet([]byte("zz")),
			planPut([]byte("a"), []byte("9")),
			planDel([]byte("b")), planDel([]byte("missing")),
			planGet([]byte("a")), planGet([]byte("b")),
			planScan(nil, nil), planScan([]byte("a"), []byte("c")),
			planScan([]byte("b"), nil), planScan(nil, []byte("b")),
			planScan([]byte("a"), []byte("a")), planScan([]byte("z"), []byte("zz")),
			planStats(), planFlush(), planStats(), planScan(nil, nil),
		},
		"entry_limit_flush": func() []map[string]any {
			plan := make([]map[string]any, 0, 90)
			for i := 0; i < 64; i++ {
				plan = append(plan, planPut([]byte(fmt.Sprintf("k%03d", i)), []byte(fmt.Sprintf("v%d", i))))
			}
			plan = append(plan, planStats(), planGet([]byte("k000")), planScan(nil, nil))
			for i := 64; i < 70; i++ {
				plan = append(plan, planPut([]byte(fmt.Sprintf("k%03d", i)), []byte(fmt.Sprintf("v%d", i))))
			}
			plan = append(plan, planStats(), planGet([]byte("k069")), planScan(nil, nil))
			return plan
		}(),
		"byte_limit_flush": func() []map[string]any {
			plan := make([]map[string]any, 0, 45)
			for i := 0; i < 30; i++ {
				plan = append(plan, planPut([]byte(fmt.Sprintf("%04d", i)), bytes.Repeat([]byte("x"), 128)))
			}
			plan = append(plan, planStats())
			for i := 30; i < 34; i++ {
				plan = append(plan, planPut([]byte(fmt.Sprintf("%04d", i)), bytes.Repeat([]byte("x"), 128)))
			}
			plan = append(plan, planStats(), planGet([]byte("0030")), planScan(nil, nil))
			return plan
		}(),
		"multiblock_sstable": func() []map[string]any {
			plan := make([]map[string]any, 0, 30)
			for i := 0; i < 20; i++ {
				key := append([]byte(fmt.Sprintf("%02d", i)), bytes.Repeat([]byte("k"), 30)...)
				plan = append(plan, planPut(key, bytes.Repeat([]byte("v"), 100)))
			}
			plan = append(plan, planStats(), planFlush(), planStats(), planScan(nil, nil))
			return plan
		}(),
		"compaction": func() []map[string]any {
			plan := make([]map[string]any, 0, 60)
			for round := 0; round < 6; round++ {
				plan = append(plan,
					planPut([]byte("a"), []byte(fmt.Sprintf("a%d", round))),
					planPut([]byte("b"), []byte(fmt.Sprintf("b%d", round))),
				)
				if round%2 == 0 {
					plan = append(plan, planDel([]byte("c")))
				} else {
					plan = append(plan, planPut([]byte("c"), []byte(fmt.Sprintf("c%d", round))))
				}
				plan = append(plan,
					planPut([]byte("d"), []byte(fmt.Sprintf("d%d", round))),
					planFlush(), planStats(),
				)
			}
			plan = append(plan, planGet([]byte("a")), planGet([]byte("b")),
				planGet([]byte("c")), planScan(nil, nil))
			return plan
		}(),
		"empty_flush": {
			planFlush(), planStats(), planPut([]byte("k"), []byte{}),
			planFlush(), planFlush(), planScan(nil, nil), planStats(),
		},
	}
	for name, plan := range plans {
		t.Run(name, func(t *testing.T) {
			goResult := runScenario(t, plan)
			pyRaw := runPythonOracle(t, map[string]any{"mode": "scenario", "plan": plan})
			if canonicalJSON(goResult) != pyRaw {
				t.Fatalf("scenario mismatch\nGo: %s\nPy: %s",
					truncateForLog(canonicalJSON(goResult)), truncateForLog(pyRaw))
			}
		})
	}
}

func TestScenarioErrorsDifferentialAgainstPython(t *testing.T) {
	badPlans := map[string][]map[string]any{
		"empty_key":    {planPut(nil, []byte("x"))},
		"long_key":     {planPut(bytes.Repeat([]byte("k"), 33), []byte("x"))},
		"long_value":   {planPut([]byte("k"), bytes.Repeat([]byte("v"), 129))},
		"empty_del":    {planDel(nil)},
		"long_get":     {planGet(bytes.Repeat([]byte("k"), 33))},
		"reverse_scan": {planScan([]byte("z"), []byte("a"))},
		"long_start":   {planScan(bytes.Repeat([]byte("a"), 33), nil)},
		"long_end":     {planScan(nil, bytes.Repeat([]byte("z"), 33))},
	}
	for name, plan := range badPlans {
		t.Run(name, func(t *testing.T) {
			goResult := runScenario(t, plan)
			pyRaw := runPythonOracle(t, map[string]any{"mode": "scenario", "plan": plan})
			if canonicalJSON(goResult) != pyRaw {
				t.Fatalf("error scenario mismatch\nGo: %s\nPy: %s",
					truncateForLog(canonicalJSON(goResult)), truncateForLog(pyRaw))
			}
		})
	}
}

func TestRecoveryDifferentialAgainstPython(t *testing.T) {
	baseFS := NewMemoryFS()
	base, _ := NewStore(baseFS)
	if err := base.Put([]byte("k1"), []byte("v1")); err != nil {
		t.Fatal(err)
	}
	if err := base.Put([]byte("k2"), []byte("v2")); err != nil {
		t.Fatal(err)
	}
	if _, err := base.Flush(); err != nil {
		t.Fatal(err)
	}
	if err := base.Put([]byte("k3"), []byte("v3")); err != nil {
		t.Fatal(err)
	}
	if err := base.Put([]byte("k1"), []byte("updated")); err != nil {
		t.Fatal(err)
	}
	if err := base.Delete([]byte("k2")); err != nil {
		t.Fatal(err)
	}
	baseFiles := baseFS.Files()
	wal := append([]byte{}, baseFiles["wal.log"]...)
	sst := append([]byte{}, baseFiles["sst-00000001.sst"]...)
	frames := [][]byte{}
	{
		f, _ := EncodeWalRecord(WalRecord{Seq: 1, Key: []byte("k3"), Value: []byte("v3")})
		frames = append(frames, f)
		f, _ = EncodeWalRecord(WalRecord{Seq: 2, Key: []byte("k1"), Value: []byte("updated")})
		frames = append(frames, f)
		f, _ = EncodeWalRecord(WalRecord{Seq: 3, Key: []byte("k2")})
		frames = append(frames, f)
	}
	if !bytes.Equal(wal, bytes.Join(frames, nil)) {
		t.Fatal("fixture WAL does not match encoded frames")
	}

	type recoverCase struct {
		name  string
		files map[string][]byte
	}
	cases := make([]recoverCase, 0)
	add := func(name string, files map[string][]byte) {
		cases = append(cases, recoverCase{name: name, files: files})
	}
	add("clean", cloneFiles(baseFiles))
	stale := cloneFiles(baseFiles)
	stale["sst-00000009.tmp"] = []byte("partial")
	stale["wal.log.tmp"] = []byte("partial")
	stale["unrelated.note"] = []byte("keep me")
	add("stale_tmp", stale)
	for cut := 0; cut < len(wal); cut++ {
		files := cloneFiles(baseFiles)
		files["wal.log"] = append([]byte{}, wal[:cut]...)
		add(fmt.Sprintf("wal_trunc_%02d", cut), files)
	}
	badCRC := cloneFiles(baseFiles)
	badCRC["wal.log"] = append([]byte{}, wal...)
	badCRC["wal.log"][len(badCRC["wal.log"])-1] ^= 0xff
	add("wal_bad_crc_tail", badCRC)
	badMid := cloneFiles(baseFiles)
	badMid["wal.log"] = append([]byte{}, wal...)
	badMid["wal.log"][8] ^= 0xff
	add("wal_bad_crc_first", badMid)
	garbage := cloneFiles(baseFiles)
	garbage["wal.log"] = append(append([]byte{}, wal...), []byte("garbage-tail")...)
	add("wal_trailing_garbage", garbage)
	badHeader := cloneFiles(baseFiles)
	badHeader["wal.log"] = []byte{1, 0, 0, 0, 3, 1, 0, 0}
	add("wal_bad_header", badHeader)
	dupSeqA, _ := EncodeWalRecord(WalRecord{Seq: 2, Key: []byte("a"), Value: []byte("1")})
	dupSeqB, _ := EncodeWalRecord(WalRecord{Seq: 2, Key: []byte("b"), Value: []byte("2")})
	dupSeq := cloneFiles(baseFiles)
	dupSeq["wal.log"] = append(dupSeqA, dupSeqB...)
	add("wal_non_increasing_seq", dupSeq)
	gapA, _ := EncodeWalRecord(WalRecord{Seq: 1, Key: []byte("a"), Value: []byte("1")})
	gapB, _ := EncodeWalRecord(WalRecord{Seq: 3, Key: []byte("b"), Value: []byte("2")})
	gapSeq := cloneFiles(baseFiles)
	gapSeq["wal.log"] = append(gapA, gapB...)
	add("wal_sequence_gap", gapSeq)
	hugeWAL := cloneFiles(baseFiles)
	hugeWAL["wal.log"] = bytes.Repeat([]byte("x"), MaxWALBytes+1)
	add("wal_too_large", hugeWAL)
	badMagic := cloneFiles(baseFiles)
	badMagic["sst-00000001.sst"] = append([]byte{}, sst...)
	badMagic["sst-00000001.sst"][0] ^= 0xff
	add("sst_bad_magic", badMagic)
	badBloom := cloneFiles(baseFiles)
	badBloom["sst-00000001.sst"] = append([]byte{}, sst...)
	badBloom["sst-00000001.sst"][len(badBloom["sst-00000001.sst"])-1] ^= 1
	add("sst_bad_bloom", badBloom)
	truncSST := cloneFiles(baseFiles)
	truncSST["sst-00000001.sst"] = append([]byte{}, sst[:len(sst)-1]...)
	add("sst_truncated", truncSST)
	zeroGen := cloneFiles(baseFiles)
	emptySST, _ := EncodeSSTable(nil)
	zeroGen["sst-00000000.sst"] = emptySST
	add("sst_zero_generation", zeroGen)
	emptyWAL := cloneFiles(baseFiles)
	emptyWAL["wal.log"] = []byte{}
	add("wal_empty_file", emptyWAL)

	pyCases := make([]map[string]any, 0, len(cases))
	goResults := make([]map[string]any, 0, len(cases))
	for _, c := range cases {
		pyCases = append(pyCases, map[string]any{"name": c.name, "files": caseFilesJSON(c.files)})
		goResults = append(goResults, runRecover(t, c.files))
	}
	pyRaw := runPythonOracle(t, map[string]any{"mode": "recover_batch", "cases": pyCases})
	var py struct {
		Results []json.RawMessage `json:"results"`
	}
	if err := json.Unmarshal([]byte(pyRaw), &py); err != nil {
		t.Fatalf("decode python recover response: %v", err)
	}
	if len(py.Results) != len(goResults) {
		t.Fatalf("recover results count Go=%d Py=%d", len(goResults), len(py.Results))
	}
	for i, c := range cases {
		got := canonicalJSON(goResults[i])
		want := string(py.Results[i])
		if got != want {
			t.Fatalf("recover case %s mismatch\nGo: %s\nPy: %s",
				c.name, truncateForLog(got), truncateForLog(want))
		}
	}
}

func TestStoreInteroperabilityWithPython(t *testing.T) {
	// Go-generated multi-SSTable/completed-WAL store -> Python recovery.
	fs := NewMemoryFS()
	store, _ := NewStore(fs)
	for i := 0; i < 10; i++ {
		if err := store.Put([]byte(fmt.Sprintf("go%02d", i)), bytes.Repeat([]byte("v"), i)); err != nil {
			t.Fatal(err)
		}
	}
	if _, err := store.Flush(); err != nil {
		t.Fatal(err)
	}
	if err := store.Put([]byte("go-live"), []byte("tail")); err != nil {
		t.Fatal(err)
	}
	if err := store.Delete([]byte("go03")); err != nil {
		t.Fatal(err)
	}
	goResult := runRecover(t, fs.Files())
	pyRaw := runPythonOracle(t, map[string]any{
		"mode":  "recover_batch",
		"cases": []map[string]any{{"name": "go-files", "files": caseFilesJSON(fs.Files())}},
	})
	var py struct {
		Results []json.RawMessage `json:"results"`
	}
	if err := json.Unmarshal([]byte(pyRaw), &py); err != nil || len(py.Results) != 1 {
		t.Fatalf("python recover Go files: %v %s", err, pyRaw)
	}
	if canonicalJSON(goResult) != string(py.Results[0]) {
		t.Fatalf("Python rejected/mismatched Go store\nGo: %s\nPy: %s",
			truncateForLog(canonicalJSON(goResult)), truncateForLog(string(py.Results[0])))
	}

	// Python-generated store -> Go recovery (including stale tmp cleanup).
	plan := []map[string]any{
		planPut([]byte("a"), []byte("old")),
		planPut([]byte("b"), []byte("old")),
		planFlush(),
		planPut([]byte("a"), []byte("new")),
		planDel([]byte("b")),
		planFlush(),
	}
	pyScenarioRaw := runPythonOracle(t, map[string]any{"mode": "scenario", "plan": plan})
	var pyScenario struct {
		Files map[string]string `json:"files"`
	}
	if err := json.Unmarshal([]byte(pyScenarioRaw), &pyScenario); err != nil {
		t.Fatal(err)
	}
	files := make(map[string][]byte)
	for name, encoded := range pyScenario.Files {
		files[name] = decodeB64(t, encoded)
	}
	goOpened := runRecover(t, files)
	if goOpened["ok"] != true {
		t.Fatalf("Go failed to open Python store: %#v", goOpened)
	}
	goFiles := goOpened["files"].(map[string]string)
	pyFiles := make(map[string]string)
	for name, data := range files {
		pyFiles[name] = b64e(data)
	}
	if canonicalJSON(goFiles) != canonicalJSON(pyFiles) {
		t.Fatalf("Go recovery changed Python files\nGo: %v\nPy: %v", goFiles, pyFiles)
	}
}

func TestCLIDifferentialAgainstPython(t *testing.T) {
	py := findPython(t)
	root := repoRoot(t)
	tool := filepath.Join(root, "tools", "a2lsm.py")
	goDir := filepath.Join(t.TempDir(), "store")
	pyDir := filepath.Join(t.TempDir(), "store")
	runPythonCLI := func(args []string) (int, []byte, []byte) {
		cmd := exec.Command(py, append([]string{"-I", "-B", tool}, args...)...)
		var stdout, stderr bytes.Buffer
		cmd.Stdout = &stdout
		cmd.Stderr = &stderr
		err := cmd.Run()
		if err == nil {
			return 0, stdout.Bytes(), stderr.Bytes()
		}
		var exitErr *exec.ExitError
		if ok := errorAsExit(err, &exitErr); ok {
			return exitErr.ExitCode(), stdout.Bytes(), stderr.Bytes()
		}
		t.Fatalf("python CLI failed to start: %v", err)
		return -1, nil, nil
	}
	dirFiles := func(dir string) map[string]string {
		entries, err := os.ReadDir(dir)
		if err != nil {
			t.Fatalf("read store dir %s: %v", dir, err)
		}
		out := make(map[string]string)
		for _, entry := range entries {
			if entry.IsDir() {
				continue
			}
			data, err := os.ReadFile(filepath.Join(dir, entry.Name()))
			if err != nil {
				t.Fatal(err)
			}
			out[entry.Name()] = b64e(data)
		}
		return out
	}
	type command struct {
		jsonMode bool
		cmd      []string
	}
	commands := []command{
		{true, []string{"put", "alpha", "one"}},
		{true, []string{"put", "beta", "two"}},
		{true, []string{"put", "empty", ""}},
		{true, []string{"put", "café", "naïve"}},
		{true, []string{"get", "café"}},
		{true, []string{"get", "alpha"}},
		{true, []string{"get", "empty"}},
		{true, []string{"scan"}},
		{true, []string{"scan", "b", "c"}},
		{true, []string{"del", "beta"}},
		{true, []string{"get", "beta"}},
		{false, []string{"get", "alpha"}},
		{false, []string{"scan"}},
		{false, []string{"stats"}},
		{true, []string{"stats"}},
		{true, []string{"put", strings.Repeat("k", 33), "v"}},
		{false, []string{"put", "", "x"}},
		{true, []string{"scan", "z", "a"}},
		{true, []string{"get", strings.Repeat("k", 33)}},
		{true, []string{"del", ""}},
		{true, []string{"put", "k", strings.Repeat("v", 129)}},
		{false, []string{"get", "missing"}},
		{true, []string{"get", "missing"}},
	}
	for i, c := range commands {
		makeArgs := func(dir string) []string {
			args := make([]string, 0, len(c.cmd)+3)
			if c.jsonMode {
				args = append(args, "--json")
			}
			args = append(args, "--dir", dir)
			args = append(args, c.cmd...)
			return args
		}
		pyRC, pyOut, pyErr := runPythonCLI(makeArgs(pyDir))
		var goOut, goErr bytes.Buffer
		goRC := RunCLI(makeArgs(goDir), &goOut, &goErr)
		if goRC != pyRC || !bytes.Equal(goOut.Bytes(), pyOut) || !bytes.Equal(goErr.Bytes(), pyErr) {
			t.Fatalf("CLI step %d %v mismatch\nGo rc=%d out=%q err=%q\nPy rc=%d out=%q err=%q",
				i, c.cmd, goRC, goOut.String(), goErr.String(), pyRC, pyOut, pyErr)
		}
		pyFiles := dirFiles(pyDir)
		goFiles := dirFiles(goDir)
		if canonicalJSON(goFiles) != canonicalJSON(pyFiles) {
			t.Fatalf("CLI step %d %v store files mismatch\nGo: %v\nPy: %v",
				i, c.cmd, goFiles, pyFiles)
		}
	}
}

func errorAsExit(err error, target **exec.ExitError) bool {
	if exitErr, ok := err.(*exec.ExitError); ok {
		*target = exitErr
		return true
	}
	return false
}

func TestDiskFSPersistence(t *testing.T) {
	dir := filepath.Join(t.TempDir(), "store")
	store, err := OpenStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	if err := store.Put([]byte("alpha"), []byte("one")); err != nil {
		t.Fatal(err)
	}
	if err := store.Put([]byte("beta"), []byte("two")); err != nil {
		t.Fatal(err)
	}
	if _, err := store.Flush(); err != nil {
		t.Fatal(err)
	}
	if err := store.Put([]byte("gamma"), []byte{}); err != nil {
		t.Fatal(err)
	}
	reopened, err := OpenStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	rows, err := reopened.Scan(nil, nil)
	if err != nil || len(rows) != 3 || string(rows[0].Key) != "alpha" ||
		string(rows[2].Key) != "gamma" || rows[2].Value == nil || len(rows[2].Value) != 0 {
		t.Fatalf("disk rows=%#v err=%v", rows, err)
	}
	stats, err := reopened.Stats()
	if err != nil || stats["sstables"] != 1 || stats["live_keys"] != 3 {
		t.Fatalf("disk stats=%#v err=%v", stats, err)
	}
}
