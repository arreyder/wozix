#!/usr/bin/env python3
"""check-qual-fast-promote.py -- Server-verified fast-promote check for trunk-ci (A2-3272 #1).

Verifies two independent preconditions before trunk-ci promotes a card staged
by pr-qualify directly to latest-green.hdv:
  1. Server-side truth: GET <ctl_url>/qualified/<sha> returns qualified=true
     and exact matching sha (re-verified by merge-bot against ci API).
  2. Artifact integrity: <card_hdv> exists, is non-empty, and its SHA-256 equals
     the recorded <card_sha256> file.

Exits 0 ONLY when both hold; exits non-zero (fail-safe -> run full trunk-ci)
on any mismatch, controller denial, network error, or missing file.
"""
from __future__ import annotations

import argparse
import hashlib
import http.server
import json
import socketserver
import sys
import tempfile
import threading
import urllib.request
from pathlib import Path


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def verify_fast_promote(ctl_url: str, sha: str, img_path: Path, sha_path: Path) -> tuple[bool, str]:
    if not img_path.is_file() or img_path.stat().st_size == 0:
        return False, f"staged card missing or empty: {img_path}"
    if not sha_path.is_file():
        return False, f"staged sha256 missing: {sha_path}"
    want_hex = sha_path.read_text(encoding="utf-8").strip().split()[0].lower()
    if len(want_hex) != 64:
        return False, f"invalid staged sha256 file: {want_hex!r}"

    url = f"{ctl_url.rstrip('/')}/qualified/{sha}"
    try:
        with urllib.request.urlopen(url, timeout=10) as r:
            data = json.loads(r.read().decode("utf-8"))
    except Exception as e:
        return False, f"controller unreachable or error ({url}): {e}"

    if not isinstance(data, dict) or data.get("qualified") is not True or str(data.get("sha", "")).lower() != sha.lower():
        return False, f"controller declined fast-promote: {data}"

    got_hex = sha256_file(img_path)
    if got_hex != want_hex:
        return False, f"staged card sha256 mismatch ({got_hex} != {want_hex})"

    return True, (
        f"fast-promote verified PR #{data.get('pr_num')} "
        f"(pr-qualify #{data.get('wp_qualify_id')}) sha256={got_hex[:16]}..."
    )


def self_test() -> int:
    sha_ok = "a" * 40
    sha_no = "b" * 40

    class MockHandler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass

        def do_GET(self):
            if self.path == f"/qualified/{sha_ok}":
                body = json.dumps({"qualified": True, "sha": sha_ok, "pr_num": 4, "wp_qualify_id": 246}).encode()
            elif self.path == f"/qualified/{sha_no}":
                body = json.dumps({"qualified": False, "sha": sha_no}).encode()
            else:
                body = json.dumps({"qualified": True, "sha": "c" * 40}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    with socketserver.TCPServer(("127.0.0.1", 0), MockHandler) as srv:
        port = srv.server_address[1]
        t = threading.Thread(target=srv.serve_forever, daemon=True)
        t.start()
        base = f"http://127.0.0.1:{port}"
        try:
            with tempfile.TemporaryDirectory() as td:
                p = Path(td)
                img = p / "card.hdv"
                shaf = p / "card.sha256"
                img.write_bytes(b"WOZIX-QUAL-TEST-CARD")
                shaf.write_text(sha256_file(img) + "\n", encoding="utf-8")

                # 1. Positive control: server qualified=true + matching sha256 -> PASS
                ok, msg = verify_fast_promote(base, sha_ok, img, shaf)
                assert ok, f"positive control failed: {msg}"

                # 2. Negative control: controller qualified=false -> FAIL
                ok, _ = verify_fast_promote(base, sha_no, img, shaf)
                assert not ok, "qualified=false must be rejected"

                # 3. Negative control: controller returns different sha -> FAIL
                ok, _ = verify_fast_promote(base, "d" * 40, img, shaf)
                assert not ok, "mismatched controller sha must be rejected"

                # 4. Negative control: tampered card bytes -> FAIL
                img.write_bytes(b"TAMPERED-CARD")
                ok, _ = verify_fast_promote(base, sha_ok, img, shaf)
                assert not ok, "tampered card sha256 must be rejected"

                # 5. Negative control: missing card -> FAIL
                img.unlink()
                ok, _ = verify_fast_promote(base, sha_ok, img, shaf)
                assert not ok, "missing card must be rejected"
        finally:
            srv.shutdown()
    print("check-qual-fast-promote: SELF-TEST PASS (1 positive + 4 negative controls)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--ctl-url", default="")
    ap.add_argument("--sha", default="")
    ap.add_argument("--image", type=Path)
    ap.add_argument("--sha-file", type=Path)
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if not (args.ctl_url and args.sha and args.image and args.sha_file):
        print("usage: check-qual-fast-promote.py --ctl-url URL --sha SHA --image PATH --sha-file PATH", file=sys.stderr)
        return 2
    ok, msg = verify_fast_promote(args.ctl_url, args.sha, args.image, args.sha_file)
    print(f"trunk CI: {msg}", file=sys.stdout if ok else sys.stderr)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
