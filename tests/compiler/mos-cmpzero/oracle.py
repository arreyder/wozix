"""Score guest observations independently and keep failures in the matrix."""
import json
import sys
from pathlib import Path

CASES = [(0, 0), (3, 0), (0, 1), (3, 1), (0, 256), (3, 256)]


def maux_records(trace):
    """Observe writes to the running application's bank via the debugger."""
    memory = {}
    started = stopped = False
    with trace.open() as source:
        for line in source:
            if not line.startswith("@W "):
                continue
            _, _, addr, value = line.split()
            addr, value = int(addr, 16), int(value, 16)
            if addr == 0x37C:
                started |= value == 151
                stopped |= value == 152
            if 0x304 <= addr < 0x320 and started and not stopped:
                memory[addr] = value
    if not (started and stopped) or memory.get(0x304) != 2:
        raise ValueError(f"{trace} lacks a completed probe")
    return bytes(memory[addr] for addr in range(0x308, 0x320))


def mailbox(data, name):
    compiler = 2 if "cc65" in name else 3
    if len(data) < 32 or data[:8] != bytes([65, 50, 76, 66, 2, 0, 0, compiler]):
        raise ValueError(f"{name} lacks a completed compiler mailbox")
    return data[8:32]


def score(name, records):
    observations = []
    for i, (seed, argument) in enumerate(CASES):
        low, high, hits, calls = records[4 * i:4 * i + 4]
        actual = [low | high << 8, hits, calls]
        effect = int(argument != 0 if name.endswith("-positive") else argument == 0)
        expected = [argument, effect, 0 if name.endswith("-no-call") else effect]
        observations.append({
            "rc21_seed": None if "cc65" in name else seed,
            "argument": argument, "actual": actual, "expected": expected,
            "correct": actual == expected,
        })
    return {
        "run": name, "correct": all(row["correct"] for row in observations),
        "observations": observations,
    }


def main(out):
    runs = [score(path.stem, mailbox(path.read_bytes(), path.stem))
            for path in sorted(out.glob("*.bin"))]
    for path in sorted(out.glob("mame-*/result.json")):
        result = json.loads(path.read_text())
        if not result["complete"]:
            raise ValueError(f"{path} was not complete")
        name = path.parent.name
        runs.append(score(name, mailbox(bytes.fromhex(result["mailbox"]), name)))
    for path in sorted(out.glob("maux-*/trace")):
        runs.append(score(path.parent.name, maux_records(path)))
    (out / "matrix.json").write_text(json.dumps(runs, indent=2) + "\n")
    for run in runs:
        print(run["run"], "correct" if run["correct"] else "wrong rows",
              [i for i, row in enumerate(run["observations"]) if not row["correct"]])


if __name__ == "__main__":
    main(Path(sys.argv[1]))
