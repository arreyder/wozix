# P1-ISSUE14 Phase C — physical-bench runbook (owner)

This runbook is the operator side of `scripts/bench-cogs-phase-c.py`
(`A2-1407`/`A2-1409`). The script scores a captured physical run; it never
opens `/dev/ttyUSB0`, Docker or MAME. The owner (or Agent 6 on the bench
lane) produces the capture; this document fixes the capture format, the
transaction mix, and the exact scoring/archiving commands.

## 1. Bench prerequisites

- Owner authorization + both live leases for the physical //e; Slot 6 =
  A2CoGS (fw 1.51, `/lib/drv/cogs.drv`, NTP synced), Slot 3 = Uthernet II
  (W5100, `192.0.2.2` reachable from the host), Slot 2 SSC available for the
  console.
- The guest image is the committed `ws.hdv` for the candidate (record its
  SHA-256 in the run notes) and `/bin/cogsctl` + `/bin/cogsfetch` are
  present. The shell must be usable while both cards are busy.
- No TLS 1.3, no inbound SSH: the CoGS path is TLS 1.2 with certificate
  verification on the card (valid, untrusted/self-signed, expired,
  wrong-host).

## 2. Capture format (one JSON object per line, `jsonl`)

A blank line or a `#` comment is ignored. Fields not listed are ignored; an
unknown `kind` is a violation. All classes use:

| field | values / meaning |
|---|---|
| `kind` | `https_valid`, `https_bad_cert`, `https_expired`, `https_wrong_host`, `w5100_ping`, `w5100_http`, `shell` |
| `status` | `ok` or `error` |
| `cert` | `verified`, `rejected` (HTTPS classes) |
| `reason` | rejection reason: `untrusted` / `self-signed` (bad cert), `expired`, `hostname` / `wrong-host` |
| `http` | HTTP status for an `ok` HTTP transaction (e.g. 200) |
| `bytes` | response body bytes (advisory) |
| `ms` | transaction latency in milliseconds; required > 0 for `ok` |
| `peer` | `cogs`, `w5100` or `shell` |
| `detail` | free text for the log (URL/path/command) |

Examples (one line each):

```json
{"kind":"https_valid","status":"ok","cert":"verified","http":200,"bytes":18432,"ms":412.5,"peer":"cogs","detail":"GET /valid/1"}
{"kind":"https_bad_cert","status":"error","cert":"rejected","reason":"untrusted","ms":96.0,"peer":"cogs","detail":"GET /bad/1"}
{"kind":"https_expired","status":"error","cert":"rejected","reason":"expired","ms":88.0,"peer":"cogs","detail":"GET /expired/1"}
{"kind":"https_wrong_host","status":"error","cert":"rejected","reason":"hostname","ms":91.0,"peer":"cogs","detail":"GET /wronghost/1"}
{"kind":"w5100_ping","status":"ok","ms":1.2,"peer":"w5100","detail":"ping 1"}
{"kind":"w5100_http","status":"ok","http":200,"bytes":2048,"ms":655.0,"peer":"w5100","detail":"GET /w5100/1"}
{"kind":"shell","status":"ok","ms":180.0,"peer":"shell","detail":"lsslot"}
```

Scoring contracts (`scripts/bench-cogs-phase-c.py`):

- `https_valid` → `status=ok`, `cert=verified`, latency budget **2,500 ms**.
- `https_bad_cert` → `status=error`, `cert=rejected`, `reason` in
  `untrusted`/`self-signed`.
- `https_expired` → `error`/`rejected`/`expired`.
- `https_wrong_host` → `error`/`rejected`/`hostname` or `wrong-host`.
- `w5100_ping` → `ok`, budget **50 ms**; `w5100_http` → `ok`, budget
  **2,500 ms**; `shell` → `ok`, budget **1,200 ms**.
- Workload floor: **≥ 30 transactions** and **≥ 30 `https_valid`** records;
  the verdict is `FAIL` if any record or budget is violated.

## 3. Transaction checklist (one bench run)

1. **30+ cert-verified HTTPS transactions** through the CoGS card
   (`cogsfetch --json`/`httpget https://`), mixed with:
   - **4 untrusted/self-signed** endpoints → must be rejected (`untrusted`
     or `self-signed`), never a body;
   - **4 expired** certificates → rejected (`expired`);
   - **4 wrong-host** certificates → rejected (`hostname`).
2. **Concurrent W5100 traffic** while the CoGS run is in flight: **4 pings**
   (Slot 3, `192.0.2.2`) and **3 HTTP GETs** through the W5100/`netd` path.
3. **Shell responsiveness** with both cards busy: **3 commands** (`lsslot`,
   `ls /bin`, `sync`), each with its wall-clock `ms`.
4. Every HTTPS transaction records `ms` (host stopwatch around the guest
   command is acceptable; keep the method in `detail`). Do not edit the
   capture afterwards: the JSON/MD you archive is the evidence.

## 4. Commands

Capture (owner/bench lane; the exact guest commands are the bench's, the
only requirement is one JSON line per transaction):

```sh
mkdir -p build/bench/phase-c-$(date -u +%Y%m%d)
# every transaction appends one line, e.g. from the serial tee's markers
tee -a build/bench/phase-c-YYYYMMDD/tee.jsonl <<'JSONL'
{"kind":"https_valid", ...}
JSONL
```

Score (HOST-only, repeatable; writes `phase-c.json` + `phase-c.md`
atomically):

```sh
python3 scripts/bench-cogs-phase-c.py --input build/bench/phase-c-YYYYMMDD/tee.jsonl \
    --out build/bench/phase-c-YYYYMMDD
echo "score rc=$?"            # 0 only on a PASS verdict
sha256sum build/bench/phase-c-YYYYMMDD/{tee.jsonl,phase-c.json,phase-c.md}
```

Archive: copy `tee.jsonl`, `phase-c.json`, `phase-c.md` and the sha256 line
into the candidate's `[internal-coordination]<TASK>/`
directory and cite the verdict + p50/p95 in the report. The JSON contains no
timestamps, so a re-score of the same tee is byte-identical.

Dry-run the renderer before spending the bench slot:

```sh
python3 scripts/bench-cogs-phase-c.py --self-test
python3 scripts/bench-cogs-phase-c.py --mock --out build/bench/phase-c-mock
```

## 5. Failure triage

- `status=error` on a valid endpoint or any non-2xx `http` → the run does
  not prove Phase C; capture the card's `cogsctl time`/`cardinfo` and the
  `ERROR $93` payload from the guest log.
- `cert=rejected` on a valid endpoint → card trust store / clock (NTP) not
  ready; re-run after `cogsctl time` shows a synchronized UTC.
- A rejected endpoint that returns a body → **FAIL**: the certificate check
  is not being enforced; stop and report before any further traffic.
- `w5100_ping` > 50 ms while CoGS is idle → check the W5100 link before the
  next run; the CoGS path cannot be blamed for a dead Slot 3.
