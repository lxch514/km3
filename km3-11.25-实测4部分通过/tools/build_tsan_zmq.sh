#!/usr/bin/env bash
# Build a fully TSan-instrumented, pinned ZeroMQ in a new caller-owned prefix.
set -euo pipefail

version=4.3.4
source_sha=c593001a89f5a85dd2ddf564805deb860e02471171b3f204944857336295c3e5
url="https://github.com/zeromq/libzmq/releases/download/v${version}/zeromq-${version}.tar.gz"
flags='-fsanitize=thread -fno-omit-frame-pointer -g -O1'
prefix=
archive=
jobs=2
build=0
dry_run=0
usage() {
  cat <<'EOF'
Usage: bash tools/build_tsan_zmq.sh [--build | --dry-run] [--prefix NEW_ABSOLUTE_PATH]
                                    [--archive LOCAL_TAR_GZ] [--jobs POSITIVE_INTEGER]
Default: read-only preview, with no downloads, directory creation, or compilation.
--build requires a NEW absolute user-owned non-system prefix (existing paths are refused).
--archive uses a local source package, with the same mandatory pinned SHA256 check.
--jobs defaults to 2. Source/build/logs are retained in a unique sibling of the prefix.
No sudo, system installation, TSan suppression, or global environment changes.
EOF
}
fail() { printf '%s\n' "$*" >&2; exit 2; }
while (($#)); do
  case "$1" in
    --build) build=1; shift ;;
    --dry-run) dry_run=1; shift ;;
    --prefix|--archive|--jobs)
      (($# >= 2)) && [[ -n "$2" && "$2" != --* ]] || fail "missing value: $1"
      case "$1" in
        --prefix) prefix=$2 ;; --archive) archive=$2 ;; --jobs) jobs=$2 ;;
      esac
      shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) fail 'unknown argument (see --help)' ;;
  esac
done
((build == 0 || dry_run == 0)) || fail '--build and --dry-run are mutually exclusive'
[[ "$jobs" =~ ^[1-9][0-9]*$ && ${#jobs} -le 6 ]] || fail '--jobs must be a positive integer of at most six digits'
((build == 0)) || [[ -n "$prefix" ]] || fail '--build requires --prefix'

# This check is read-only, including in preview mode. Do not normalize a dangerous
# argument silently or accept symlink parents: installation must stay in this tree.
if [[ -n "$prefix" ]]; then
  python3 -I - "$prefix" <<'PY'
import os
import pathlib
import sys

raw = sys.argv[1]
p = pathlib.Path(raw)
if (not p.is_absolute() or raw != os.path.normpath(raw) or raw.startswith('//')
        or any(c in raw for c in '\n\r\t;\\') or len(p.parts) < 3):
    sys.exit('prefix must be a normalized absolute path below a user-owned directory')
if p.parts[1] in ('bin', 'boot', 'dev', 'etc', 'lib', 'lib32', 'lib64', 'libx32',
                   'proc', 'root', 'run', 'sbin', 'sys', 'usr', 'var', 'opt', 'srv'):
    sys.exit('system prefix is forbidden')
if p.exists() or p.is_symlink():
    sys.exit('prefix already exists; refusing to overwrite or reuse unproven contents')
if raw != os.path.realpath(raw):
    sys.exit('prefix must not traverse symlinks')
parent = p.parent
while not parent.exists():
    parent = parent.parent
if not parent.is_dir() or parent.stat().st_uid != os.getuid() or not os.access(parent, os.W_OK):
    sys.exit('nearest existing prefix parent must be writable and owned by current user')
PY
fi
printf 'version=%s\nsource_url=%s\nsource_sha256=%s\nsanitizer=thread (full instrumentation)\nflags=%s\nprefix=%s\njobs=%s\n' \
  "$version" "$url" "$source_sha" "$flags" "${prefix:-<required with --build>}" "$jobs"
if ((build == 0)); then
  echo 'DRY RUN: no downloads, directory creation, compilation, or installation.'
  exit 0
fi
for tool in python3 cmake make sha256sum nm tee; do
  command -v "$tool" >/dev/null || fail "required command not found: $tool"
done
if [[ -n "$archive" ]]; then
  [[ -f "$archive" && ! -L "$archive" ]] || fail '--archive must be a regular non-symlink file'
  # Reject corrupt cached/local bytes before creating the prefix or work directory.
  [[ "$(sha256sum -- "$archive" | cut -d ' ' -f 1)" = "$source_sha" ]] || fail 'source SHA256 mismatch'
else
  command -v curl >/dev/null || fail 'required command not found: curl'
fi
mkdir -p -- "$(dirname -- "$prefix")"
work_dir=$(mktemp -d "$(dirname -- "$prefix")/.km3-zmq-tsan-build-XXXXXXXX")
echo "work_dir=$work_dir (retained, including on failure)"
exec > >(tee "$work_dir/build.log") 2>&1
run() {
  printf 'ARGV'; printf ' %q' "$@"; printf '\n'
  local rc=0
  "$@" || rc=$?
  printf 'RC=%d\n' "$rc"
  return "$rc"
}
if [[ -n "$archive" ]]; then
  run cp -- "$archive" "$work_dir/source.tar.gz"
else
  run curl --fail --location --silent --show-error --proto '=https' --proto-redir '=https' \
    "$url" -o "$work_dir/source.tar.gz"
fi
# Always hash the actual copied/downloaded bytes, even after checking --archive.
printf '%s  %s\n' "$source_sha" "$work_dir/source.tar.gz" | run sha256sum --check --strict -
run python3 -I - "$work_dir" "$version" <<'PY'
import pathlib
import shutil
import sys
import tarfile

work = pathlib.Path(sys.argv[1])
root = 'zeromq-' + sys.argv[2]
with tarfile.open(work / 'source.tar.gz', 'r:gz') as archive:
    members = archive.getmembers()
    seen = set()
    for item in members:
        p = pathlib.PurePosixPath(item.name)
        if (p.is_absolute() or '..' in p.parts or not p.parts or p.parts[0] != root
                or p.as_posix() != item.name.rstrip('/')
                or not (item.isdir() or item.isfile()) or p.as_posix() in seen):
            sys.exit('unsafe or duplicate source archive member; extraction refused')
        seen.add(p.as_posix())
    # Copy regular bytes ourselves: never restore tar ownership, special files,
    # symlinks, hardlinks, or setuid permissions, even with older Python versions.
    for item in members:
        target = work.joinpath(*pathlib.PurePosixPath(item.name).parts)
        if item.isdir():
            target.mkdir(parents=True, exist_ok=True)
        else:
            target.parent.mkdir(parents=True, exist_ok=True)
            with archive.extractfile(item) as source, target.open('xb') as dest:
                shutil.copyfileobj(source, dest)
            target.chmod(0o755 if item.mode & 0o111 else 0o644)
PY

# Upstream ENABLE_TSAN disables memory/atomic instrumentation with Clang flags.
# Keep it OFF and pass full compiler/linker instrumentation, as in the M8 build.
# M8's -r build explicitly used drafts + radix tree; release-tar defaults differ.
configure=(cmake -S "$work_dir/zeromq-$version" -B "$work_dir/build" -G 'Unix Makefiles'
  -DCMAKE_BUILD_TYPE=Debug "-DCMAKE_INSTALL_PREFIX=$prefix" -DCMAKE_INSTALL_LIBDIR=lib
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON "-DCMAKE_C_FLAGS=$flags" "-DCMAKE_CXX_FLAGS=$flags"
  -DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=thread -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread
  -DENABLE_TSAN=OFF -DENABLE_ASAN=OFF -DENABLE_UBSAN=OFF
  -DENABLE_DRAFTS=ON -DENABLE_RADIX_TREE=ON -DENABLE_WS=ON
  -DBUILD_SHARED=ON -DBUILD_STATIC=OFF -DBUILD_TESTS=OFF -DZMQ_BUILD_TESTS=OFF
  -DWITH_DOCS=OFF -DWITH_PERF_TOOL=OFF -DENABLE_CPACK=OFF)
run "${configure[@]}"
run cmake --build "$work_dir/build" --parallel "$jobs" --verbose
[[ ! -e "$prefix" && ! -L "$prefix" ]] || fail 'prefix appeared during build; refusing installation'
run cmake --install "$work_dir/build"
run python3 -I - "$work_dir" "$prefix" "$version" "$url" "$source_sha" "$flags" "${configure[@]}" <<'PY'
import hashlib
import json
import pathlib
import shlex
import subprocess
import sys

work, prefix = map(pathlib.Path, sys.argv[1:3])
version, url, source_sha, flags = sys.argv[3:7]
commands = json.loads((work / 'build/compile_commands.json').read_text())
for command in commands:
    args = shlex.split(command['command'])
    if '-fsanitize=thread' not in args or any(
            'sanitize-blacklist' in a or 'sanitize-ignorelist' in a
            or 'fno-sanitize' in a or 'tsan-instrument-' in a for a in args):
        sys.exit('compile command lacks full TSan instrumentation')
if not commands:
    sys.exit('no compile commands recorded')
cache = {}
for line in (work / 'build/CMakeCache.txt').read_text().splitlines():
    if '=' in line and ':' in line and not line.startswith(('#', '//')):
        key, value = line.split('=', 1)
        cache[key.split(':', 1)[0]] = value
library = prefix / 'lib/libzmq.so.5.2.4'
symbols = subprocess.check_output(['nm', '-D', str(library)], text=True)
if '__tsan_read' not in symbols or '__tsan_write' not in symbols or '__tsan_atomic' not in symbols:
    sys.exit('installed library lacks TSan memory/atomic instrumentation symbols')
(work / 'tsan-symbols.txt').write_text('\n'.join(
    line for line in symbols.splitlines() if '__tsan_' in line) + '\n')
outputs = {}
for path in sorted(prefix.rglob('*')):
    relative = str(path.relative_to(prefix))
    if path.is_symlink():
        if not path.resolve().is_relative_to(prefix):
            sys.exit('installed symlink escapes prefix')
        outputs[relative] = {'symlink': str(path.readlink())}
    elif path.is_file():
        outputs[relative] = {'sha256': hashlib.sha256(path.read_bytes()).hexdigest(),
                             'size': path.stat().st_size}
receipt = {
    'schema': 1, 'version': version, 'source_url': url, 'source_sha256': source_sha,
    'sanitizer': 'thread', 'full_instrumentation': True, 'suppressions': [],
    'flags': flags, 'prefix': str(prefix), 'work_dir': str(work),
    'configure_argv': sys.argv[7:], 'compiled_translation_units': len(commands),
    'compilers': {name: {'path': cache['CMAKE_' + name + '_COMPILER'],
                        'version': subprocess.check_output(
                            [cache['CMAKE_' + name + '_COMPILER'], '--version'], text=True)}
                  for name in ('C', 'CXX')},
    'cmake_version': subprocess.check_output(['cmake', '--version'], text=True),
    'outputs': outputs,
}
receipt_path = prefix / 'share/km3/libzmq-tsan-receipt.json'
receipt_path.parent.mkdir(parents=True, exist_ok=True)
receipt_path.write_text(json.dumps(receipt, indent=2, sort_keys=True) + '\n')
print('receipt=' + str(receipt_path))
print('compiled_translation_units=' + str(len(commands)))
print('installed_library_sha256=' + outputs['lib/libzmq.so.5.2.4']['sha256'])
PY
printf 'Use -DCMAKE_BUILD_RPATH=%q and LD_LIBRARY_PATH=%q for device TSan tests.\n' "$prefix/lib" "$prefix/lib"
