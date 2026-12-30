#!/usr/bin/env python3
"""A2-411: resolve a machine profile's Super Serial Card slot (SSC_SLOT).

Fail-closed: a profile with 0 or >1 SSC cards is ambiguous unless the caller
passes an explicit override.
"""
import json

SSC = "ssc"


class ProfileError(Exception):
    pass


def load(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def ssc_slots(machine):
    slots = machine.get("slots") or {}
    return sorted(int(k) for k, v in slots.items() if v == SSC)


def resolve_ssc_slot(path, override=None):
    """Return the SSC slot: an explicit override wins; else infer from the
    profile. Raises ProfileError on 0 or >1 SSC cards (fail closed)."""
    if override is not None:
        if not 1 <= int(override) <= 7:
            raise ProfileError(f"ssc slot {override} out of range 1-7")
        return int(override)
    machine = load(path)
    found = ssc_slots(machine)
    if len(found) == 1:
        return found[0]
    if not found:
        raise ProfileError(f"{path}: no {SSC} card in profile")
    raise ProfileError(f"{path}: {len(found)} {SSC} cards (slots {found}); ambiguous")
