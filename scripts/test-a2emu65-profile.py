#!/usr/bin/env python3
"""Exercise PC aliases across LC mappings and main/aux fetches."""
import json
from pathlib import Path
import re
import subprocess
import tempfile


def main():
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        # Read-switch to B1, B2, then ROM. Each bank returns from $D000.
        # Finally switch RAMRD to auxiliary and back at consecutive PCs.
        loads = [
            ("main", 0x0300, "ad 8b c0 20 00 d0 ad 83 c0 20 00 d0 ad 82 c0 20 00 d0 8d 03 c0"),
            ("aux0", 0x0315, "8d 02 c0"),
            ("main", 0x0318, "4c 40 03"),
            ("lcb1", 0xD000, "ea 60"),
            ("lcb2", 0xD000, "a5 ff 60"),
            ("rom", 0xD000, "60"),
        ]
        command = ["a2emu65", "--pc", "0x0300", "--halt-pc", "0x0340"]
        for index, (region, address, code) in enumerate(loads):
            path = work / str(index)
            path.write_bytes(bytes.fromhex(code))
            command += ["--load", f"{region}:{address:#x}:{path}"]
        plain = subprocess.check_output(command, text=True)
        assert "HALT=HALT_PC" in plain
        output = work / "profile.json"
        assert subprocess.check_output(command + ["--profile", str(output)], text=True) == plain
        payload = output.read_bytes()
        assert subprocess.check_output(command + ["--profile", str(output)], text=True) == plain
        assert payload == output.read_bytes()
        histogram = json.loads(payload)
        counts = {entry["location"]: entry["cycles"] for entry in histogram["samples"]}
        assert sum(counts.values()) == histogram["cycles"] == int(re.search(r"cycles=(\d+)", plain)[1])
        for key, cycles in {"lcb1:$D000": 2, "lcb2:$D000": 3, "rom:$D000": 6,
                            "main:$0312": 4, "aux0:$0315": 4, "main:$0318": 3}.items():
            assert counts[key] == cycles, counts
        pb = work / "profile.pb.gz"
        assert subprocess.check_output(command + ["--profile", str(pb)], text=True) == plain
        top = subprocess.check_output(["go", "tool", "pprof", "-top", "-nodecount=0", str(pb)],
                                      text=True, stderr=subprocess.STDOUT)
        assert f"{histogram['cycles']}cycles total" in top, top
        assert all(key in top for key in counts), top
    print("a2emu65 profile: PASS")


if __name__ == "__main__":
    main()
