# a2sshgw — Stage-1 private SSHv2 gateway to Wozix (A2-2034)

`ssh -t apple2e` → OpenSSH on bench-a (key-gated) → `ForceCommand tools/a2sshgw.py`
→ telnet on the private link `10.42.0.1 → 10.42.0.2:23` → Wozix `inetd`/`login`.

SSH is terminated entirely by stock OpenSSH. The gateway is a stdlib-only Python
byte pump whose job is to protect the W5100's **single** port-23 socket.

Relation to `tools/wozix-ssh-bridge.py` (A2-1075/A2-1471): that bridge allows N
concurrent sessions and closes without logging out. a2sshgw is the
single-session variant. It has a flock, a guest `exit` on every teardown path and
a JSON audit. Install one of the two, not both.

## Behaviour

| Concern | a2sshgw behaviour |
|---|---|
| Two SSH clients at once | `flock(LOCK_EX\|LOCK_NB)` on `--lock-file` (default `$A2_LOCKS_DIR/physical-telnet.lock`, else `/run/lock/a2sshgw/physical-telnet.lock`). Busy → message, exit 3, **no TCP dial**. `--lock-wait S` queues instead. |
| Telnet IAC | Server `WILL ECHO/SGA` → `DO`; other `WILL` → `DONT`; any `DO` → `WONT`; `SB…SE` swallowed; each option answered once (no loops); `IAC IAC` ↔ `0xFF`. |
| CRLF | Client CR or LF → NVT `CR LF` (a CR LF pair is not doubled). Guest lone LF → `CR LF`, and a NUL after CR is dropped. |
| Teardown | SIGTERM/SIGINT/SIGHUP, SSH EOF, idle timeout and max-session all do the same thing. The gateway sends `exit\r\n`, then `shutdown(SHUT_WR)`, waits up to `--exit-wait` (2 s) for the guest FIN, then closes. Then it restores the tty and releases the lock. |
| Guardrails | `--idle-timeout` (600 s), `--max-session` (3600 s), `--audit-log` (JSON lines: `session_start`/`session_end`/`refused`/`error`, plus user, `SSH_CLIENT`, byte counts), `--read-only-banner TEXT` (a notice shown before bridging), and a private-target guard: a non-RFC1918/loopback/link-local `--host` exits 4 unless `--allow-public` is given. `--port` must be 1..65535, `--host` must be non-empty printable ASCII without whitespace, and `--lock-wait`/`--idle-timeout`/`--max-session`/`--connect-timeout`/`--exit-wait` must be finite and >= 0; invalid values exit 4 before lock, audit or dial. |

Exit codes: 0 closed, 1 error, 2 idle/max-session, 3 busy, 4 policy, 5 signal.

## OpenSSH setup on bench-a (private only)

```
# /etc/ssh/sshd_config.d/a2sshgw.conf
ListenAddress 10.42.0.1          # or the LAN address; never a public interface
Match User wozix
    ForceCommand /opt/wozix/a2sshgw.py --host 10.42.0.2 --port 23 --bind 10.42.0.1 --idle-timeout 600 --max-session 3600 --audit-log /var/log/a2sshgw/audit.jsonl --read-only-banner "Apple //e lab terminal - private; one session at a time"
    PermitTTY yes
    AuthenticationMethods publickey
    PubkeyAuthentication yes
    PasswordAuthentication no
    KbdInteractiveAuthentication no
    PermitEmptyPasswords no
    X11Forwarding no
    AllowTcpForwarding no
    AllowAgentForwarding no
    AllowStreamLocalForwarding no
    PermitTunnel no
    PermitOpen none
```

In `~wozix/.ssh/authorized_keys`, restrict each key as well. This protects the key even if the Match block is edited:

```
restrict,pty,command="/opt/wozix/a2sshgw.py --host 10.42.0.2 --bind 10.42.0.1" ssh-ed25519 AAAA... user@laptop
```

Install:

```
install -d -o wozix -m 0750 /run/lock/a2sshgw /var/log/a2sshgw
install -m 0755 tools/a2sshgw.py /opt/wozix/a2sshgw.py
sshd -t && systemctl reload ssh
```

Client `~/.ssh/config`:

```
Host apple2e
    HostName bench-a
    User wozix
    RequestTTY force
```

Lab tools that also drive port 23, such as the a2test telnet cases, should take
the same lock file. Do this by setting `A2_LOCKS_DIR=<coordination>/locks`, or with
`flock <lock> <cmd>`, so they serialize with SSH users.

## Security guardrails

- The gateway is private only. sshd listens on the private/LAN address, and the `--host` guard refuses public targets. There is no port forwarding of any kind.
- Only key authentication is accepted (`AuthenticationMethods publickey`, `restrict` keys). Neither the gateway nor its config holds credentials. Wozix `/bin/login` still authenticates the guest side.
- Neither the gateway nor its config uses a serial device or `/dev/tty*`. The only device it touches is the session PTY that sshd hands it.
- The audit log records metadata only, never keystrokes.

## Evidence

HOST: `scripts/test-a2sshgw.sh` runs 24 checks against a loopback single-socket mock
(`scripts/a2sshgw-mock-telnetd.py`). It covers busy refusal with no dial, IAC/CRLF relay, SIGTERM → `exit` before close, idle timeout and the public-target refusal. `tools/test-bench-a-stage1-gateway.py` adds invalid host/port/timeout bounds checks (exit 4 with no lock/audit side effects). It has not yet run against the live //e (EMU/PHYSICAL pending).
