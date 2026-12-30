#!/usr/bin/env python3
"""a2_tnfs_client -- host-side FujiNet TNFS 1.3 client CLI (A2-2210/A2-2245/A2-2276).

A one-shot, host-only UDP TNFS client layered on the strict wire codec and
reference UDP client from tools/a2_tnfs_oracle.py (A2-2186).  Every command
mounts a session, performs one operation, unmounts and closes its UDP socket;
no guest, kernel, SDK, card or hardware is touched.  Wire paths are validated
locally and fail closed before a socket or session is opened.

Commands (global options first):
  mount                         MOUNT/UMOUNT probe (session, version, retry_ms)
  umount                        MOUNT/UMOUNT session-lifecycle probe
  open PATH                     OPEN, STAT, CLOSE (fd + metadata)
  read PATH [--output FILE]     OPEN/READ.../CLOSE (JSON hex or file bytes)
  checksum PATH                 OPEN/READ.../CLOSE and SHA-256/CRC32 digest
                                [--expect-sha256 HEX] [--expect-crc32 HEX]
  write PATH --data TEXT | --data-hex HEX | --input FILE
                                OPEN(create/truncate by default)/WRITE.../CLOSE/STAT
  lseek PATH --offset N         OPEN/LSEEK/CLOSE, report new offset
                                [--whence set|cur|end]
  dir PATH [--opendirx ...]     OPENDIR/READDIR or OPENDIRX/READDIRX listing
                                (alias: readdir)
  stat PATH                     STAT metadata (mode, size, timestamps)
  mkdir PATH                    MKDIR (then STAT the new directory)
  rmdir PATH                    RMDIR an empty directory
  unlink PATH                   UNLINK a file
  chmod PATH --mode OCTAL       CHMOD permission bits (server masks & 0777)
  rename OLD NEW                RENAME oldpath -> newpath
  size                          SIZE/SIZEBYTES device capacity (KiB + bytes)
  free                          FREE/FREEBYTES device free space (KiB + bytes)
  (TELLDIR 0x15 is library-only on TnfsOracleClient.telldir(): a one-shot
  CLI session cannot carry a dir handle across invocations.)

Global options: --host (default 127.0.0.1), --port (default 16384),
--timeout, --retries, --mountpoint, --user, --password, --version (1.3),
--json (output is always JSON; flag accepted explicitly for scripts).
Exit: 0 ok, 1 TNFS status error or checksum mismatch, 2 usage/codec/local
validation error, 3 transport/network error.  Output is deterministic JSON
on stdout; errors go to stderr prefixed with a2-tnfs-client:.

Examples:
  python3 -I -B tools/a2_tnfs_client.py --host 127.0.0.1 --port 16384 mount
  python3 -I -B tools/a2_tnfs_client.py --host 127.0.0.1 --port 16384 umount
  python3 -I -B tools/a2_tnfs_client.py --host 127.0.0.1 --port 16384 stat /
  python3 -I -B tools/a2_tnfs_client.py --host 127.0.0.1 --port 16384 read /HELLO.TXT
  python3 -I -B tools/a2_tnfs_client.py --host 127.0.0.1 --port 16384 checksum /HELLO.TXT --expect-sha256 <64-hex>
  python3 -I -B tools/a2_tnfs_client.py --host 127.0.0.1 --port 16384 write /NEW.TXT --data hi
  python3 -I -B tools/a2_tnfs_client.py --host 127.0.0.1 --port 16384 readdir / --opendirx --wildcard '*.TXT'
"""
from __future__ import annotations

import argparse
import contextlib
import hashlib
import importlib
import importlib.util
import json
import sys
import zlib
from pathlib import Path
from typing import Any


def _load_oracle():
    """Load the sibling oracle module even under python -I (no script dir)."""
    try:
        return importlib.import_module("a2_tnfs_oracle")
    except ImportError:
        path = Path(__file__).resolve().with_name("a2_tnfs_oracle.py")
        spec = importlib.util.spec_from_file_location("a2_tnfs_oracle", path)
        if spec is None or spec.loader is None:
            raise ImportError("cannot load %s" % path)
        mod = importlib.util.module_from_spec(spec)
        sys.modules[spec.name] = mod
        spec.loader.exec_module(mod)
        return mod


oracle = _load_oracle()

SCHEMA_MOUNT = "a2-tnfs-client-mount-v1"
SCHEMA_UMOUNT = "a2-tnfs-client-umount-v1"
SCHEMA_OPEN = "a2-tnfs-client-open-v1"
SCHEMA_READ = "a2-tnfs-client-read-v1"
SCHEMA_CHECKSUM = "a2-tnfs-client-checksum-v1"
SCHEMA_DIR = "a2-tnfs-client-dir-v1"
SCHEMA_STAT = "a2-tnfs-client-stat-v1"
SCHEMA_WRITE = "a2-tnfs-client-write-v1"
SCHEMA_LSEEK = "a2-tnfs-client-lseek-v1"
SCHEMA_MKDIR = "a2-tnfs-client-mkdir-v1"
SCHEMA_RMDIR = "a2-tnfs-client-rmdir-v1"
SCHEMA_UNLINK = "a2-tnfs-client-unlink-v1"
SCHEMA_CHMOD = "a2-tnfs-client-chmod-v1"
SCHEMA_RENAME = "a2-tnfs-client-rename-v1"
SCHEMA_SIZE = "a2-tnfs-client-size-v1"
SCHEMA_FREE = "a2-tnfs-client-free-v1"
DEFAULT_MAX_BYTES = 1024 * 1024
MAX_WRITE_BYTES = 1024 * 1024
DEFAULT_WRITE_FLAGS = oracle.O_WRONLY | oracle.O_CREAT | oracle.O_TRUNC


class ClientError(ValueError):
    """Local argument or operation validation error (exit 2)."""


class ChecksumError(ValueError):
    """--expect-sha256/--expect-crc32 payload mismatch (exit 1)."""


def parse_version(text: str) -> tuple[int, int]:
    if not isinstance(text, str) or text.count(".") != 1:
        raise ClientError("--version must be MAJOR.MINOR (e.g. 1.3)")
    major_s, minor_s = text.split(".", 1)
    try:
        major = int(major_s, 10)
        minor = int(minor_s, 10)
    except ValueError as exc:
        raise ClientError("--version must be MAJOR.MINOR (e.g. 1.3)") from exc
    if not (0 <= major <= 255 and 0 <= minor <= 255):
        raise ClientError("--version component out of range")
    return major, minor


def _arg_int(text: str, low: int, high: int, name: str, base: int = 0) -> int:
    try:
        value = int(text, base)
    except (TypeError, ValueError) as exc:
        raise argparse.ArgumentTypeError("%s: expected an integer" % name) from exc
    if not low <= value <= high:
        raise argparse.ArgumentTypeError(
            "%s: %d out of range %d..%d" % (name, value, low, high))
    return value


def _arg_octal_mode(text: str) -> int:
    try:
        value = int(text, 8)
    except (TypeError, ValueError) as exc:
        raise argparse.ArgumentTypeError(
            "--mode: expected an octal create mode (e.g. 0644)") from exc
    if not 0 <= value <= 0o7777:
        raise argparse.ArgumentTypeError("--mode: out of range 0..07777")
    return value


def _arg_timeout(text: str) -> float:
    try:
        value = float(text)
    except (TypeError, ValueError) as exc:
        raise argparse.ArgumentTypeError("--timeout: expected seconds") from exc
    if value != value or not (0.001 <= value <= 60.0):
        raise argparse.ArgumentTypeError("--timeout: expected finite 0.001..60 seconds")
    return value


def _arg_digest(text: str, length: int, name: str) -> str:
    if (not isinstance(text, str) or len(text) != length * 2 or
            any(c not in "0123456789abcdefABCDEF" for c in text)):
        raise argparse.ArgumentTypeError(
            "%s: expected exactly %d hex characters" % (name, length * 2))
    return text.lower()


def validate_path(path: str, what: str = "path") -> str:
    """Validate a wire path locally; reject traversal, relative, NUL, oversize."""
    if not isinstance(path, str):
        raise ClientError("%s must be a string" % what)
    if "\x00" in path:
        raise ClientError("%s contains NUL: %r" % (what, path))
    if not path.startswith("/"):
        raise ClientError("%s must be absolute: %r" % (what, path))
    try:
        raw = path.encode("utf-8")
    except UnicodeEncodeError as exc:
        raise ClientError("%s is not valid UTF-8" % what) from exc
    if len(raw) > oracle.MAX_PATH_BYTES:
        raise ClientError("%s too long (%d > %d bytes)" % (
            what, len(raw), oracle.MAX_PATH_BYTES))
    if ".." in path:
        raise ClientError("%s may not contain '..': %r" % (what, path))
    return path


def validate_host(host: str) -> str:
    """Validate a server hostname/address locally before opening a socket."""
    if not isinstance(host, str) or not host:
        raise ClientError("--host must be a non-empty hostname or address")
    if len(host) > 253:
        raise ClientError("--host is too long (max 253 characters)")
    if any(ord(ch) < 0x21 or ord(ch) == 0x7F for ch in host):
        raise ClientError("--host contains whitespace or control characters")
    return host


def _write_data(args: argparse.Namespace) -> bytes:
    chosen = (int(args.data is not None) + int(args.data_hex is not None) +
              int(args.input is not None))
    if chosen != 1:
        raise ClientError(
            "write requires exactly one of --data, --data-hex, or --input")
    if args.input is not None:
        try:
            with Path(args.input).open("rb") as handle:
                data = handle.read(MAX_WRITE_BYTES + 1)
        except (OSError, TypeError, ValueError) as exc:
            raise ClientError("cannot read input %s: %s" %
                              (args.input, exc)) from exc
    elif args.data_hex is not None:
        if not isinstance(args.data_hex, str):
            raise ClientError("--data-hex must be valid hex")
        if len(args.data_hex) > MAX_WRITE_BYTES * 2:
            raise ClientError("--data-hex exceeds %d bytes" % MAX_WRITE_BYTES)
        try:
            data = bytes.fromhex(args.data_hex)
        except (TypeError, ValueError) as exc:
            raise ClientError("--data-hex must be valid hex") from exc
    else:
        if not isinstance(args.data, str):
            raise ClientError("--data must be text")
        try:
            data = args.data.encode("utf-8")
        except UnicodeEncodeError as exc:
            raise ClientError("--data is not valid UTF-8") from exc
    if len(data) > MAX_WRITE_BYTES:
        raise ClientError("write payload exceeds %d bytes" % MAX_WRITE_BYTES)
    return data


def _write_flags(flags: Any) -> int:
    if isinstance(flags, bool) or not isinstance(flags, int) or not 0 <= flags <= 0xFFFF:
        raise ClientError("write --flags must be an integer 0..0xffff")
    if flags & ~oracle.ALLOWED_OPEN_FLAGS:
        raise ClientError("write --flags 0x%04x has unsupported bits" % flags)
    if (flags & oracle.O_ACCMODE) not in (oracle.O_WRONLY, oracle.O_RDWR):
        raise ClientError("write --flags must select O_WRONLY or O_RDWR")
    return flags


def _write_mode(mode: Any) -> int:
    if isinstance(mode, bool) or not isinstance(mode, int) or not 0 <= mode <= 0o7777:
        raise ClientError("--mode must be an octal create mode 0..07777")
    return mode


def _write_chunk(chunk: Any) -> int:
    if (isinstance(chunk, bool) or not isinstance(chunk, int) or
            not 1 <= chunk <= oracle.MAX_IO_BYTES):
        raise ClientError("--chunk must be 1..%d" % oracle.MAX_IO_BYTES)
    return chunk


def _stat_dict(st: Any) -> dict:
    return {
        "mode": int(st.mode),
        "mode_octal": "0o%o" % int(st.mode),
        "uid": int(st.uid),
        "gid": int(st.gid),
        "size": int(st.size),
        "atime": int(st.atime),
        "mtime": int(st.mtime),
        "ctime": int(st.ctime),
        "is_dir": bool(st.is_dir),
        "is_file": bool(st.is_file),
    }


@contextlib.contextmanager
def connected(args: argparse.Namespace):
    """Open a UDP client, MOUNT, yield (client, mount_info), then UMOUNT/close."""
    validate_host(args.host)
    validate_path(args.mountpoint, "mountpoint")
    c = oracle.TnfsOracleClient(
        args.host, args.port, timeout=args.timeout, retries=args.retries)
    primary_exc = None
    try:
        info = c.mount(
            mountpoint=args.mountpoint, version=parse_version(args.version),
            user=args.user, password=args.password)
        yield c, info
    except BaseException as exc:  # noqa: BLE001 - preserve primary error
        primary_exc = exc
        raise
    finally:
        try:
            if c.session is not None:
                c.umount()
        except Exception:
            if primary_exc is None:
                raise
        finally:
            c.close()


def _base_result(schema: str, args: argparse.Namespace) -> dict:
    return {
        "schema": schema,
        "host": args.host,
        "port": args.port,
    }


def cmd_mount(args: argparse.Namespace) -> dict:
    with connected(args) as (_client, info):
        result = _base_result(SCHEMA_MOUNT, args)
        result.update({
            "mountpoint": args.mountpoint,
            "session": int(info["session"]),
            "version": [int(info["version"][0]), int(info["version"][1])],
            "retry_ms": int(info["retry_ms"]),
        })
    result["umounted"] = True
    return result


def cmd_umount(args: argparse.Namespace) -> dict:
    with connected(args) as (_client, info):
        session = int(info["session"])
    result = _base_result(SCHEMA_UMOUNT, args)
    result.update({
        "mountpoint": args.mountpoint,
        "session": session,
        "umounted": True,
    })
    return result


def cmd_stat(args: argparse.Namespace) -> dict:
    path = validate_path(args.path)
    with connected(args) as (client, _info):
        st = client.stat(path)
    result = _base_result(SCHEMA_STAT, args)
    result["path"] = path
    result["stat"] = _stat_dict(st)
    return result


def cmd_open(args: argparse.Namespace) -> dict:
    path = validate_path(args.path)
    with connected(args) as (client, _info):
        fd = client.open(path, args.flags, args.mode)
        try:
            st = client.stat(path)
        except Exception:
            try:
                client.close_file(fd)
            except Exception:
                pass
            raise
        client.close_file(fd)
    result = _base_result(SCHEMA_OPEN, args)
    result.update({
        "path": path,
        "fd": int(fd),
        "flags": int(args.flags),
        "mode": int(args.mode),
        "mode_octal": "0o%o" % int(args.mode),
        "stat": _stat_dict(st),
    })
    return result


def _read_file(client: Any, path: str, chunk_size: int,
               max_bytes: int) -> tuple[bytes, int]:
    """OPEN/READ.../CLOSE path; return (bytes, READ replies observed)."""
    fd = client.open(path, oracle.O_RDONLY)
    parts = []
    total = 0
    reads = 0
    try:
        while True:
            part = client.read(fd, chunk_size)
            if not part:
                break
            if len(part) > chunk_size:
                raise oracle.TnfsCodecError(
                    "READ reply %d exceeds requested %d" %
                    (len(part), chunk_size))
            reads += 1
            total += len(part)
            if total > max_bytes:
                raise ClientError(
                    "read of %s exceeds --max-bytes %d" % (path, max_bytes))
            parts.append(part)
    finally:
        client.close_file(fd)
    return b"".join(parts), reads


def cmd_read(args: argparse.Namespace) -> dict:
    path = validate_path(args.path)
    output = Path(args.output) if args.output is not None else None
    with connected(args) as (client, _info):
        data, _reads = _read_file(client, path, args.chunk, args.max_bytes)
    if output is not None:
        try:
            output.write_bytes(data)
        except OSError as exc:
            raise ClientError("cannot write output %s: %s" %
                              (output, exc)) from exc
    result = _base_result(SCHEMA_READ, args)
    result.update({
        "path": path,
        "bytes": len(data),
        "output": str(output) if output is not None else None,
        "data_hex": None if output is not None else data.hex(),
    })
    return result


def cmd_checksum(args: argparse.Namespace) -> dict:
    path = validate_path(args.path)
    with connected(args) as (client, _info):
        data, reads = _read_file(client, path, args.chunk, args.max_bytes)
    sha256 = hashlib.sha256(data).hexdigest()
    crc32 = "%08x" % (zlib.crc32(data) & 0xFFFFFFFF)
    mismatches = []
    if args.expect_sha256 is not None and args.expect_sha256 != sha256:
        mismatches.append("sha256 expected %s got %s" %
                          (args.expect_sha256, sha256))
    if args.expect_crc32 is not None and args.expect_crc32 != crc32:
        mismatches.append("crc32 expected %s got %s" %
                          (args.expect_crc32, crc32))
    if mismatches:
        raise ChecksumError("checksum mismatch on %s: %s" %
                            (path, "; ".join(mismatches)))
    result = _base_result(SCHEMA_CHECKSUM, args)
    result.update({
        "path": path,
        "bytes": len(data),
        "chunks": reads,
        "sha256": sha256,
        "crc32": crc32,
        "expected_sha256": args.expect_sha256,
        "expected_crc32": args.expect_crc32,
        "verified": (args.expect_sha256 is not None or
                     args.expect_crc32 is not None),
    })
    return result


def cmd_write(args: argparse.Namespace) -> dict:
    path = validate_path(args.path)
    flags = _write_flags(args.flags)
    mode = _write_mode(args.mode)
    chunk_size = _write_chunk(args.chunk)
    data = _write_data(args)
    with connected(args) as (client, _info):
        fd = client.open(path, flags, mode)
        written = 0
        chunks = 0
        primary_exc = None
        try:
            for off in range(0, len(data), chunk_size):
                part = data[off:off + chunk_size]
                count = client.write(fd, part)
                if count != len(part):
                    raise ClientError(
                        "short WRITE at offset %d: %d != %d" %
                        (off, count, len(part)))
                written += count
                chunks += 1
        except BaseException as exc:  # noqa: BLE001 - close fd, keep primary
            primary_exc = exc
            raise
        finally:
            try:
                client.close_file(fd)
            except Exception:
                if primary_exc is None:
                    raise
        st = client.stat(path)
    result = _base_result(SCHEMA_WRITE, args)
    result.update({
        "path": path,
        "flags": int(flags),
        "mode": int(mode),
        "mode_octal": "0o%o" % int(mode),
        "bytes": len(data),
        "chunks": chunks,
        "written": written,
        "stat": _stat_dict(st),
    })
    return result


def cmd_lseek(args: argparse.Namespace) -> dict:
    path = validate_path(args.path)
    if args.whence == "set":
        whence = oracle.SEEK_SET
    elif args.whence == "cur":
        whence = oracle.SEEK_CUR
    elif args.whence == "end":
        whence = oracle.SEEK_END
    else:
        raise ClientError("--whence must be set, cur or end")
    if (isinstance(args.offset, bool) or not isinstance(args.offset, int) or
            not -0x80000000 <= args.offset <= 0x7FFFFFFF):
        raise ClientError("--offset must be an integer -2147483648..2147483647")
    with connected(args) as (client, _info):
        fd = client.open(path, oracle.O_RDONLY)
        try:
            position = client.lseek(fd, args.offset, whence)
        finally:
            client.close_file(fd)
    result = _base_result(SCHEMA_LSEEK, args)
    result.update({
        "path": path,
        "offset": int(args.offset),
        "whence": args.whence,
        "position": int(position),
    })
    return result


def cmd_mkdir(args: argparse.Namespace) -> dict:
    path = validate_path(args.path)
    with connected(args) as (client, _info):
        client.mkdir(path)
        st = client.stat(path)
    result = _base_result(SCHEMA_MKDIR, args)
    result.update({"path": path, "stat": _stat_dict(st)})
    return result


def cmd_rmdir(args: argparse.Namespace) -> dict:
    path = validate_path(args.path)
    with connected(args) as (client, _info):
        client.rmdir(path)
    result = _base_result(SCHEMA_RMDIR, args)
    result["path"] = path
    return result


def cmd_unlink(args: argparse.Namespace) -> dict:
    path = validate_path(args.path)
    with connected(args) as (client, _info):
        client.unlink(path)
    result = _base_result(SCHEMA_UNLINK, args)
    result["path"] = path
    return result


def cmd_chmod(args: argparse.Namespace) -> dict:
    path = validate_path(args.path)
    mode = _write_mode(args.mode)
    with connected(args) as (client, _info):
        client.chmod(path, mode)
        st = client.stat(path)
    result = _base_result(SCHEMA_CHMOD, args)
    result.update({
        "path": path,
        "mode": int(mode),
        "mode_octal": "0o%o" % int(mode),
        "stat": _stat_dict(st),
    })
    return result


def cmd_rename(args: argparse.Namespace) -> dict:
    old_path = validate_path(args.old, "old path")
    new_path = validate_path(args.new, "new path")
    with connected(args) as (client, _info):
        client.rename(old_path, new_path)
        st = client.stat(new_path)
    result = _base_result(SCHEMA_RENAME, args)
    result.update({
        "old_path": old_path,
        "new_path": new_path,
        "stat": _stat_dict(st),
    })
    return result


def cmd_size(args: argparse.Namespace) -> dict:
    with connected(args) as (client, _info):
        total_kib = client.size()
        total_bytes = client.size(by_bytes=True)
    result = _base_result(SCHEMA_SIZE, args)
    result.update({"total_kib": int(total_kib),
                   "total_bytes": int(total_bytes)})
    return result


def cmd_free(args: argparse.Namespace) -> dict:
    with connected(args) as (client, _info):
        free_kib = client.free()
        free_bytes = client.free(by_bytes=True)
    result = _base_result(SCHEMA_FREE, args)
    result.update({"free_kib": int(free_kib),
                   "free_bytes": int(free_bytes)})
    return result


def cmd_dir(args: argparse.Namespace) -> dict:
    path = validate_path(args.path)
    x_defaults = (args.diropt == 0 and args.dirsort == 0 and
                  args.max_results == 0 and args.wildcard == "" and
                  args.batch == 0)
    if not args.opendirx and not x_defaults:
        raise ClientError("--diropt/--dirsort/--max-results/--wildcard/--batch "
                          "require --opendirx")
    try:
        oracle.encode_cstr(args.wildcard, "wildcard")
    except oracle.TnfsCodecError as exc:
        raise ClientError(str(exc)) from exc
    with connected(args) as (client, _info):
        if args.opendirx:
            _handle, total, entries = client.listdirx(
                path, diropt=args.diropt, dirsort=args.dirsort,
                max_results=args.max_results, wildcard=args.wildcard,
                batch=args.batch)
            rows = [{
                "name": e.name,
                "flags": int(e.flags),
                "size": int(e.size),
                "mtime": int(e.mtime),
                "ctime": int(e.ctime),
            } for e in entries]
        else:
            names = client.listdir(path)
            total = len(names)
            rows = [{"name": n} for n in names]
    result = _base_result(SCHEMA_DIR, args)
    result.update({
        "path": path,
        "opendirx": bool(args.opendirx),
        "total": int(total),
        "count": len(rows),
        "entries": rows,
    })
    return result


def _build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="a2_tnfs_client",
        description="Host-side FujiNet TNFS 1.3 client (UDP, one-shot sessions)")
    p.add_argument("--host", default=oracle.DEFAULT_HOST,
                   help="TNFS server IPv4/hostname (default 127.0.0.1)")
    p.add_argument("--port", type=lambda s: _arg_int(s, 1, 65535, "--port"),
                   default=oracle.DEFAULT_PORT,
                   help="TNFS UDP port (default %d)" % oracle.DEFAULT_PORT)
    p.add_argument("--timeout", type=_arg_timeout, default=1.0,
                   help="per-attempt UDP timeout in seconds (default 1.0)")
    p.add_argument("--retries", type=lambda s: _arg_int(s, 0, 20, "--retries"),
                   default=2, help="UDP resend attempts (default 2)")
    p.add_argument("--mountpoint", default="/",
                   help="server mountpoint subdirectory (default /)")
    p.add_argument("--user", default="", help="MOUNT user (default empty)")
    p.add_argument("--password", default="", help="MOUNT password (default empty)")
    p.add_argument("--version", default="%d.%d" % oracle.PROTOCOL_VERSION,
                   help="protocol version MAJOR.MINOR (default 1.3)")
    p.add_argument("--json", action="store_true",
                   help="emit JSON output (default; accepted explicitly)")
    sub = p.add_subparsers(dest="command", required=True)

    sub.add_parser("mount", help="MOUNT/UMOUNT probe and print session metadata")
    sub.add_parser("umount", help="MOUNT/UMOUNT session-lifecycle probe")

    p_stat = sub.add_parser("stat", help="STAT a path")
    p_stat.add_argument("path")

    p_mkdir = sub.add_parser("mkdir", help="MKDIR a directory, then STAT it")
    p_mkdir.add_argument("path")

    p_rmdir = sub.add_parser("rmdir", help="RMDIR an empty directory")
    p_rmdir.add_argument("path")

    p_unlink = sub.add_parser("unlink", help="UNLINK a file")
    p_unlink.add_argument("path")

    p_chmod = sub.add_parser(
        "chmod", help="CHMOD permission bits (octal, server masks & 0777)")
    p_chmod.add_argument("path")
    p_chmod.add_argument("--mode", required=True, type=_arg_octal_mode,
                         help="permission bits in octal (e.g. 0600)")

    p_rename = sub.add_parser("rename", help="RENAME oldpath to newpath")
    p_rename.add_argument("old")
    p_rename.add_argument("new")

    sub.add_parser("size", help="SIZE/SIZEBYTES total capacity (KiB and bytes)")
    sub.add_parser("free", help="FREE/FREEBYTES free space (KiB and bytes)")

    p_open = sub.add_parser("open", help="OPEN, STAT and CLOSE a path")
    p_open.add_argument("path")
    p_open.add_argument("--flags", type=lambda s: _arg_int(s, 0, 0xFFFF, "--flags"),
                        default=oracle.O_RDONLY,
                        help="OPEN flags number (default 0x%x O_RDONLY)" %
                        oracle.O_RDONLY)
    p_open.add_argument("--mode", type=_arg_octal_mode, default=0o644,
                        help="OPEN create mode in octal (default 0644)")

    p_read = sub.add_parser("read", help="OPEN/READ a file and emit JSON hex or --output bytes")
    p_read.add_argument("path")
    p_read.add_argument("--chunk", type=lambda s: _arg_int(s, 1, oracle.MAX_IO_BYTES,
                                                          "--chunk"),
                        default=oracle.MAX_IO_BYTES,
                        help="READ chunk size 1..%d (default %d)" %
                        (oracle.MAX_IO_BYTES, oracle.MAX_IO_BYTES))
    p_read.add_argument("--max-bytes",
                        type=lambda s: _arg_int(s, 1, 1 << 32, "--max-bytes"),
                        default=DEFAULT_MAX_BYTES,
                        help="refuse reads above this many bytes")
    p_read.add_argument("--output", default=None,
                        help="write raw file bytes to FILE (JSON omits data_hex)")

    p_write = sub.add_parser("write", help="OPEN/WRITE.../CLOSE and STAT a file")
    p_write.add_argument("path")
    src = p_write.add_mutually_exclusive_group(required=True)
    src.add_argument("--data", default=None, help="UTF-8 text payload")
    src.add_argument("--data-hex", default=None, help="hex-encoded bytes payload")
    src.add_argument("--input", default=None, help="read raw payload from local FILE")
    p_write.add_argument("--flags",
                         type=lambda s: _arg_int(s, 0, 0xFFFF, "--flags"),
                         default=DEFAULT_WRITE_FLAGS,
                         help="OPEN flags number (default 0x%x O_WRONLY|O_CREAT|O_TRUNC)" %
                         DEFAULT_WRITE_FLAGS)
    p_write.add_argument("--mode", type=_arg_octal_mode, default=0o644,
                         help="OPEN create mode in octal (default 0644)")
    p_write.add_argument("--chunk",
                         type=lambda s: _arg_int(s, 1, oracle.MAX_IO_BYTES,
                                                 "--chunk"),
                         default=oracle.MAX_IO_BYTES,
                         help="WRITE chunk size 1..%d (default %d)" %
                         (oracle.MAX_IO_BYTES, oracle.MAX_IO_BYTES))

    p_csum = sub.add_parser(
        "checksum", help="OPEN/READ a file and compute SHA-256 and CRC32")
    p_csum.add_argument("path")
    p_csum.add_argument("--chunk",
                        type=lambda s: _arg_int(s, 1, oracle.MAX_IO_BYTES,
                                                "--chunk"),
                        default=oracle.MAX_IO_BYTES,
                        help="READ chunk size 1..%d (default %d)" %
                        (oracle.MAX_IO_BYTES, oracle.MAX_IO_BYTES))
    p_csum.add_argument("--max-bytes",
                        type=lambda s: _arg_int(s, 1, 1 << 32, "--max-bytes"),
                        default=DEFAULT_MAX_BYTES,
                        help="refuse reads above this many bytes")
    p_csum.add_argument("--expect-sha256", default=None,
                        type=lambda s: _arg_digest(s, 32, "--expect-sha256"),
                        help="fail (exit 1) unless SHA-256 matches 64 hex digits")
    p_csum.add_argument("--expect-crc32", default=None,
                        type=lambda s: _arg_digest(s, 4, "--expect-crc32"),
                        help="fail (exit 1) unless CRC32 matches 8 hex digits")

    p_lseek = sub.add_parser(
        "lseek", help="OPEN/LSEEK/CLOSE a file and report the new offset")
    p_lseek.add_argument("path")
    p_lseek.add_argument("--offset", required=True,
                          type=lambda s: _arg_int(s, -0x80000000, 0x7FFFFFFF,
                                                  "--offset"),
                          help="signed 32-bit offset")
    p_lseek.add_argument("--whence", choices=("set", "cur", "end"),
                         default="set",
                         help="seek origin (default set)")

    p_dir = sub.add_parser(
        "dir", aliases=["readdir"],
        help="list a directory (plain or OPENDIRX; alias: readdir)")
    p_dir.add_argument("path")
    p_dir.add_argument("--opendirx", action="store_true",
                       help="use OPENDIRX/READDIRX instead of OPENDIR/READDIR")
    p_dir.add_argument("--diropt", type=lambda s: _arg_int(s, 0, 0xFF, "--diropt"),
                       default=0, help="OPENDIRX diropt byte (default 0)")
    p_dir.add_argument("--dirsort", type=lambda s: _arg_int(s, 0, 0xFF, "--dirsort"),
                       default=0, help="OPENDIRX dirsort byte (default 0)")
    p_dir.add_argument("--max-results",
                       type=lambda s: _arg_int(s, 0, 0xFFFF, "--max-results"),
                       default=0, help="OPENDIRX max_results (0=server default)")
    p_dir.add_argument("--wildcard", default="",
                       help="OPENDIRX wildcard pattern (default empty)")
    p_dir.add_argument("--batch", type=lambda s: _arg_int(s, 0, 0xFF, "--batch"),
                       default=0, help="READDIRX batch count (0=fit, default 0)")
    return p


def run(args: argparse.Namespace) -> dict:
    if args.command == "mount":
        return cmd_mount(args)
    if args.command == "umount":
        return cmd_umount(args)
    if args.command == "stat":
        return cmd_stat(args)
    if args.command == "open":
        return cmd_open(args)
    if args.command == "read":
        return cmd_read(args)
    if args.command == "checksum":
        return cmd_checksum(args)
    if args.command == "write":
        return cmd_write(args)
    if args.command == "lseek":
        return cmd_lseek(args)
    if args.command in ("dir", "readdir"):
        return cmd_dir(args)
    if args.command == "mkdir":
        return cmd_mkdir(args)
    if args.command == "rmdir":
        return cmd_rmdir(args)
    if args.command == "unlink":
        return cmd_unlink(args)
    if args.command == "chmod":
        return cmd_chmod(args)
    if args.command == "rename":
        return cmd_rename(args)
    if args.command == "size":
        return cmd_size(args)
    if args.command == "free":
        return cmd_free(args)
    raise ClientError("unknown command %r" % args.command)


def _status_error(exc: Any) -> str:
    cmd = getattr(exc, "cmd", None)
    cmd_name = oracle.COMMAND_NAMES.get(cmd, "cmd-%s" % cmd)
    return "%s (0x%02x) on %s" % (
        oracle.status_name(exc.status), exc.status, cmd_name)


def main(argv: list[str] | None = None) -> int:
    parser = _build_parser()
    args = parser.parse_args(argv)
    try:
        result = run(args)
    except oracle.TnfsStatusError as exc:
        print("a2-tnfs-client: %s" % _status_error(exc), file=sys.stderr)
        return 1
    except ChecksumError as exc:
        print("a2-tnfs-client: %s" % exc, file=sys.stderr)
        return 1
    except oracle.TnfsTransportError as exc:
        print("a2-tnfs-client: transport: %s" % exc, file=sys.stderr)
        return 3
    except oracle.TnfsCodecError as exc:
        print("a2-tnfs-client: codec: %s" % exc, file=sys.stderr)
        return 2
    except ClientError as exc:
        print("a2-tnfs-client: %s" % exc, file=sys.stderr)
        return 2
    except OSError as exc:
        print("a2-tnfs-client: network: %s" % exc, file=sys.stderr)
        return 3
    print(json.dumps(result, sort_keys=True, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
