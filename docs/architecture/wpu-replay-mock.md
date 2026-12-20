# WPU trace/corpus replay `--mock` harness (A2-2221)

HOST-side, deterministic replay of WPU module/command sequences through
the bridge register file (`internal/wpuhil.RegFile`) against an in-process
firmware model (`internal/wpuhil.MockBackend`). No `/dev/ttyACM*` and no
`/dev/ttyUSB0` is ever opened in `--mock` mode; this is the CI default
after AT1 (which passed live on physical hardware).

## Usage

```
go run ./cmd/a2wpuhil --mock -replay builtin
go run ./cmd/a2wpuhil --mock -replay internal/wpuhil/testdata/replay_corpus.json
go run ./cmd/a2wpuhil --mock -dir <shared-dir> [-sock]   # serve a mock bridge
scripts/test-wpu-replay-mock.sh                          # HOST gate (also in --host-only)
```

Output is one `STEP <name> PASS|FAIL ... elapsed_ms=N` line per step, a
`REPLAY corpus=... steps=N pass=P fail=F elapsed_ms=N transacts=T`
summary, and `RESULT PASS|FAIL` (exit 1 on any failure). Re-runs are
byte-identical apart from the timing fields.

`-replay` without `-mock` requires an explicit `-device`; `-mock` with
`-device` is refused (exit 2). A bench serial path (`/dev/ttyUSB*`) is
refused by the existing `CheckDevicePath` policy.

## Corpus format

JSON: `{"name": ..., "steps": [...]}`. Unknown fields are rejected.
Each step has `name`, an integer `type` (wire frame type), and optional
expectations `expect_type`, `expect_status`, `expect_payload_hex`,
`expect_payload_ascii`, `expect_crc32` (first four payload bytes,
little-endian, e.g. `"0xCBF43926"`).

Payloads are raw (`payload_hex` / `payload_ascii`) or structured for the
module types, using `module_id`, `offset`, `total_len`, and
`data_hex` / `data_ascii`: LOAD_BEGIN (32), LOAD_CHUNK (33), EXEC (35),
EXEC_BEGIN/CHUNK (39/40), UNLOAD (36). Special ops: `"soft_reset"`
(CTRL soft reset, expects status `0x08` and empty RX) and
`"bad_crc_ping"` (a PING with a corrupted CRC, expects the firmware
`FAULT 0xF0` status `0x05`).

The built-in corpus (`builtin-at1`) is the AT1 shape: PING, CAPS, ECHO,
crc32 module LOAD + EXEC of `"123456789"` (`0xCBF43926`), empty and
`"abc"` EXEC vectors, bad-CRC FAULT, LIST, UNLOAD, exec-after-unload
refusal, and soft reset.

The file corpus `testdata/replay_multiops_corpus.json` (`file-multiops`)
extends this to **two independent module lifecycles** in one deterministic
trace: module `0x54` loads, executes three vectors (`"123456789"`, `"abc"`,
empty), and stays loaded while module `0x55` loads; both are listed in
sorted module-ID order, `0x55` executes text and binary vectors, `0x54`
still executes after the second load, then each module is unloaded with
an exec-after-unload FAULT check and the final module table verified empty
before soft reset. `scripts/test-wpu-replay-mock.sh` runs this corpus
twice (normalized CLI output must match) and compares the `-trace`
register-access files byte-for-byte; the same script is wired into
`scripts/test-trunk-ci.sh --host-only` (A2-2417).

## Trusted boundary

The mock models the crc32 module semantics only (EXEC = CRC-32/IEEE of
the input). It does not execute `.wpu` bytecode; module image bytes are
staged and length-checked but not interpreted. Wire framing, CRC-16,
the type allowlist, and the register window are the real bridge code.
