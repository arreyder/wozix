#!/bin/sh
# KNOWN-BAD: inline mktemp argument can never be removed.
set -eu
trap 'true' EXIT
ls "$(mktemp -d)" >/dev/null
