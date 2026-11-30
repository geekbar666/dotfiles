#!/bin/sh
# Build the patched ncspot (Library "Search" tab) without libpulse-dev: a pkg-config shim points at the runtime libs.
cd "$(dirname "$0")"
PKG_CONFIG_PATH="$PWD/.shim/pkgconfig" RUSTFLAGS="-L $PWD/.shim/lib" nice ~/.cargo/bin/cargo build --release --locked "$@"
