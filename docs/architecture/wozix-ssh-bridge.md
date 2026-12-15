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

## Limits

- The card must be running `inetd` with a port-23 entry; until then the bridge
  exits 1 (`cannot reach 10.42.0.2:23`) and the console path is unaffected.
- One session per SSH connection; there is no multiplexing and no file
  transfer (`AllowTcpForwarding no`, `PermitTunnel no`).
- The private `10.42.0.0/24` link is the only route; the bridge never falls
  back to serial devices.
