#!/usr/bin/env python3
"""A2-411: print a machine profile's SSC slot (SSC_SLOT) or exit 2."""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import machine_profile  # noqa: E402


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("profile", help="machines/<profile>.json")
    ap.add_argument("--ssc-slot", type=int, help="explicit override")
    a = ap.parse_args(argv)
    try:
        print(machine_profile.resolve_ssc_slot(a.profile, a.ssc_slot))
    except machine_profile.ProfileError as e:
        print(f"machine-ssc-slot: {e}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
