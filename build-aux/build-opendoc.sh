#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# The viewer SDK is not on crates.io. Build its locked workspace without
# changing the checkout or linking any of the editor UI into Phayndr.
set -eu
source_file=$(realpath "$1")
output=$(realpath -m "$2")
license=$(realpath -m "$3")
notice=$(realpath -m "$4")
revision=106345bc5d5f2ac370d2ad4eafa360400911b759
work=$(dirname "$output")/opendoc-build
mkdir -p "$work"
if [ -n "${PHAYNDR_OPENDOC_SOURCE:-}" ]; then
    repo=$PHAYNDR_OPENDOC_SOURCE
else
    repo="$work/$revision"
    if [ ! -e "$repo/Cargo.lock" ]; then
        git init -q "$repo"
        git -C "$repo" fetch --depth 1 https://github.com/CasualOffice/opendoc.git "$revision"
        git -C "$repo" checkout -q --detach "$revision"
    fi
fi
cd "$repo"
test "$(git rev-parse HEAD)" = "$revision" || { echo "Expected OpenDoc $revision" >&2; exit 1; }
export CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$work/target}"
export CARGO_PROFILE_RELEASE_LTO=false CARGO_PROFILE_RELEASE_CODEGEN_UNITS=16
cargo build --release --locked -p opendoc-viewer --features formats
lib="$CARGO_TARGET_DIR/release"
rustc --edition 2024 -O -C strip=symbols -L "dependency=$lib/deps" \
      --extern "opendoc_viewer=$lib/libopendoc_viewer.rlib" "$source_file" -o "$output"
cp LICENSE "$license"
cp NOTICE "$notice"
