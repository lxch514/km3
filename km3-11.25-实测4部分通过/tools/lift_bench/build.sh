#!/bin/sh
# Build on a development host only. The delivered package never invokes Cargo.
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
export CARGO_TARGET_AARCH64_UNKNOWN_LINUX_GNU_LINKER=${CARGO_TARGET_AARCH64_UNKNOWN_LINUX_GNU_LINKER:-aarch64-linux-gnu-gcc}
exec cargo build --locked --release --target-dir "$SCRIPT_DIR/rust/target" --manifest-path "$SCRIPT_DIR/rust/Cargo.toml" "$@"
