#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ -f "$SCRIPT_DIR/libkm3_ts5009_bench.so" ]; then
  PYTHONPATH="$SCRIPT_DIR/tools${PYTHONPATH:+:$PYTHONPATH}"
  KM3_TS5009_BENCH_LIBRARY="$SCRIPT_DIR/libkm3_ts5009_bench.so"
else
  REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
  PYTHONPATH="$REPO_ROOT/tools${PYTHONPATH:+:$PYTHONPATH}"
  KM3_TS5009_BENCH_LIBRARY=${KM3_TS5009_BENCH_LIBRARY:-"$REPO_ROOT/build-ts5009-bench/libkm3_ts5009_bench.so"}
fi
export PYTHONPATH KM3_TS5009_BENCH_LIBRARY
HAS_CONFIG=0
for ARG in "$@"; do
  case "$ARG" in --config|--config=*) HAS_CONFIG=1 ;; esac
done
if [ "$HAS_CONFIG" -eq 0 ] && [ -f "$SCRIPT_DIR/config.json" ]; then
  set -- --config "$SCRIPT_DIR/config.json" "$@"
fi
exec python3 -m ts5009_bench "$@"
