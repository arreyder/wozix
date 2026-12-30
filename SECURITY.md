# Security Policy
<!--
SPDX-License-Identifier: CC-BY-4.0
-->

Wozix is an **experimental, non-production operating system** for 1980s Apple II hardware. It is not security-hardened, not audited as a secure multiuser system, and must not be exposed to untrusted networks or used to protect sensitive data. This policy explains the reporting posture, the threat model, and practical safety boundaries.

## 1. Current status and supported versions

Wozix is a development preview. There is no production release, long-term support branch, security team, incident response SLA, or guaranteed fix window. The public `main` branch is the only place security-relevant source changes will land when they are available; older snapshots, forks, and third-party builds are unsupported.

If you are unsure whether a finding is in scope, report it privately and let the maintainer decide rather than posting exploit details publicly.

## 2. How to report a security concern

- Use the repository hosting platform's **private vulnerability reporting** channel for the public Wozix repository if it is enabled.
- If private reporting is not available, open a minimal public issue asking for a private contact path; do **not** include exploit code, credentials, private host details, ROM bytes, or step-by-step abuse instructions in that issue.
- Include: affected source path/version or snapshot, hardware/emulator configuration, reproduction steps or a minimal proof-of-concept, observed impact, and whether you believe the issue is specific to Wozix or shared with an upstream dependency.
- Allow a reasonable best-effort response time for a volunteer/owner-maintained experimental project. There is no bug bounty or support contract.
- **Do not submit vulnerabilities upstream** to `maux`, LLVM-MOS, cc65, MAME, or hardware vendors on the project's behalf; shared upstream findings should be coordinated separately and require owner authorization.

## 3. Threat model and honest limitations

Wozix inherits the realities of the Enhanced Apple //e:

- **No MMU and no memory protection.** The 65C02 has no protected kernel/user mode; processes and soft switches can affect one another by design. A buggy or malicious program can corrupt kernel or card state. Do not run untrusted binaries.
- **No privilege boundary on the physical bus.** Any card or program that can touch Apple II soft switches can affect memory, video, and timing. Card coexistence and slot ownership are configuration/safety concerns, not security boundaries.
- **Networking is not internet-safe.** W5100 chip sockets and stock A2CoGS paths do not provide a hardened public server stack by themselves. Serial gateway listeners have no authentication and must stay on a local, dedicated serial link. Experimental `httpd`/socket services must not be exposed to the internet or untrusted LANs. TLS is offloaded to a coprocessor or host gateway, and that gateway's policy/trust configuration becomes part of your security boundary.
- **No default credential or remote-administration promise.** Do not assume login, serial, or network services are hardened for hostile networks. Use isolated test networks and physical access controls.
- **Experimental firmware and FPGAs.** WPU/Open CoGS/A2FPGA experiments are source/prototype paths, not hardened firmware. Flashing cards, modifying FPGA bitstreams, or changing slot wiring is at your own risk; keep recovery images and follow hardware-safety documentation. No `.uf2` or `.fs` is distributed as a stable release.
- **Third-party components.** Apple ROMs, ProDOS/A2osX images, card firmware, MAME, toolchains, and libraries have their own security and license terms. A Wozix report does not imply the upstream project endorses or supports this experimental use.
- **Data durability.** Storage is experimental; filesystem caches may have an inherent power-loss window between sync points. Back up any data you care about. Do not store valuable or sensitive data on an experimental image.

## 4. Historical audit summary (transparent disclosure)

A private staging security and privacy audit scanned the full reachable history used for public preparation: 4,894 commits, 17,268 unique reachable blobs (including binaries), 116 tags, and commit/tag metadata using deterministic pattern classes plus supplemental checks.

- **Confirmed live secrets/credentials: 0.** No real cloud tokens, API keys, SSH private keys, passwords, or certificate private keys were found.
- **Private-key-looking findings: 14 matches, all false positives** in historical synthetic test-key generators that construct throwaway keys in memory; no literal key body existed and no rotation was required. Synthetic test-key code was treated as sensitive-looking noise and scrubbed/omitted where appropriate.
- **Personal/infrastructure/hardware identifiers** (host paths, internal IPs/ports, runner names, serials/MACs, personal emails) were identified and are excluded or sanitized in the curated public history. The curated extraction retains **2,444** commits from 2,553 originals, drops **109** empty commits, scrubs **3,490** blobs, and keeps **3,555** paths. See the **Curated Public History Extraction Disclosure** in [HISTORY.md](HISTORY.md) and the fact that rewritten commits are not original signed Git objects.
- **Intentionally retained network literals (exact-path allowlist):** A strict exact-`(path, value)` allowlist retains only the shipped device and virtual-network defaults: `10.42.0.1` and `10.42.0.2` (Uthernet II/CoGS/a2pxe defaults), `10.77.0.1` and `10.77.0.2` (SLIP/PPP virtual network-namespace defaults), and the locally administered NIC default `02:a2:2e:19:83:01`. A small set of synthetic test-fixture values is retained only in exact enumerated paths, for example `10.42.0.7` in `scripts/check-cogs-boot.py`, `10.42.0.9` in `scripts/test-bench-cogs-offload-ab.py`, `10.42.0.99` in `os/maux/direct/test/w5100_test.c`, `10.77.0.9` in `scripts/test_check_a2946_captures.py`, `02:a2:00:00:00:01` in `scripts/a2pxe_image.py`, and `02:11:22:33:44:55` in `docs/architecture/a2pxe.md`. The same exact entries also cover those values when they appear in the other scanned forms below (for example a shipped-default byte array in a packet fixture, or a single-word hex literal in a host test), because every scanned form is normalized to its dotted IPv4 or colon MAC value before the allowlist check. Every retained address or MAC in a scanned form must match both its exact path and exact value in the extraction allowlist; there are no CIDR/subnet, wildcard, directory, or locally-administered-bit exemptions. All other private IPv4 addresses and hardware MAC addresses in scanned forms are excluded or sanitized in both history and files.
- **Forms scanned and sanitized (history and files):** The extractor, the post-extraction audit, and the publish gate scan every retained blob at every path that carries it for private IPv4 addresses in dotted form, in single-word hex form (`0x` plus eight hex digits, with an optional `u`/`l` suffix ignored for matching), as the exact packed hex string for one historical slot-6 test framing value, and in comma-separated byte-array decimal and hex forms, and for MAC addresses in colon-separated, dash-separated, and comma-separated byte-array forms. Non-allowlisted hits are scrubbed during extraction (private IPv4 values map to documentation prefixes such as `203.0.113.x` for the `192.168/16` lab network, preserving the final octet, the token form, and any hex suffix) and fail the audit and publish gates closed if they survive. Single-word hex matching is context-scoped: the `192.168/16` lab range and the shipped `10.42` and `10.77` defaults are hits in any context, while any other private-range hex word is a hit only in network context, so unrelated magic constants are not mistaken for addresses. Byte-array detection is context-aware: it requires a bounded four-byte IP or six-byte MAC array literal in network context, a shipped-default quad inside an array, tuple, or assembler data grouping, a dedicated IP-constructor call, or an assembler data grouping, so numeric geometry, opcode, bench, and retry tables are not mistaken for addresses. Scalar trailing arguments of a multi-argument function call are never treated as a byte-array address, because link counters and similar numeric arguments are not addresses. The only exceptions are the exact `(path, value)` allowlist entries above and in the extraction allowlist; a retained value copied to any other path fails closed.
- **Proprietary markers** found only contextual references to third-party hardware/proprietary terms, not employer-proprietary implementation code. Clean-room boundaries remain in place.
- The audit is **not a warranty**. The source tree can change; report new findings as above. No credentials were found that require rotation; if you find one in public history, report it privately first.

## 5. Safe-use checklist

- Run Wozix on a local, trusted, isolated network or directly attached serial console.
- Never port-forward TNFS (no authentication/encryption), the serial gateway, `httpd`, or chip-socket services.
- Keep a known-good recovery card/image and stock firmware backups before testing experimental firmware.
- Use legally obtained, user-supplied Apple ROMs and disk images only; do not redistribute ROM images, ProDOS carriers, or upstream fixture disks.
- Validate changes on physical hardware when claiming physical behavior; emulator and host-model results are not security or physical-timing certifications.
- Follow [LICENSING.md](LICENSING.md), [BRANDING.md](BRANDING.md), [CONTRIBUTING.md](CONTRIBUTING.md), and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md): Wozix software is MIT-licensed, original documentation is CC-BY-4.0, branding is excluded from both and governed by `BRANDING.md` (`LicenseRef-Wozix-Branding`), and AI-assisted development is disclosed transparently. AI-assisted development is disclosed transparently; Wozix grants licenses only for rights it actually holds, does not manufacture authorship claims, does not represent AI agents as legal copyright holders, and does not assert that every generated line is independently copyrightable. Authentic commit metadata is preserved subject to privacy and publication gates. Nothing in this security policy grants additional license rights.
