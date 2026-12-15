set -eu
cd /data/km3/hwtools/lift-bench-ee6120c2bbd7
export PYTHONDONTWRITEBYTECODE=1
export LD_LIBRARY_PATH="$PWD"
python3 tools/lift_bench/tests/verify_unified_pty.py --library "$PWD/libkm3_lift_bench.so" --ts5009-library "$PWD/libkm3_ts5009_bench.so" --mock-discovery multiple --output /data/km3/lift-bench-verification/unified-ee6120c2bbd7-root-multiple-pty
