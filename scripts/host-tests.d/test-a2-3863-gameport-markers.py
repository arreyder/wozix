#!/usr/bin/env python3
# a2-host-only: yes
# A2-3863 / gh#53: HDK game-port timing marker host reference tests.
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TEST = os.path.join(ROOT, "tools", "test-a2gpmark.py")
raise SystemExit(subprocess.call([sys.executable, "-I", "-B", TEST]))
