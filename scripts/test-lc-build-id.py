#!/usr/bin/env python3
"""Unit tests for scripts/lc-build-id.py verifying determinism and sensitivity
to libmaux.a, compiler binary, linker binary, app source, crt0-lc, link-lc.ld,
and build flags."""
import importlib.util
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "scripts" / "lc-build-id.py"
spec = importlib.util.spec_from_file_location("lc_build_id", SCRIPT)
mod = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = mod
spec.loader.exec_module(mod)


def make_ar(path: Path, members: list[tuple[str, bytes]], mtime: int) -> None:
    out = bytearray(b"!<arch>\n")
    for name, body in members:
        hdr = (
            f"{name + '/':<16}{mtime:<12}1000  1000  100644  {len(body):<10}`\n"
        ).encode("ascii")
        assert len(hdr) == 60
        out.extend(hdr)
        out.extend(body)
        if len(body) & 1:
            out.append(0x0A)
    path.write_bytes(bytes(out))


def main() -> int:
    with tempfile.TemporaryDirectory() as td1, tempfile.TemporaryDirectory() as td2:
        d1, d2 = Path(td1), Path(td2)
        for d, mtime in ((d1, 1700000000), (d2, 1799999999)):
            (d / "app.c").write_text("int main(void){return 0;}\n")
            (d / "crt0-lc.S").write_text(".text\n")
            (d / "link-lc.ld").write_text("MEMORY{}\n")
            (d / "driver.sh").write_text("#!/bin/sh\n")
            (d / "clang").write_bytes(b"\x7fELFcompiler-v1")
            (d / "lld").write_bytes(b"\x7fELFlinker-v1")
            make_ar(d / "libmaux.a", [("a.o", b"OBJ_A"), ("b.o", b"OBJ_B")], mtime)

        def bid(d: Path, flags: str = "-Oz -DMSH_USE_LC") -> str:
            return mod.compute_build_id(
                source=d / "app.c",
                crt0=d / "crt0-lc.S",
                ldscript=d / "link-lc.ld",
                lib=d / "libmaux.a",
                compiler=d / "clang",
                linker=d / "lld",
                driver=d / "driver.sh",
                flags=flags,
            )

        base = bid(d1)
        assert len(base) == 8 and int(base, 16) != 0, f"bad format: {base}"

        # 1. Identical inputs across different directories & archive timestamps -> identical ID
        assert bid(d2) == base, f"nondeterministic across dirs/timestamps: {base} vs {bid(d2)}"

        # 2. Symlink to compiler at a different path -> identical ID
        sym = d2 / "mos-common-clang"
        sym.symlink_to(d2 / "clang")
        bid_sym = mod.compute_build_id(
            source=d2 / "app.c", crt0=d2 / "crt0-lc.S", ldscript=d2 / "link-lc.ld",
            lib=d2 / "libmaux.a", compiler=sym, linker=d2 / "lld",
            driver=d2 / "driver.sh", flags="-Oz -DMSH_USE_LC",
        )
        assert bid_sym == base, "symlink path leaked into build ID"

        # 3. Changing libmaux.a content changes ID
        make_ar(d2 / "libmaux.a", [("a.o", b"OBJ_A_MOD"), ("b.o", b"OBJ_B")], 1700000000)
        assert bid(d2) != base, "libmaux.a change did not change ID"
        make_ar(d2 / "libmaux.a", [("a.o", b"OBJ_A"), ("b.o", b"OBJ_B")], 1700000000)

        # 4. Changing compiler binary changes ID
        (d2 / "clang").write_bytes(b"\x7fELFcompiler-v2-repaired")
        assert bid(d2) != base, "compiler binary change did not change ID"
        (d2 / "clang").write_bytes(b"\x7fELFcompiler-v1")

        # 5. Changing linker binary changes ID
        (d2 / "lld").write_bytes(b"\x7fELFlinker-v2-repaired")
        assert bid(d2) != base, "linker binary change did not change ID"
        (d2 / "lld").write_bytes(b"\x7fELFlinker-v1")

        # 6. Changing app source changes ID
        (d2 / "app.c").write_text("int main(void){return 1;}\n")
        assert bid(d2) != base, "source change did not change ID"
        (d2 / "app.c").write_text("int main(void){return 0;}\n")

        # 7. Changing crt0-lc.S changes ID
        (d2 / "crt0-lc.S").write_text(".text\nnop\n")
        assert bid(d2) != base, "crt0-lc.S change did not change ID"
        (d2 / "crt0-lc.S").write_text(".text\n")

        # 8. Changing link-lc.ld changes ID
        (d2 / "link-lc.ld").write_text("MEMORY{ram:ORIGIN=0x800}\n")
        assert bid(d2) != base, "link-lc.ld change did not change ID"
        (d2 / "link-lc.ld").write_text("MEMORY{}\n")

        # 9. Changing build flags changes ID
        assert bid(d2, flags="-Os -DMSH_USE_LC") != base, "flags change did not change ID"

        # 10. CLI invocation matches module output
        cli = subprocess.check_output(
            [
                sys.executable, str(SCRIPT),
                "--source", str(d1 / "app.c"),
                "--crt0", str(d1 / "crt0-lc.S"),
                "--ldscript", str(d1 / "link-lc.ld"),
                "--lib", str(d1 / "libmaux.a"),
                "--compiler", str(d1 / "clang"),
                "--linker", str(d1 / "lld"),
                "--driver", str(d1 / "driver.sh"),
                "--flags", "-Oz -DMSH_USE_LC",
            ],
            text=True,
        ).strip()
        assert cli == base, f"CLI mismatch: {cli} vs {base}"

    print("test-lc-build-id: 10/10 PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
