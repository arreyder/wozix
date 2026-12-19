#!/bin/sh
# KNOWN-BAD: drives cargo test with core dumps still enabled.
set -eu
cargo test --offline --quiet
