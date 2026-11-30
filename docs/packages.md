# Native program packages (host side, first step)

`packages.json` (repository root) declares each distributable native
program: name, version, summary, source provenance, license, the built
binary, compiler, and requirements that cannot be measured (`kernel`:
e.g. `SYS_POOL (local maux patch 0004)`; `hardware`: e.g. a RamWorks size
or the SSC + gateway). `make packages` (`a2pkg build`) adds what can be
measured from the build -- SHA-256, size, ProDOS type/aux, compiler
version from `toolchains/versions.lock`, the process memory the image
needs (image + 2 KiB stack of the 46,848 bytes a maux process has) -- and
writes `build/pkg/NAME-VERSION.json` plus `build/pkg/index.json`.
`a2pkg list`, `a2pkg info NAME` read the index.

Manifest fields: `name version summary source license abi compiler
compiler_version requires{kernel,hardware} files[{path prodos_type aux
size sha256}] min_process_bytes`. `abi` is the base OS ABI (`maux-1.0`);
kernel extensions the package needs are listed under `requires.kernel`.

Not done yet: dependencies between packages (none exist), a native `pkg
list/info/install/remove` on maux (it would read the same index from a
TNFS-published directory and verify SHA-256 before installing), package
signing. Image publishing already exists (`internal/publish`,
content-addressed and immutable).
