# Wozix SSH Stage-1 Bridge (`ssh user@apple2e`) — A2-1075

Stage 1 terminates SSH on **bench-a** and bridges the session into the Apple IIe's
own terminal; authentication stays where it belongs (SSH key on the host, the
card's `/bin/login` on the guest). Stage 2 (A2CoGS/RP2350 hardware-offloaded
SSHv2) is a separate track.

## Topology

```
ssh client ──SSHv2──▶ bench-a (10.42.0.1, sshd)
                         │ ForceCommand wozix-ssh-bridge.py
                         │ private net0 link
                         ▼
                      //e 10.42.0.2 : 23
                         inetd (RFC 854 filter) → /bin/login → msh
```

The card's `/etc/inetd.conf` entry `23 tcp /bin/login -r` (or `23 tcp
/bin/msh`) is the guest side; the port-23 blank-entry rule adds the server-side
telnet filter. The bridge is TCP-only, serial-device-free and credential-free.

## Files

| File | Role |
|---|---|
| `tools/wozix-ssh-bridge.py` | the bridge (Python 3 stdlib, socket↔PTY pump) |
| `tools/wozix-sshd.conf.example` | `Match User wozix` ForceCommand block + notes |
| `tests/wozix/ssh-bridge-test.py` | host mock-login + PTY test (no serial, no network) |
| `scripts/test-wozix-ssh-bridge.py` | A2-1471 host contract suite (auth, NAWS, cap, EOF, logging) |
| `docs/release/wozix-first-commit-audit.md` | publish checklist for the private repo |

## Install on bench-a

```
install -m 0755 tools/wozix-ssh-bridge.py /opt/wozix/wozix-ssh-bridge.py
install -m 0644 tools/wozix-sshd.conf.example /etc/ssh/sshd_config.d/wozix.conf
systemctl reload ssh
```

`~/.ssh/config` for users:

```
Host apple2e
    HostName bench-a
    User wozix
    IdentityFile ~/.ssh/id_ed25519
```

`ssh apple2e` lands on `wozix login:`.

## Behaviour and bounds

- **Session bounds:** `--idle-timeout 600` (no traffic either way for ten
  minutes) and `--max-session 3600` (hard hour) exit with code 2; a clean
  remote close exits 0; a dead host exits 1 with a one-line error.
- **Key-only (A2-1471):** `--require-ssh-auth` refuses to start (exit 4)
  unless sshd's `ExposeAuthInfo` file (`$SSH_USER_AUTH`) proves a `publickey`
  authentication; the example sets `AuthenticationMethods publickey`,
  `PasswordAuthentication no`, `KbdInteractiveAuthentication no`,
  `PermitEmptyPasswords no`, `PubkeyAuthentication yes`, `AllowUsers wozix`.
  OpenSSH ≥ 8.4 is required for `ExposeAuthInfo`.
- **Private target (A2-1471):** the bridge refuses a public `--host` (exit 4)
  unless `--allow-public` is given; loopback/RFC1918/link-local pass.  On
  bench-a, also pin the link end with `--bind 10.42.0.1` (and sshd
  `ListenAddress 10.42.0.1`) so the bridge only exists on the private link.
- **Bounded sessions (A2-1471 / A2-2576):** `--max-sessions N` (default 8,
  0 disables) uses a slot directory under `$TMPDIR`; each claimant holds a
  per-slot `fcntl.flock(LOCK_EX|LOCK_NB)` on its pid file while inspecting,
  reclaiming and writing its pid (released with the slot), so a contender
  cannot mistakenly reclaim an empty slot mid-claim; the (N+1)th session
  exits 3 and dead/empty stale slots are reclaimed in place under the lock.
- **Window resize (A2-1471):** `--naws` (default on for a tty) sends
  `IAC WILL NAWS` once and `IAC SB NAWS <cols><rows> IAC SE` on start and on
  every `SIGWINCH`; the card's inetd filter currently ignores it, so the
  guest PTY stays 80×24.
- **Structured logging (A2-1471):** `--log-format json` emits one object per
  event on stderr (`session_start`, `naws`, `session_end`, `error`).
- **CLI validation (A2-2462):** `--host`/`--bind` must be non-empty printable
  ASCII tokens; `--port` must be 1..65535; timeouts must be finite and >= 0;
  `--max-sessions >= 0`; `--cols`/`--rows` are 0..65535; an empty
  `--session-dir` is refused. Bad values exit 4 with
  `wozix-bridge: invalid argument detail=invalid --port ...` before any slot
  or socket. The `$SSH_USER_AUTH` gate accepts only a well-formed
  `publickey <key>` line; a bare/blank `publickey` line is refused as a
  malformed publickey proof entry (exit 4).
- **Exit codes:** 0 clean, 1 setup/transport error, 2 idle/session limit,
  3 session cap, 4 policy refusal (auth or non-private target).
- **PTY hygiene:** when stdin is a tty the bridge sets it raw and restores the
  original attributes on exit, so sshd's echo stays out of the way.
- **CR/LF:** the //e wants CR; `--crlf` turns a lone LF from the SSH side into
  CR and leaves CRLF alone. Guest output (CRLF) passes through unchanged.
- **Telnet bytes:** the card's own inetd filter negotiates; `--strip-iac` only
  keeps stray IAC sequences out of the session.
- **No credentials:** sshd authenticates the SSH side; the bridge never reads
  or stores a password, and the guest login prompt is typed through the PTY.

## Host test

```
python3 -I -B tests/wozix/ssh-bridge-test.py
```

A mock on `127.0.0.1` speaks `wozix login:` / `Password:` / `$`, and the bridge
runs with a PTY exactly as ForceCommand does. It checks the prompt/banner path,
input/output plumbing, LF→CR, IAC stripping, the idle timeout (exit 2) and the
connect error (exit 1): 11 checks, 0 failed. `scripts/test-host-scripts.sh`
runs it with the rest of the host suite.

```
python3 -I -B scripts/test-wozix-ssh-bridge.py
```

The A2-1471 contract suite adds the sshd public-key-only policy, the
`$SSH_USER_AUTH` gate, the private-target guard, the concurrent-session cap
(and stale-slot reclaim), NAWS on start/SIGWINCH, full-duplex ANSI/ESC/`^C`
relay, CRLF, clean EOF in both directions, a mid-session reset, JSON logging
and `--check`: 52 checks, 0 failed, no serial device and no external network.
`tools/test-bench-a-gateway-regressions.py` (A2-2462) adds the malformed
`publickey` proof and invalid CLI value regressions in the host gates.

## Limits

- The card must be running `inetd` with a port-23 entry; until then the bridge
  exits 1 (`cannot reach 10.42.0.2:23`) and the console path is unaffected.
- One session per SSH connection; there is no multiplexing and no file
  transfer (`AllowTcpForwarding no`, `PermitTunnel no`).
- The private `10.42.0.0/24` link is the only route; the bridge never falls
  back to serial devices.
