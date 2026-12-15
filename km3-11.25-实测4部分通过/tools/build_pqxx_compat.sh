#!/usr/bin/env bash
# Build the pinned 6.4.5 exception-safety repair without changing system packages.
set -euo pipefail

commit=a6b1d60e74c1427c8ac2324b85cd4a0dc2068332
source_sha=077955ae3187a76ce8fc2166f07477eeca53a464363e6cedb686c22a6a556477
connection_sha=242cd77f05a6c204e8a6e794ae386d800d4f782892f81aa460da9d1a1e90d969
url="https://codeload.github.com/jtv/libpqxx/tar.gz/$commit"
repo_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
patch_file="$repo_dir/server/cmake/libpqxx-6.4.5-pgresult-raii.patch"
mode=none
prefix=
archive=
build=0
while (($#)); do
  case "$1" in
    --build) build=1; shift ;;
    --prefix|--sanitizer|--archive)
      (($# >= 2)) || { echo "missing value: $1" >&2; exit 2; }
      case "$1" in
        --prefix) prefix=$2 ;; --sanitizer) mode=$2 ;; --archive) archive=$2 ;;
      esac
      shift 2 ;;
    --help)
      echo "Usage: $0 [--build --prefix ABSENT_ABSOLUTE_USER_PATH] [--sanitizer none|address|thread] [--archive VERIFIED_TAR_GZ]"
      echo "Default is a read-only dry run. --build downloads only the pinned source (or checks --archive), builds -j2, and installs a static library to a new user-owned prefix."
      exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
case "$mode" in
  none) flags='-O2 -g -fno-omit-frame-pointer'; link_flags='' ;;
  address) flags='-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined'; link_flags='-fsanitize=address,undefined' ;;
  thread) flags='-O1 -g -fno-omit-frame-pointer -fsanitize=thread'; link_flags='-fsanitize=thread' ;;
  *) echo "invalid sanitizer: $mode" >&2; exit 2 ;;
esac
printf 'version=6.4.5\ncommit=%s\nsource_url=%s\nsource_sha256=%s\npatch=%s\nsanitizer=%s\nflags=%s\nprefix=%s\n' \
  "$commit" "$url" "$source_sha" "$patch_file" "$mode" "$flags" "${prefix:-<required with --build>}"
if ((build == 0)); then
  echo 'DRY RUN: no downloads, directory creation, compilation, or installation.'
  exit 0
fi
[[ -n "$prefix" ]] || { echo '--build requires --prefix' >&2; exit 2; }
# Reject existing destinations, symlink components, system paths, and other users'
# directories. CMake install may only create a new prefix below an owned parent.
python3 - "$prefix" <<'PY'
import os, pathlib, sys
p = pathlib.Path(sys.argv[1])
if not p.is_absolute() or str(p) != os.path.normpath(str(p)) or p.exists() or p.is_symlink():
    sys.exit('prefix must be a new, normalized absolute path')
if str(p) != os.path.realpath(p):
    sys.exit('prefix must not traverse symlinks')
if p.parts[1] in ('bin', 'boot', 'dev', 'etc', 'lib', 'lib64', 'proc', 'root', 'run', 'sbin', 'sys', 'usr', 'var'):
    sys.exit('system prefix is forbidden')
ancestor = p.parent
while not ancestor.exists():
    ancestor = ancestor.parent
if ancestor.stat().st_uid != os.getuid() or not os.access(ancestor, os.W_OK):
    sys.exit('nearest existing prefix parent must be writable and owned by current user')
PY
work_dir=$(mktemp -d /tmp/km3-m3-pqxx-build-XXXXXXXX)
echo "work_dir=$work_dir (retained for review; no automatic deletion)"
exec > >(tee "$work_dir/build.log") 2>&1
export TMPDIR="$work_dir"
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
  run curl --fail --location --silent --show-error "$url" -o "$work_dir/source.tar.gz"
fi
printf '%s  %s\n' "$source_sha" "$work_dir/source.tar.gz" | sha256sum --check --strict
run python3 - "$work_dir/source.tar.gz" "$work_dir" "$commit" <<'PY'
import pathlib, sys, tarfile
archive, dest, commit = sys.argv[1:]
root = 'libpqxx-' + commit
with tarfile.open(archive) as tar:
    for item in tar.getmembers():
        p = pathlib.PurePosixPath(item.name)
        if p.is_absolute() or '..' in p.parts or p.parts[0] != root or not (item.isfile() or item.isdir()):
            sys.exit('unexpected archive member: ' + item.name)
    tar.extractall(dest)
PY
source_dir="$work_dir/libpqxx-$commit"
printf '%s  %s\n' "$connection_sha" "$source_dir/src/connection_base.cxx" | sha256sum --check --strict
run patch --dry-run --batch --fuzz=0 -p1 -d "$source_dir" -i "$patch_file"
run patch --batch --fuzz=0 -p1 -d "$source_dir" -i "$patch_file"
run cmake -S "$source_dir" -B "$work_dir/build" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_INSTALL_PREFIX="$prefix" \
  -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_TEST=OFF -DSKIP_BUILD_TEST=ON \
  -DSKIP_PQXX_SHARED=ON -DSKIP_PQXX_STATIC=OFF \
  "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=$flags" "-DCMAKE_EXE_LINKER_FLAGS=$link_flags"
run cmake --build "$work_dir/build" --parallel 2
run cmake --install "$work_dir/build"
run python3 - "$prefix" "$mode" "$commit" "$source_sha" "$patch_file" "$flags" "$work_dir" "$url" <<'PY'
import hashlib, json, pathlib, subprocess, sys
prefix, mode, commit, source_sha, patch, flags, work, url = sys.argv[1:]
p = pathlib.Path(prefix)
sha = lambda x: hashlib.sha256(pathlib.Path(x).read_bytes()).hexdigest()
(p / 'lib/pkgconfig').mkdir(parents=True, exist_ok=True)
(p / 'lib/pkgconfig/libpqxx.pc').write_text(
    f'prefix={prefix}\nlibdir=${{prefix}}/lib\nincludedir=${{prefix}}/include\n\n'
    'Name: libpqxx\nDescription: libpqxx 6.4.5 with PGresult encoding RAII repair\nVersion: 6.4.5\n'
    'Requires.private: libpq\nLibs: ${libdir}/libpqxx.a\nLibs.private: -pthread\nCflags: -I${includedir}\n')
manifest = dict(schema=1, version='6.4.5', patch_id='pgresult-encoding-raii-1',
    sanitizer=mode, source_commit=commit, source_url=url, source_sha256=source_sha,
    patch_sha256=sha(patch), archive_sha256=sha(p / 'lib/libpqxx.a'),
    patched_connection_sha256=sha(pathlib.Path(work) / ('libpqxx-' + commit) / 'src/connection_base.cxx'),
    cxx_flags=flags, compiler=subprocess.check_output(['c++', '--version'], text=True).splitlines()[0],
    libpq_version=subprocess.check_output(['pkg-config', '--modversion', 'libpq'], text=True).strip(),
    prefix=prefix, work_dir=work)
(p / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
print(json.dumps(manifest, indent=2))
PY
echo "READY prefix=$prefix manifest=$prefix/manifest.json static=$prefix/lib/libpqxx.a log=$work_dir/build.log"
