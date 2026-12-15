#!/usr/bin/env bash
# 可从任意当前目录调用；所有参数由 Python 入口处理。
set -euo pipefail
exec python3 "$(CDPATH= cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)/deploy_board.py" "$@"
