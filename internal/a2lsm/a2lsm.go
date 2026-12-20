// Package a2lsm is an independent Go implementation of the Pebble-lite
// LSM-tree KV format and engine documented in docs/architecture/a2lsm.md.
//
// It is the Go differential oracle for the Python host reference
// (tools/a2lsm.py). Both sides implement the same bounded on-disk contract:
// CRC32-protected sequential WAL records, a 4 KiB/64-entry MemTable, canonical
// 1 KiB-block SSTables with a 32-byte Bloom filter, and 2-way newest-generation
// compaction through temp-file + atomic rename/unlink. The tests compare Go
// and Python byte-for-byte over codec vectors, operation plans, recovery
// states and CLI output.
//
// Host-only: no guest code, sockets, or hardware access.
package a2lsm

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"hash/crc32"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
)

const (
	MaxKeyBytes         = 32
	MaxValueBytes       = 128
	MemtableLimitBytes  = 4096
	MemtableMaxEntries  = 64
	CompactionTrigger   = 4
	SSTableBlockSize    = 1024
	SSTableHeaderSize   = 24
	BloomBytes          = 32
	BloomHashes         = 3
	MaxSSTableBytes     = 65536
	MaxWALBytes         = 65536
	WalPut              = 1
	WalDel              = 2
	sstableVersion      = 1
	walHeaderSize       = 8
	walCRCSize          = 4
	sstableEntryHdrSize = 4
	walName             = "wal.log"
	sstTmpSuffix        = ".tmp"
)

var (
	sstableMagic    = [6]byte{'A', '2', 'S', 'S', 'T', '1'}
	sstableNameExpr = regexp.MustCompile(`^sst-(\d{8})\.sst$`)
)

// LsmError is an invalid API value, corrupt store file, or unsupported state.
// It mirrors tools/a2lsm.py's LsmError class.
type LsmError struct{ msg string }

func (e *LsmError) Error() string { return e.msg }

func errf(format string, args ...any) error {
	return &LsmError{msg: fmt.Sprintf(format, args...)}
}

// IsLsmError reports whether err is an *LsmError.
func IsLsmError(err error) bool {
	_, ok := err.(*LsmError)
	return ok
}

// Entry is one MemTable/SSTable entry. A nil Value is a deletion tombstone;
// a non-nil zero-length Value is an ordinary empty value.
type Entry struct {
	Key   []byte
	Value []byte
}

// Tombstone reports whether e is a deletion tombstone.
func (e Entry) Tombstone() bool { return e.Value == nil }

// WalRecord is one sequential WAL record. A nil Value is a deletion.
type WalRecord struct {
	Seq   uint32
	Key   []byte
	Value []byte
}

// Delete reports whether r is a deletion record.
func (r WalRecord) Delete() bool { return r.Value == nil }

func cloneBytes(b []byte) []byte {
	if b == nil {
		return nil
	}
	out := make([]byte, len(b))
	copy(out, b)
	return out
}

func checkKey(key []byte) ([]byte, error) {
	if len(key) < 1 || len(key) > MaxKeyBytes {
		return nil, errf("key length must be 1..%d bytes, got %d", MaxKeyBytes, len(key))
	}
	return cloneBytes(key), nil
}

func checkValue(value []byte) ([]byte, error) {
	if len(value) > MaxValueBytes {
		return nil, errf("value length must be 0..%d bytes, got %d", MaxValueBytes, len(value))
	}
	return cloneBytes(value), nil
}

func checkEntry(entry Entry) (Entry, error) {
	key, err := checkKey(entry.Key)
	if err != nil {
		return Entry{}, err
	}
	if entry.Value == nil {
		return Entry{Key: key}, nil
	}
	value, err := checkValue(entry.Value)
	if err != nil {
		return Entry{}, err
	}
	return Entry{Key: key, Value: value}, nil
}

func entryBytes(entry Entry) int {
	valueLen := 0
	if entry.Value != nil {
		valueLen = len(entry.Value)
	}
	return sstableEntryHdrSize + len(entry.Key) + valueLen
}

// EncodeWalRecord encodes one WAL frame (8-byte header + key + value + LE CRC32).
func EncodeWalRecord(record WalRecord) ([]byte, error) {
	if record.Seq == 0 {
		return nil, errf("WAL seq out of uint32 range")
	}
	key, err := checkKey(record.Key)
	if err != nil {
		return nil, err
	}
	var op byte
	var value []byte
	if record.Value == nil {
		op = WalDel
	} else {
		op = WalPut
		value, err = checkValue(record.Value)
		if err != nil {
			return nil, err
		}
	}
	body := make([]byte, walHeaderSize+len(key)+len(value))
	binary.LittleEndian.PutUint32(body[0:4], record.Seq)
	body[4] = op
	body[5] = byte(len(key))
	binary.LittleEndian.PutUint16(body[6:8], uint16(len(value)))
	copy(body[walHeaderSize:], key)
	copy(body[walHeaderSize+len(key):], value)
	out := make([]byte, len(body)+walCRCSize)
	copy(out, body)
	binary.LittleEndian.PutUint32(out[len(body):], crc32.ChecksumIEEE(body))
	return out, nil
}

// DecodeWalRecords decodes the valid prefix of a WAL byte stream and returns
// (records, consumed bytes). Truncated/invalid/CRC-bad tails stop decoding;
// valid-CRC non-increasing sequence numbers are corruption and return an error.
func DecodeWalRecords(data []byte) ([]WalRecord, int, error) {
	records := make([]WalRecord, 0)
	off := 0
	for off < len(data) {
		remaining := len(data) - off
		if remaining < walHeaderSize {
			break
		}
		seq := binary.LittleEndian.Uint32(data[off : off+4])
		op := data[off+4]
		keyLen := int(data[off+5])
		valueLen := int(binary.LittleEndian.Uint16(data[off+6 : off+8]))
		if seq == 0 || (op != WalPut && op != WalDel) ||
			keyLen < 1 || keyLen > MaxKeyBytes || valueLen > MaxValueBytes ||
			(op == WalDel && valueLen != 0) {
			break
		}
		total := walHeaderSize + keyLen + valueLen + walCRCSize
		if remaining < total {
			break
		}
		bodyEnd := off + walHeaderSize + keyLen + valueLen
		storedCRC := binary.LittleEndian.Uint32(data[bodyEnd : bodyEnd+walCRCSize])
		if storedCRC != crc32.ChecksumIEEE(data[off:bodyEnd]) {
			break
		}
		keyStart := off + walHeaderSize
		key := cloneBytes(data[keyStart : keyStart+keyLen])
		var value []byte
		if op == WalPut {
			value = cloneBytes(data[keyStart+keyLen : bodyEnd])
		}
		if len(records) > 0 && seq <= records[len(records)-1].Seq {
			return nil, 0, errf("WAL sequence numbers must strictly increase")
		}
		records = append(records, WalRecord{Seq: seq, Key: key, Value: value})
		off += total
	}
	return records, off, nil
}

func fnv1a(key []byte, basis uint32) uint32 {
	h := basis
	for _, b := range key {
		h ^= uint32(b)
		h *= 0x01000193
	}
	return h
}

// BloomFilter builds the canonical 32-byte (256-bit, 3-hash) Bloom filter.
func BloomFilter(keys [][]byte) ([]byte, error) {
	bits := make([]byte, BloomBytes)
	for _, key := range keys {
		raw, err := checkKey(key)
		if err != nil {
			return nil, err
		}
		h1 := fnv1a(raw, 0x811c9dc5)
		h2 := fnv1a(raw, 0x9e3779b9)
		for i := 0; i < BloomHashes; i++ {
			idx := int((h1 + uint32(i)*h2) % uint32(BloomBytes*8))
			bits[idx/8] |= 1 << uint(idx%8)
		}
	}
	return bits, nil
}

// BloomMaybe queries a canonical Bloom filter; false means definitely absent.
func BloomMaybe(bits, key []byte) (bool, error) {
	if len(bits) != BloomBytes {
		return false, errf("bloom filter must be %d bytes", BloomBytes)
	}
	raw, err := checkKey(key)
	if err != nil {
		return false, err
	}
	h1 := fnv1a(raw, 0x811c9dc5)
	h2 := fnv1a(raw, 0x9e3779b9)
	for i := 0; i < BloomHashes; i++ {
		idx := int((h1 + uint32(i)*h2) % uint32(BloomBytes*8))
		if bits[idx/8]&(1<<uint(idx%8)) == 0 {
			return false, nil
		}
	}
	return true, nil
}

// EncodeSSTable encodes sorted unique entries as a canonical immutable SSTable.
func EncodeSSTable(entries []Entry) ([]byte, error) {
	items := make([]Entry, 0, len(entries))
	for _, raw := range entries {
		entry, err := checkEntry(raw)
		if err != nil {
			return nil, err
		}
		if len(items) > 0 && bytes.Compare(entry.Key, items[len(items)-1].Key) <= 0 {
			return nil, errf("SSTable keys must be strictly increasing")
		}
		items = append(items, entry)
	}
	blocks := make([][]byte, 0)
	current := make([]byte, 0, SSTableBlockSize)
	for _, entry := range items {
		var value []byte
		op := byte(WalPut)
		if entry.Value == nil {
			op = WalDel
			value = []byte{}
		} else {
			value = entry.Value
		}
		record := make([]byte, sstableEntryHdrSize+len(entry.Key)+len(value))
		record[0] = op
		record[1] = byte(len(entry.Key))
		binary.LittleEndian.PutUint16(record[2:4], uint16(len(value)))
		copy(record[4:], entry.Key)
		copy(record[4+len(entry.Key):], value)
		if len(record) > SSTableBlockSize {
			return nil, errf("entry does not fit in 1 KiB block")
		}
		if len(current)+len(record) > SSTableBlockSize {
			current = append(current, make([]byte, SSTableBlockSize-len(current))...)
			blocks = append(blocks, current)
			current = make([]byte, 0, SSTableBlockSize)
		}
		current = append(current, record...)
	}
	if len(current) > 0 {
		current = append(current, make([]byte, SSTableBlockSize-len(current))...)
		blocks = append(blocks, current)
	}
	keys := make([][]byte, len(items))
	for i, entry := range items {
		keys[i] = entry.Key
	}
	bloom, err := BloomFilter(keys)
	if err != nil {
		return nil, err
	}
	header := make([]byte, SSTableHeaderSize)
	copy(header[0:6], sstableMagic[:])
	header[6] = sstableVersion
	header[7] = 0
	binary.LittleEndian.PutUint16(header[8:10], SSTableBlockSize)
	binary.LittleEndian.PutUint32(header[10:14], uint32(len(items)))
	binary.LittleEndian.PutUint32(header[14:18], uint32(len(blocks)))
	binary.LittleEndian.PutUint16(header[18:20], BloomBytes)
	binary.LittleEndian.PutUint32(header[20:24], 0)
	totalLen := SSTableHeaderSize + len(blocks)*SSTableBlockSize + BloomBytes
	if totalLen > MaxSSTableBytes {
		return nil, errf("SSTable exceeds %d bytes (%d)", MaxSSTableBytes, totalLen)
	}
	out := make([]byte, 0, totalLen)
	out = append(out, header...)
	for _, block := range blocks {
		out = append(out, block...)
	}
	out = append(out, bloom...)
	return out, nil
}

// DecodeSSTable strictly decodes one canonical SSTable file.
func DecodeSSTable(data []byte) ([]Entry, error) {
	if len(data) < SSTableHeaderSize {
		return nil, errf("truncated SSTable header")
	}
	if len(data) > MaxSSTableBytes {
		return nil, errf("SSTable exceeds %d bytes", MaxSSTableBytes)
	}
	if !bytes.Equal(data[0:6], sstableMagic[:]) {
		return nil, errf("bad SSTable magic")
	}
	version := data[6]
	reserved1 := data[7]
	blockSize := binary.LittleEndian.Uint16(data[8:10])
	entryCount := binary.LittleEndian.Uint32(data[10:14])
	dataBlocks := binary.LittleEndian.Uint32(data[14:18])
	bloomBytes := binary.LittleEndian.Uint16(data[18:20])
	reserved2 := binary.LittleEndian.Uint32(data[20:24])
	if version != sstableVersion {
		return nil, errf("unsupported SSTable version %d", version)
	}
	if reserved1 != 0 || reserved2 != 0 {
		return nil, errf("nonzero SSTable reserved field")
	}
	if blockSize != SSTableBlockSize {
		return nil, errf("unexpected SSTable block size %d", blockSize)
	}
	if bloomBytes != BloomBytes {
		return nil, errf("unexpected SSTable bloom size %d", bloomBytes)
	}
	dataEnd64 := int64(SSTableHeaderSize) + int64(dataBlocks)*int64(SSTableBlockSize)
	expectedLen64 := dataEnd64 + int64(BloomBytes)
	if expectedLen64 > MaxSSTableBytes {
		return nil, errf("SSTable length exceeds cap")
	}
	if int64(len(data)) != expectedLen64 {
		return nil, errf("SSTable length mismatch: expected %d, got %d", expectedLen64, len(data))
	}
	dataEnd := int(dataEnd64)
	entries := make([]Entry, 0)
	for blockIndex := 0; blockIndex < int(dataBlocks); blockIndex++ {
		start := SSTableHeaderSize + blockIndex*SSTableBlockSize
		block := data[start : start+SSTableBlockSize]
		at := 0
		for at < SSTableBlockSize {
			op := block[at]
			if op == 0 {
				for j := at; j < SSTableBlockSize; j++ {
					if block[j] != 0 {
						return nil, errf("nonzero SSTable block padding")
					}
				}
				break
			}
			if at+sstableEntryHdrSize > SSTableBlockSize {
				return nil, errf("truncated SSTable entry header")
			}
			op = block[at]
			keyLen := int(block[at+1])
			valueLen := int(binary.LittleEndian.Uint16(block[at+2 : at+4]))
			if op != WalPut && op != WalDel {
				return nil, errf("invalid SSTable entry op %d", op)
			}
			if keyLen < 1 || keyLen > MaxKeyBytes {
				return nil, errf("invalid SSTable entry key length")
			}
			if valueLen > MaxValueBytes {
				return nil, errf("invalid SSTable entry value length")
			}
			if op == WalDel && valueLen != 0 {
				return nil, errf("tombstone SSTable entry has value bytes")
			}
			size := sstableEntryHdrSize + keyLen + valueLen
			if at+size > SSTableBlockSize {
				return nil, errf("SSTable entry crosses 1 KiB block boundary")
			}
			keyStart := at + sstableEntryHdrSize
			key := cloneBytes(block[keyStart : keyStart+keyLen])
			var value []byte
			if op == WalPut {
				value = cloneBytes(block[keyStart+keyLen : keyStart+keyLen+valueLen])
			}
			if len(entries) > 0 && bytes.Compare(key, entries[len(entries)-1].Key) <= 0 {
				return nil, errf("SSTable keys not strictly increasing")
			}
			entries = append(entries, Entry{Key: key, Value: value})
			at += size
		}
	}
	if len(entries) != int(entryCount) {
		return nil, errf("SSTable entry count mismatch: header %d, decoded %d", entryCount, len(entries))
	}
	keys := make([][]byte, len(entries))
	for i, entry := range entries {
		keys[i] = entry.Key
	}
	expectedBloom, err := BloomFilter(keys)
	if err != nil {
		return nil, err
	}
	if !bytes.Equal(data[dataEnd:dataEnd+BloomBytes], expectedBloom) {
		return nil, errf("SSTable Bloom filter mismatch")
	}
	canonical, err := EncodeSSTable(entries)
	if err != nil {
		return nil, err
	}
	if !bytes.Equal(canonical, data) {
		return nil, errf("non-canonical SSTable block layout or padding")
	}
	return entries, nil
}

func checkFSName(name string) error {
	if name == "" {
		return errf("file name must be a non-empty string")
	}
	if strings.ContainsAny(name, "/\\\x00") || name == "." || name == ".." {
		return errf("invalid flat store file name %q", name)
	}
	return nil
}

// FS is the flat-file store filesystem contract used by Store.
type FS interface {
	Listdir() ([]string, error)
	Read(name string) (data []byte, exists bool, err error)
	Write(name string, data []byte) error
	Append(name string, data []byte) error
	Rename(src, dst string) error
	Unlink(name string) error
}

// MemoryFS is a deterministic in-memory flat filesystem for tests/snapshots.
type MemoryFS struct {
	files map[string][]byte
}

// NewMemoryFS creates an empty MemoryFS.
func NewMemoryFS() *MemoryFS { return &MemoryFS{files: make(map[string][]byte)} }

// Clone returns an independent copy of the filesystem state.
func (fs *MemoryFS) Clone() *MemoryFS {
	other := NewMemoryFS()
	for name, data := range fs.files {
		other.files[name] = cloneBytes(data)
	}
	return other
}

// Files returns a sorted snapshot name -> file bytes map.
func (fs *MemoryFS) Files() map[string][]byte {
	out := make(map[string][]byte, len(fs.files))
	for name, data := range fs.files {
		out[name] = cloneBytes(data)
	}
	return out
}

// PutFile writes a file directly (useful for recovery fixtures).
func (fs *MemoryFS) PutFile(name string, data []byte) error {
	return fs.Write(name, data)
}

func (fs *MemoryFS) Listdir() ([]string, error) {
	names := make([]string, 0, len(fs.files))
	for name := range fs.files {
		names = append(names, name)
	}
	sort.Strings(names)
	return names, nil
}

func (fs *MemoryFS) Read(name string) ([]byte, bool, error) {
	if err := checkFSName(name); err != nil {
		return nil, false, err
	}
	data, ok := fs.files[name]
	if !ok {
		return nil, false, nil
	}
	return cloneBytes(data), true, nil
}

func (fs *MemoryFS) Write(name string, data []byte) error {
	if err := checkFSName(name); err != nil {
		return err
	}
	fs.files[name] = cloneBytes(data)
	return nil
}

func (fs *MemoryFS) Append(name string, data []byte) error {
	if err := checkFSName(name); err != nil {
		return err
	}
	fs.files[name] = append(fs.files[name], cloneBytes(data)...)
	return nil
}

func (fs *MemoryFS) Rename(src, dst string) error {
	if err := checkFSName(src); err != nil {
		return err
	}
	if err := checkFSName(dst); err != nil {
		return err
	}
	data, ok := fs.files[src]
	if !ok {
		return errf("rename source missing: %s", src)
	}
	delete(fs.files, src)
	fs.files[dst] = data
	return nil
}

func (fs *MemoryFS) Unlink(name string) error {
	if err := checkFSName(name); err != nil {
		return err
	}
	delete(fs.files, name)
	return nil
}

// DiskFS is a real-directory flat filesystem with fsync and atomic rename.
type DiskFS struct {
	dir string
}

// NewDiskFS creates (if needed) and wraps a real store directory.
func NewDiskFS(dir string) (*DiskFS, error) {
	if dir == "" {
		return nil, errf("store directory must be a path string")
	}
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, errf("cannot create store directory %s: %v", dir, err)
	}
	return &DiskFS{dir: dir}, nil
}

// Dir returns the wrapped directory.
func (fs *DiskFS) Dir() string { return fs.dir }

func (fs *DiskFS) path(name string) (string, error) {
	if err := checkFSName(name); err != nil {
		return "", err
	}
	return filepath.Join(fs.dir, name), nil
}

func (fs *DiskFS) Listdir() ([]string, error) {
	entries, err := os.ReadDir(fs.dir)
	if err != nil {
		return nil, errf("cannot list store directory: %v", err)
	}
	names := make([]string, 0, len(entries))
	for _, entry := range entries {
		info, err := os.Stat(filepath.Join(fs.dir, entry.Name()))
		if err != nil {
			continue
		}
		if info.Mode().IsRegular() {
			names = append(names, entry.Name())
		}
	}
	sort.Strings(names)
	return names, nil
}

func (fs *DiskFS) Read(name string) ([]byte, bool, error) {
	path, err := fs.path(name)
	if err != nil {
		return nil, false, err
	}
	data, err := os.ReadFile(path)
	if err != nil {
		if os.IsNotExist(err) {
			return nil, false, nil
		}
		return nil, false, errf("read %s: %v", name, err)
	}
	return data, true, nil
}

func (fs *DiskFS) Write(name string, data []byte) error {
	path, err := fs.path(name)
	if err != nil {
		return err
	}
	f, err := os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, 0o644)
	if err != nil {
		return errf("write %s: %v", name, err)
	}
	if _, err := f.Write(data); err != nil {
		f.Close()
		return errf("write %s: %v", name, err)
	}
	if err := f.Sync(); err != nil {
		f.Close()
		return errf("write %s: %v", name, err)
	}
	if err := f.Close(); err != nil {
		return errf("write %s: %v", name, err)
	}
	return nil
}

func (fs *DiskFS) Append(name string, data []byte) error {
	path, err := fs.path(name)
	if err != nil {
		return err
	}
	f, err := os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_APPEND, 0o644)
	if err != nil {
		return errf("append %s: %v", name, err)
	}
	if _, err := f.Write(data); err != nil {
		f.Close()
		return errf("append %s: %v", name, err)
	}
	if err := f.Sync(); err != nil {
		f.Close()
		return errf("append %s: %v", name, err)
	}
	if err := f.Close(); err != nil {
		return errf("append %s: %v", name, err)
	}
	return nil
}

func (fs *DiskFS) syncDir() {
	f, err := os.Open(fs.dir)
	if err != nil {
		return
	}
	_ = f.Sync()
	_ = f.Close()
}

func (fs *DiskFS) Rename(src, dst string) error {
	srcPath, err := fs.path(src)
	if err != nil {
		return err
	}
	dstPath, err := fs.path(dst)
	if err != nil {
		return err
	}
	if err := os.Rename(srcPath, dstPath); err != nil {
		return errf("rename %s -> %s: %v", src, dst, err)
	}
	fs.syncDir()
	return nil
}

func (fs *DiskFS) Unlink(name string) error {
	path, err := fs.path(name)
	if err != nil {
		return err
	}
	if err := os.Remove(path); err != nil {
		if os.IsNotExist(err) {
			return nil
		}
		return errf("unlink %s: %v", name, err)
	}
	fs.syncDir()
	return nil
}

// Store is a deterministic Pebble-lite LSM KV store over an FS.
type Store struct {
	fs            FS
	memtable      map[string]Entry
	memtableBytes int
	sstables      []int
	sstEntries    map[int][]Entry
	sstBloom      map[int][]byte
	walSeq        uint64
}

// NewStore opens/recover a store over fs.
func NewStore(fs FS) (*Store, error) {
	if fs == nil {
		return nil, errf("fs must be MemoryFS or DiskFS")
	}
	s := &Store{
		fs:         fs,
		memtable:   make(map[string]Entry),
		sstables:   make([]int, 0),
		sstEntries: make(map[int][]Entry),
		sstBloom:   make(map[int][]byte),
		walSeq:     1,
	}
	if err := s.recover(); err != nil {
		return nil, err
	}
	return s, nil
}

// OpenStore opens a store directory on disk.
func OpenStore(dir string) (*Store, error) {
	fs, err := NewDiskFS(dir)
	if err != nil {
		return nil, err
	}
	return NewStore(fs)
}

func (s *Store) putMemtable(entry Entry) {
	key := string(entry.Key)
	if old, ok := s.memtable[key]; ok {
		s.memtableBytes -= entryBytes(old)
	}
	s.memtable[key] = entry
	s.memtableBytes += entryBytes(entry)
}

func parseGeneration(name string) (int, bool, error) {
	match := sstableNameExpr.FindStringSubmatch(name)
	if match == nil {
		return 0, false, nil
	}
	gen := 0
	for _, c := range match[1] {
		gen = gen*10 + int(c-'0')
	}
	if gen <= 0 {
		return 0, false, errf("invalid SSTable generation in %s", name)
	}
	return gen, true, nil
}

func (s *Store) loadSSTable(gen int) error {
	name := fmt.Sprintf("sst-%08d.sst", gen)
	raw, exists, err := s.fs.Read(name)
	if err != nil {
		return err
	}
	if !exists {
		return errf("missing SSTable %s", name)
	}
	entries, err := DecodeSSTable(raw)
	if err != nil {
		return err
	}
	s.sstEntries[gen] = entries
	keys := make([][]byte, len(entries))
	for i, entry := range entries {
		keys[i] = entry.Key
	}
	bloom, err := BloomFilter(keys)
	if err != nil {
		return err
	}
	s.sstBloom[gen] = bloom
	return nil
}

func (s *Store) recover() error {
	names, err := s.fs.Listdir()
	if err != nil {
		return err
	}
	for _, name := range names {
		if strings.HasSuffix(name, sstTmpSuffix) {
			if err := s.fs.Unlink(name); err != nil {
				return err
			}
		}
	}
	generations := make([]int, 0)
	for _, name := range names {
		gen, ok, err := parseGeneration(name)
		if err != nil {
			return err
		}
		if ok {
			generations = append(generations, gen)
		}
	}
	sort.Ints(generations)
	for i := 1; i < len(generations); i++ {
		if generations[i] == generations[i-1] {
			return errf("duplicate SSTable generation")
		}
	}
	s.sstables = generations
	for _, gen := range generations {
		if err := s.loadSSTable(gen); err != nil {
			return err
		}
	}
	raw, exists, err := s.fs.Read(walName)
	if err != nil {
		return err
	}
	if !exists {
		s.walSeq = 1
		return nil
	}
	if len(raw) > MaxWALBytes {
		return errf("WAL exceeds %d bytes", MaxWALBytes)
	}
	records, validLen, err := DecodeWalRecords(raw)
	if err != nil {
		return err
	}
	for index, record := range records {
		if record.Seq != uint32(index+1) {
			return errf("WAL sequence must start at 1 and increase by 1")
		}
		s.putMemtable(Entry{Key: record.Key, Value: record.Value})
	}
	s.walSeq = uint64(len(records)) + 1
	if validLen != len(raw) {
		if validLen == 0 {
			if err := s.fs.Unlink(walName); err != nil {
				return err
			}
		} else {
			tmp := walName + sstTmpSuffix
			if err := s.fs.Write(tmp, raw[:validLen]); err != nil {
				return err
			}
			if err := s.fs.Rename(tmp, walName); err != nil {
				return err
			}
		}
	}
	return nil
}

func (s *Store) appendWAL(entry Entry) error {
	if s.walSeq > 0xffffffff {
		return errf("WAL sequence exhausted")
	}
	frame, err := EncodeWalRecord(WalRecord{
		Seq:   uint32(s.walSeq),
		Key:   entry.Key,
		Value: entry.Value,
	})
	if err != nil {
		return err
	}
	if err := s.fs.Append(walName, frame); err != nil {
		return err
	}
	s.walSeq++
	return nil
}

func (s *Store) maxGeneration() int {
	if len(s.sstables) == 0 {
		return 0
	}
	return s.sstables[len(s.sstables)-1]
}

func (s *Store) writeSSTable(entries []Entry) (int, error) {
	data, err := EncodeSSTable(entries)
	if err != nil {
		return 0, err
	}
	gen := s.maxGeneration() + 1
	if gen > 99999999 {
		return 0, errf("SSTable generation exhausted")
	}
	tmp := fmt.Sprintf("sst-%08d%s", gen, sstTmpSuffix)
	final := fmt.Sprintf("sst-%08d.sst", gen)
	if err := s.fs.Write(tmp, data); err != nil {
		return 0, err
	}
	if err := s.fs.Rename(tmp, final); err != nil {
		return 0, err
	}
	s.sstables = append(s.sstables, gen)
	sort.Ints(s.sstables)
	s.sstEntries[gen] = entries
	keys := make([][]byte, len(entries))
	for i, entry := range entries {
		keys[i] = entry.Key
	}
	bloom, err := BloomFilter(keys)
	if err != nil {
		return 0, err
	}
	s.sstBloom[gen] = bloom
	return gen, nil
}

// Flush writes the MemTable to a new immutable SSTable and unlinks the WAL.
// It returns 0 when the MemTable is empty, otherwise the new generation.
func (s *Store) Flush() (int, error) {
	if len(s.memtable) == 0 {
		return 0, nil
	}
	entries := make([]Entry, 0, len(s.memtable))
	for _, entry := range s.memtable {
		entries = append(entries, entry)
	}
	sort.Slice(entries, func(i, j int) bool {
		return bytes.Compare(entries[i].Key, entries[j].Key) < 0
	})
	gen, err := s.writeSSTable(entries)
	if err != nil {
		return 0, err
	}
	if err := s.fs.Unlink(walName); err != nil {
		return 0, err
	}
	s.memtable = make(map[string]Entry)
	s.memtableBytes = 0
	s.walSeq = 1
	for len(s.sstables) > CompactionTrigger {
		if err := s.compactTwoNewest(); err != nil {
			return 0, err
		}
	}
	return gen, nil
}

func (s *Store) compactTwoNewest() error {
	if len(s.sstables) < 2 {
		return nil
	}
	oldA := s.sstables[len(s.sstables)-2]
	oldB := s.sstables[len(s.sstables)-1]
	merged := make(map[string]Entry)
	for _, entry := range s.sstEntries[oldA] {
		merged[string(entry.Key)] = entry
	}
	for _, entry := range s.sstEntries[oldB] {
		merged[string(entry.Key)] = entry
	}
	keys := make([]string, 0, len(merged))
	for key := range merged {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	entries := make([]Entry, 0, len(keys))
	for _, key := range keys {
		entries = append(entries, merged[key])
	}
	newGen := s.maxGeneration() + 1
	if newGen > 99999999 {
		return errf("SSTable generation exhausted")
	}
	data, err := EncodeSSTable(entries)
	if err != nil {
		return err
	}
	tmp := fmt.Sprintf("sst-%08d%s", newGen, sstTmpSuffix)
	final := fmt.Sprintf("sst-%08d.sst", newGen)
	if err := s.fs.Write(tmp, data); err != nil {
		return err
	}
	if err := s.fs.Rename(tmp, final); err != nil {
		return err
	}
	if err := s.fs.Unlink(fmt.Sprintf("sst-%08d.sst", oldA)); err != nil {
		return err
	}
	if err := s.fs.Unlink(fmt.Sprintf("sst-%08d.sst", oldB)); err != nil {
		return err
	}
	survivors := make([]int, 0, len(s.sstables))
	for _, gen := range s.sstables {
		if gen != oldA && gen != oldB {
			survivors = append(survivors, gen)
		}
	}
	s.sstables = append(survivors, newGen)
	sort.Ints(s.sstables)
	delete(s.sstEntries, oldA)
	delete(s.sstEntries, oldB)
	delete(s.sstBloom, oldA)
	delete(s.sstBloom, oldB)
	s.sstEntries[newGen] = entries
	bloom, err := BloomFilter(keysToBytes(entries))
	if err != nil {
		return err
	}
	s.sstBloom[newGen] = bloom
	return nil
}

func keysToBytes(entries []Entry) [][]byte {
	keys := make([][]byte, len(entries))
	for i, entry := range entries {
		keys[i] = entry.Key
	}
	return keys
}

func (s *Store) maybeFlush() error {
	if s.memtableBytes >= MemtableLimitBytes || len(s.memtable) >= MemtableMaxEntries {
		_, err := s.Flush()
		return err
	}
	return nil
}

// Put appends a PUT WAL record, updates the MemTable and auto-flushes on limits.
func (s *Store) Put(key, value []byte) error {
	rawKey, err := checkKey(key)
	if err != nil {
		return err
	}
	if value == nil {
		return errf("value must be bytes-like")
	}
	rawValue, err := checkValue(value)
	if err != nil {
		return err
	}
	entry := Entry{Key: rawKey, Value: rawValue}
	if err := s.appendWAL(entry); err != nil {
		return err
	}
	s.putMemtable(entry)
	return s.maybeFlush()
}

// Delete appends a tombstone WAL record and updates the MemTable.
func (s *Store) Delete(key []byte) error {
	rawKey, err := checkKey(key)
	if err != nil {
		return err
	}
	entry := Entry{Key: rawKey}
	if err := s.appendWAL(entry); err != nil {
		return err
	}
	s.putMemtable(entry)
	return s.maybeFlush()
}

// Get returns the current value for key (ok=false for absent or tombstone).
func (s *Store) Get(key []byte) ([]byte, bool, error) {
	rawKey, err := checkKey(key)
	if err != nil {
		return nil, false, err
	}
	if entry, ok := s.memtable[string(rawKey)]; ok {
		if entry.Value == nil {
			return nil, false, nil
		}
		return cloneBytes(entry.Value), true, nil
	}
	for i := len(s.sstables) - 1; i >= 0; i-- {
		gen := s.sstables[i]
		maybe, err := BloomMaybe(s.sstBloom[gen], rawKey)
		if err != nil {
			return nil, false, err
		}
		if !maybe {
			continue
		}
		for _, entry := range s.sstEntries[gen] {
			cmp := bytes.Compare(entry.Key, rawKey)
			if cmp == 0 {
				if entry.Value == nil {
					return nil, false, nil
				}
				return cloneBytes(entry.Value), true, nil
			}
			if cmp > 0 {
				break
			}
		}
	}
	return nil, false, nil
}

// Scan returns live key/value pairs in unsigned byte order; start inclusive,
// end exclusive. A nil bound is unbounded.
func (s *Store) Scan(start, end []byte) ([]Entry, error) {
	if start != nil && len(start) > MaxKeyBytes {
		return nil, errf("scan start longer than %d bytes", MaxKeyBytes)
	}
	if end != nil && len(end) > MaxKeyBytes {
		return nil, errf("scan end longer than %d bytes", MaxKeyBytes)
	}
	if start != nil && end != nil && bytes.Compare(start, end) > 0 {
		return nil, errf("scan start is greater than end")
	}
	if start != nil && end != nil && bytes.Equal(start, end) {
		return []Entry{}, nil
	}
	latest := make(map[string]Entry)
	for _, gen := range s.sstables {
		for _, entry := range s.sstEntries[gen] {
			latest[string(entry.Key)] = entry
		}
	}
	for key, entry := range s.memtable {
		latest[key] = entry
	}
	keys := make([]string, 0, len(latest))
	for key := range latest {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	results := make([]Entry, 0)
	for _, key := range keys {
		raw := []byte(key)
		if start != nil && bytes.Compare(raw, start) < 0 {
			continue
		}
		if end != nil && bytes.Compare(raw, end) >= 0 {
			break
		}
		entry := latest[key]
		if entry.Value == nil {
			continue
		}
		results = append(results, Entry{Key: cloneBytes(entry.Key), Value: cloneBytes(entry.Value)})
	}
	return results, nil
}

// Stats returns the deterministic stats projection used by the CLI.
func (s *Store) Stats() (map[string]any, error) {
	raw, exists, err := s.fs.Read(walName)
	if err != nil {
		return nil, err
	}
	walBytes := 0
	if exists {
		walBytes = len(raw)
	}
	rows, err := s.Scan(nil, nil)
	if err != nil {
		return nil, err
	}
	generations := make([]int, len(s.sstables))
	copy(generations, s.sstables)
	return map[string]any{
		"sstables":         len(s.sstables),
		"sst_generations":  generations,
		"memtable_entries": len(s.memtable),
		"memtable_bytes":   s.memtableBytes,
		"wal_seq":          s.walSeq,
		"wal_bytes":        walBytes,
		"live_keys":        len(rows),
	}, nil
}
