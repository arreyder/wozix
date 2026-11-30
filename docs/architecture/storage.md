# Storage, publishing and network deployment

## Logical roles

These are roles, not devices: how many SmartPort/FujiNet slots map to them
is decided once the hardware is commissioned.

| role | content | source | writable by target? | lifecycle |
|---|---|---|---|---|
| SYSTEM | stable boot OS (ProDOS 2.4.3 + tools, or maux) | `publish` of a vetted image | no (read-only mount) | changed deliberately, rarely |
| RECOVERY | known-good minimal boot + ROMDUMP + serial monitor | local A2retroNET card **and** a TNFS copy | no | never auto-updated; must boot with network down |
| DEV | latest build (`build/disks/dev.po`) | `make publish` on every build | no | new content-addressed version per build |
| TEST | one image per test program (`build/disks/<test>.po`) | `make publish` | no | immutable; a test run names exact versions |
| DATA | persistent user data | separate writable TNFS root (not yet created) | yes | never rewritten by the host while mounted |
| RAM | RAMWorks-backed scratch (maux /tmp, ProDOS RAM disk) | on target | yes | lost at power-off |

## Immutable publishing (implemented)

`a2test publish` / `make publish` / MCP `apple2_disk_publish`
(`internal/publish`):

```
build/tnfs-root/
  index.json                         all versions
  images/<name>/<sha256[:16]>/<NAME>.po   0444, never rewritten
  images/<name>/<sha256[:16]>/manifest.json   sha256, size, volume, source, time
  images/<name>/latest -> <id>       swapped atomically (rename of a temp symlink)
```

A path names exactly one byte sequence, so a version a FujiNet has mounted
can never change underneath it, and "publishing while mounted" is safe by
construction: it only adds a new directory and moves `latest`. Disk images
are byte-reproducible (`a2disk normalize`, `SOURCE_DATE_EPOCH`), so
rebuilding unchanged sources republishes the same id.

## TNFS server (implemented, local only)

* `FujiNetWIFI/tnfsd` @ f32f49c, built repo-locally with a local patch
  adding `-b <ipv4>` (upstream binds INADDR_ANY unconditionally).
* `make tnfs-start`: read-only (`-r`), bound to **127.0.0.1:16384**, root
  `build/tnfs-root`. Serving a real FujiNet requires an explicit LAN
  address: `TNFS_BIND=192.168.x.y make tnfs-start`; `0.0.0.0` is refused.
* `make tnfs-test`: publishes every test image, serves on an ephemeral
  loopback port, fetches each `latest` image back with the Go TNFS client
  (`internal/tnfs`) and checks SHA-256. `go test ./internal/tnfs` also
  proves the bind patch: the server does not answer on the LAN address.
* TNFS has no authentication or encryption. Keep it on a trusted segment;
  never port-forward it.

## Deploy (host side implemented, not yet run against a FujiNet)

`make deploy FUJINET_URL=http://<fujinet> TNFS_BIND=<lan ip>` (after
`TNFS_BIND=<lan ip> make tnfs-start`) runs `cmd/a2deploy`:

1. publish the image (content-addressed path);
2. **pre-flight**: fetch it back over TNFS from the address the FujiNet
   will use and compare SHA-256 -- a mount can only reference bytes we
   have just proven are served;
3. `POST /hosts` -- point a FujiNet host slot (default 7) at our server;
4. `GET /unmount` the device slot, then `GET /mount ... mode=1` (read-only
   unless `-write`) with the versioned path.

FujiNet web API facts come from the firmware source (fujinet-firmware
6912b45: `mgHttpService.cpp`, `httpServiceBrowse.cpp`, `fnConfig.h`):
8 host slots, 10 mount slots on `BUILD_APPLE`, mode 1 read / 2 write,
errors returned as HTTP 200 + an error page of `<li>` items, mounts
persisted to the FujiNet's config. Tests: `internal/fujinet` (fake that
mirrors the firmware's validation) and `cmd/a2deploy` e2e (real tnfsd on
loopback + fake FujiNet). `make deploy-dry` does steps 1-2 only.
Booting is still manual (no remote reset line).

## Mount coordination (rules; partly enforced by a2deploy)

Rules the coordinator will enforce:

1. The host never writes an image that any target may have mounted:
   published versions are immutable; DATA lives in a separate writable root
   that the host does not modify while a lease holder has it mounted.
2. Switching a target to a new version is an explicit, leased operation:
   unmount (FujiNet), confirm, mount the new versioned path, boot/reset.
   `latest` is a convenience for humans, not for automation.
3. FujiNet caches: after a mount change, force a fresh mount rather than
   relying on TNFS directory caching; verify by reading the volume header
   block over the management link and comparing with the manifest hash.
4. Power or reset is never issued while a write to DATA is in flight (the
   resident monitor reports MLI activity before the host may reset).

Open questions for the hardware phase (verify, don't assume): how SoftSP
exposes FujiNet's mount table to the IIe, the FujiNet SIO/SmartPort
commands for mount/unmount (fujinet-lib v5.1.1), whether the FujiNet web
API can be driven from the host instead, and TNFS path length limits.
