set -eu
cd /data/km3/hwtools/lift-bench-ee6120c2bbd7
export PYTHONDONTWRITEBYTECODE=1
guard_host_state() {
readlink /proc/self/ns/mnt
stat -c '%n mode=%a uid=%u gid=%g' /data /data/km3 /data/km3/hwtools "$PWD"
}
printf 'GUARD_HOST_BEFORE\n'
guard_host_state
trap 'printf "GUARD_HOST_AFTER\n"; guard_host_state' EXIT
set +e
./load-guard --test-socket
socket_rc=$?
set -e
printf 'SOCKET_SELFTEST_EXIT=%s EXPECTED=120\n' "$socket_rc"
[ "$socket_rc" -eq 120 ]
./load-guard --test-usb
LD_LIBRARY_PATH="$PWD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" ./load-guard python3 tools/testing/lift-bench-delivery/load_only.py .
cat /sys/class/net/can0/operstate /sys/class/net/can1/operstate
