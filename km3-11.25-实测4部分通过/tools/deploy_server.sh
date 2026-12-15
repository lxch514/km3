#!/usr/bin/env bash
# 原生服务器发布；默认 dry-run，不上传、不修改远端。
set -euo pipefail
exec python3 "$(dirname -- "${BASH_SOURCE[0]}")/server_deploy.py" deploy "$@"
