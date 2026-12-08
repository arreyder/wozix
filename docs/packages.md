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
fetch `<repo>/<relpath>`). `a2pkg list`, `a2pkg info NAME` read the index.

Manifest fields: `name version summary source license abi compiler
compiler_version requires{kernel,hardware} files[{path prodos_type aux
size sha256}] min_process_bytes`. `abi` is the base OS ABI (`maux-1.0`);
kernel extensions the package needs are listed under `requires.kernel`.

Not done yet: dependencies between packages (none exist), package
signing. Image publishing already exists (`internal/publish`,
content-addressed and immutable).

Native client: `apps/maux/pkg.c` implements `pkg [-d DIR]
{list,info,install,remove} [name]` (default repo `/usr/pkg` — the maux
kernel virtual root maps `/usr`, while a top-level `/pkg` is unresolvable —
installs into `/bin`). `install` streams `<repo>/<relpath>` through SHA-256
into a temp file (`pkg.tmp`, unlinked first so a stale temp never blocks
creation), verifies size and digest, stamps ProDOS `BIN` (`$06`,
`aux $0800`, access `$C3`), clears any existing target (ProDOS `MLI_RENAME`
will not overwrite), then renames into place (fail-closed: mismatch unlinks
the temp file and never disturbs the installed binary); `remove` unlinks.
Field values reject `|`/newlines, names are restricted to `[A-Za-z0-9._-]`,
`relpath` must stay relative without `..`, and install targets additionally
require ProDOS-legal `[A-Za-z][A-Za-z0-9.]{0,14}`, so a hostile index cannot
escape `/bin` or the repo. Covered by `apps/maux/pkg_host_test.c` (host `cc`
build, temp-dir repos, zero warnings under `gcc -Wall -Wextra -O2`).
