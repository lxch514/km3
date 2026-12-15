#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PACKAGE_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
if [ -f "$SCRIPT_DIR/libkm3_lift_bench.so" ]; then
  RUST_BINARY=$SCRIPT_DIR/km3-lift-tui
  PACKAGE_ROOT=$SCRIPT_DIR
  PYTHONPATH="$SCRIPT_DIR/tools${PYTHONPATH:+:$PYTHONPATH}"
  KM3_LIFT_BENCH_LIBRARY="$SCRIPT_DIR/libkm3_lift_bench.so"
else
  RUST_BINARY=$SCRIPT_DIR/rust/target/release/km3-lift-tui
  PYTHONPATH="$PACKAGE_ROOT/tools${PYTHONPATH:+:$PYTHONPATH}"
  KM3_LIFT_BENCH_LIBRARY=${KM3_LIFT_BENCH_LIBRARY:-"$PACKAGE_ROOT/build-lift-bench/libkm3_lift_bench.so"}
fi
KM3_TS5009_BENCH_LIBRARY=${KM3_TS5009_BENCH_LIBRARY:-"$(dirname -- "$KM3_LIFT_BENCH_LIBRARY")/libkm3_ts5009_bench.so"}
export PYTHONPATH KM3_LIFT_BENCH_LIBRARY KM3_TS5009_BENCH_LIBRARY
LD_LIBRARY_PATH="$SCRIPT_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LD_LIBRARY_PATH
# Rust owns its A/B USB preflight and never enters the Python/TS5009 path.
if [ "${1:-}" = --rust ]; then
  shift
  if [ ! -x "$RUST_BINARY" ]; then
    echo "缺少 Rust 可执行文件：$RUST_BINARY" >&2
    echo "源码主机先运行 tools/lift_bench/build.sh；板端请安装完整交付包。" >&2
    exit 127
  fi
  if [ -f "$SCRIPT_DIR/fixed-fd2-port.conf" ]; then
    KM3_LIFT_FIXED_FD2_PORT=$(cat -- "$SCRIPT_DIR/fixed-fd2-port.conf")
    [ -n "$KM3_LIFT_FIXED_FD2_PORT" ] || { echo "固定 FD2 配置中的 USB 物理端口为空" >&2; exit 2; }
    export KM3_LIFT_FIXED_FD2_PORT
  fi
  HAS_CONFIG=0
  for ARG in "$@"; do
    case "$ARG" in --config|--config=*) HAS_CONFIG=1 ;; esac
  done
  if [ "$HAS_CONFIG" -eq 0 ] && [ -f "$SCRIPT_DIR/config.json" ]; then
    set -- --config "$SCRIPT_DIR/config.json" "$@"
  fi
  exec "$RUST_BINARY" "$@"
fi
if [ -f "$SCRIPT_DIR/fixed-fd2-port.conf" ]; then
  KM3_LIFT_FIXED_FD2_PORT=$(cat -- "$SCRIPT_DIR/fixed-fd2-port.conf")
  if [ -z "$KM3_LIFT_FIXED_FD2_PORT" ]; then
    echo "固定 FD2 配置中的 USB 物理端口为空" >&2
    exit 2
  fi
  if [ "$KM3_LIFT_FIXED_FD2_PORT" = auto ]; then
    unset KM3_LIFT_FIXED_FD2_PORT
    AUTO_FD2=1
  else
    export KM3_LIFT_FIXED_FD2_PORT
  fi
fi
resolve_auto() {
  KM3_LIFT_FIXED_FD2_PORT=$(python3 -m lift_bench.usb_preflight --resolve) || exit $?
  [ -n "$KM3_LIFT_FIXED_FD2_PORT" ] || { echo "USB 预检未返回端口" >&2; exit 1; }
  export KM3_LIFT_FIXED_FD2_PORT
}
if [ "${1:-}" = "--list-modules" ]; then
  shift
  PREFLIGHT_PORT=${KM3_LIFT_FIXED_FD2_PORT:-}
  PREVIOUS=
  for ARG in "$@"; do
    if [ "$PREVIOUS" = "--fixed-fd2-port" ]; then
      PREFLIGHT_PORT=$ARG
    fi
    PREVIOUS=$ARG
  done
  if [ -z "$PREFLIGHT_PORT" ] && [ "${AUTO_FD2:-0}" = 1 ]; then
    resolve_auto
    PREFLIGHT_PORT=$KM3_LIFT_FIXED_FD2_PORT
  fi
  if [ -n "$PREFLIGHT_PORT" ]; then
    python3 -m lift_bench.usb_preflight "$PREFLIGHT_PORT"
  fi
  HELPER_DIR=$(dirname -- "$KM3_LIFT_BENCH_LIBRARY")
  exec "$HELPER_DIR/km3-lift-can-helper" --list-modules "$@"
fi
# The plain interactive launch asks the operator before touching hardware.
DEFAULT_LAUNCH=0
[ "$#" -ne 0 ] || DEFAULT_LAUNCH=1
if [ "$DEFAULT_LAUNCH" -eq 1 ] && [ -t 0 ] && [ -t 1 ]; then
  if CHOSEN=$(python3 -m lift_bench.startup_picker 3>&2); then
    set -- --models "$CHOSEN"
  else
    STATUS=$?
    [ "$STATUS" -ne 1 ] || exit 0
    exit "$STATUS"
  fi
fi
HAS_CONFIG=0
OFFLINE=0
MODEL_LIST=a,b,ts5009
PREVIOUS_ARG=
for ARG in "$@"; do
  if [ "$PREVIOUS_ARG" = --models ]; then MODEL_LIST=$ARG; fi
  case "$ARG" in
    --models=*) MODEL_LIST=${ARG#--models=} ;;
    --config|--config=*) HAS_CONFIG=1 ;;
    --mock|--once|--help|-h) OFFLINE=1 ;;
  esac
  PREVIOUS_ARG=$ARG
done
if [ "$HAS_CONFIG" -eq 0 ] && [ -f "$SCRIPT_DIR/config.json" ]; then
  set -- --config "$SCRIPT_DIR/config.json" "$@"
fi
if [ "$MODEL_LIST" != ts5009 ] && [ "$OFFLINE" -eq 0 ] && [ -t 0 ] && [ -t 1 ]; then
  if [ "${AUTO_FD2:-0}" = 1 ]; then
    resolve_auto
  elif [ -n "${KM3_LIFT_FIXED_FD2_PORT:-}" ]; then
    python3 -m lift_bench.usb_preflight "$KM3_LIFT_FIXED_FD2_PORT"
  fi
fi
exec python3 -m lift_bench "$@"
