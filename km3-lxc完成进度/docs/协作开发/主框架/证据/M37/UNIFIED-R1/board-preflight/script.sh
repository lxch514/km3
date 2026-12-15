set -eu
cd /data/km3/hwtools/lift-bench-ee6120c2bbd7
export PYTHONDONTWRITEBYTECODE=1
pwd
sha256sum -c SHA256SUMS
if [ -f INSTALL-SHA256SUMS ]; then sha256sum -c INSTALL-SHA256SUMS; fi
sh -n run.sh
./run.sh --help
readlink /proc/self/ns/mnt
cat /proc/sys/kernel/random/boot_id
findmnt -n -o SOURCE,FSTYPE,TARGET /data
systemctl is-enabled data.mount
cat /sys/class/net/can0/operstate /sys/class/net/can1/operstate
