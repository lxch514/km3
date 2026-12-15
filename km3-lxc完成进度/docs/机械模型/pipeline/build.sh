#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 3 || $# -gt 4 ]]; then
  echo '用法: bash build.sh RAW.glb SOURCE.step EVAL.json [交付资源目录]' >&2
  exit 2
fi
here=$(dirname "$(realpath -- "$0")")
raw=$(realpath -- "$1")
step=$(realpath -- "$2")
evaluation=$(realpath -- "$3")
output=$(realpath -m -- "${4:-$here/../site/assets}")
scratch=${KM3_MESH_SCRATCH:-/tmp/km3-mechanical-build/mesh}
mkdir -p -- "$scratch"
run=$(mktemp -d "$scratch/km3.XXXXXXXX")
cp -- "$here/package.json" "$here/package-lock.json" "$run/"
# By default no network use. Only the pinned npm dependency is needed; no input path is sent to npm.
npm ci --prefix "$run" --offline --ignore-scripts --no-audit --no-fund
export PYTHONDONTWRITEBYTECODE=1
node "$here/mesh.mjs" "$raw" "$step" "$evaluation" "$run/assets" "$run"
g++ -std=c++17 -O3 -Wall -Wextra -pedantic "$here/raster.cpp" -o "$run/raster"
python3 "$here/render.py" "$run/assets" "$run" "$run/raster"
python3 "$here/verify.py" "$run/assets"
mkdir -p -- "$output"
for name in model.glb iso.webp front.webp back.webp left.webp right.webp top.webp bottom.webp scene.json; do
  install -m 0644 -- "$run/assets/$name" "$output/$name"
done
printf '验证完成；本地产物统计: %s\n' "$run/metrics.json"
