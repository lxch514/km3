#!/usr/bin/env bash
# PGDG16 与原生 km3-server 置备；默认 dry-run。
set -euo pipefail
exec python3 "$(dirname -- "${BASH_SOURCE[0]}")/server_deploy.py" provision "$@"
