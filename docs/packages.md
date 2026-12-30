# Native program packages (host side, first step)

`packages.json` (repository root) declares each distributable native
program: name, version, summary, source provenance, license, the built
binary, compiler, and requirements that cannot be measured (`kernel`:
e.g. `SYS_POOL (local maux patch 0004)`; `hardware`: e.g. a RamWorks size
or the SSC + gateway). `make packages` (`a2pkg build`) adds what can be
measured from the build -- SHA-256, size, ProDOS type/aux, compiler
version from `toolchains/versions.lock`, the process memory the image
needs (image + 2 KiB stack of the 46,848 bytes a maux process has) -- and
writes `build/pkg/NAME-VERSION.json` plus `build/pkg/index.json` and the
compact `build/pkg/index.txt` (one `name|version|size|sha256|relpath|summary`
line per package, sorted by name; `relpath` is repo-relative so a client can
fetch `<repo>/<relpath>`). `a2pkg build` also copies each binary into
`build/pkg/` at its `relpath`, so that directory is a complete static repo
(serve it with any static HTTP server). `a2pkg list`, `a2pkg info NAME` read
the index.

Manifest fields: `name version summary source license abi compiler
compiler_version requires{kernel,hardware} files[{path prodos_type aux
size sha256}] min_process_bytes`. `abi` is the base OS ABI (`maux-1.0`);
kernel extensions the package needs are listed under `requires.kernel`.

Not done yet: dependencies between packages (none exist), package signing,
`.zx02`-compressed payloads (the guest `pkg` would need a streaming ZX02
decoder that fits the `$BE00`/soft-stack budgets alongside the HTTP fetch;
tracked as a follow-up — indexes and SHA-256 are already compression-ready).
Image publishing already exists (`internal/publish`, content-addressed and
immutable).

Native client: `apps/maux/pkg.c` implements `pkg [-d DIR]
{list,info,install,remove} [name]` (legacy single-repo mode; default repo
`/usr/pkg` — the maux kernel virtual root maps `/usr`, while a top-level
`/pkg` is unresolvable — installs into `/bin`). `install` streams
`<repo>/<relpath>` through SHA-256 into a temp file (`pkg.tmp`, unlinked
first so a stale temp never blocks creation), verifies size and digest,
stamps ProDOS `BIN` (`$06`, `aux $0800`, access `$C3`), clears any existing
target (ProDOS `MLI_RENAME` will not overwrite), then renames into place
(fail-closed: mismatch unlinks the temp file and never disturbs the installed
binary); `remove` unlinks. Field values reject `|`/newlines, names are
restricted to `[A-Za-z0-9._-]`, `relpath` must stay relative without `..`,
and install targets additionally require ProDOS-legal
`[A-Za-z][A-Za-z0-9.]{0,14}`, so a hostile index cannot escape `/bin` or the
repo. Covered by `apps/maux/pkg_host_test.c` (host `cc` build, temp-dir
repos, zero warnings under `gcc -Wall -Wextra -O2`).

Self-hosting with static repos (A2-1076): with no `-d`, `pkg` reads
`/etc/pkg.repos` (one `http://...` URL or local directory per line, `#`
comments and blank lines ignored):

```
pkg repo add http://203.0.113.10:8000     # or a local dir, e.g. /usr/pkg
pkg repo list
pkg update        # fetches <repo>/index.txt into /var/cache/pkg/repo<N>.txt
pkg list          # merged cached indexes
pkg install NAME  # fetches <origin>/<relpath>, verifies, installs
pkg upgrade       # reinstalls tracked packages whose index entry changed
pkg remove NAME
```

Installs land in `/bin` under the lowercase package name with mode `0755`,
and each install/remove/upgrade is recorded in `/var/db/pkg/installed.txt`
(`name|version|sha256` lines) so `upgrade` can tell what changed. Fetching
streams (no whole-file buffering) over chip sockets to dotted-IPv4 hosts
(the FujiNet-gateway fallback `httpget` has did not fit inside pkg's $BE00
image budget alongside SHA-256 + LC-overlay fetch code, so guest repos must
use dotted IPv4 literals; the host build resolves names via getaddrinfo);
a non-2xx status or a truncated/corrupt body fails closed
before the target is touched. `pkg update` refuses to cache an index that
`pkg` itself cannot parse. Host-side proof: `scripts/test-pkg-remote.sh`
runs both host tests (local repos plus a loopback-HTTP mock repo, a
corrupt-download case, and the upgrade lifecycle) under ASan/UBSan.
