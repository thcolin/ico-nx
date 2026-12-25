#!/bin/bash
# translate.sh <disc image>: takes the two files the translator reads out of your disc, builds the
# translator, and writes the game's C to generated/. Nothing it writes may be committed.
set -euo pipefail
[ -f "${1:-}" ] || { echo "usage: tools/switch/translate.sh <disc image>"; exit 1; }
disc=$(realpath "$1")
cd "$(dirname "$0")/../.."
python3 tools/extract_disc_files.py "$disc" baserom/pal
(cd tools/recomp && cargo build --release)
tools/recomp/target/release/icorecomp ee --config config/recomp.toml
tools/recomp/target/release/icorecomp vu1 --config config/recomp.toml
