"""Read-only USB topology diagnostics for the explicitly configured FD2 port."""
import re
import sys
import time
from pathlib import Path


SYSFS_USB = Path('/sys/bus/usb/devices')
_DEVICE_NAME = re.compile(r'[0-9]+-[0-9]+(?:\.[0-9]+)*\Z')
_closed_generations = {}


class DeviceAbsent(RuntimeError):
    """A complete sysfs scan found no FD2 device."""


def generation(port, root=SYSFS_USB):
    """Read the kernel device generation, never invoke the vendor SDK."""
    try:
        entry = root / port
        return tuple((entry / name).read_text(encoding='ascii').strip()
                     for name in ('busnum', 'devnum', 'idVendor', 'idProduct'))
    except (OSError, UnicodeError):
        return None


def require_reenumeration(port, old_generation):
    _closed_generations.setdefault(port, old_generation)


def _confirmed_missing(port, root):
    """Only a complete successful enumeration proves absence. IO/permission
    failures and a present node with unreadable generation prove nothing.
    """
    try:
        present = set()
        for entry in root.iterdir():
            if not _DEVICE_NAME.fullmatch(entry.name):
                continue
            vendor = (entry / 'idVendor').read_text(encoding='ascii').strip().lower()
            product = (entry / 'idProduct').read_text(encoding='ascii').strip().lower()
            if vendor == '3068' and product == '0009':
                present.add(entry.name)
        return port not in present
    except (OSError, UnicodeError):
        return False


def wait_for_reopen(port, timeout=12., stable_seconds=1., root=SYSFS_USB,
                    monotonic=time.monotonic, pause=time.sleep, cancel=None):
    """After actual close, require a NEW generation. Old sysfs presence cannot
    prove readiness: measured reset started seconds after SDK Close returned.
    Bounded failure never invokes or retries an SDK open. Final exit does not wait.
    """
    if port not in _closed_generations:
        return
    previous = _closed_generations[port]
    deadline = monotonic() + timeout
    candidate, since = None, None
    observed_missing = False
    while monotonic() < deadline:
        if cancel is not None and cancel():
            raise RuntimeError('已取消等待USB重新枚举；本次未打开SDK。')
        current = generation(port, root)
        if current is None and _confirmed_missing(port, root):
            observed_missing = True
        new_generation = (current != previous if previous is not None else observed_missing)
        valid = (current is not None and new_generation
                 and current[2:] == ('3068', '0009') and check(port, root) is None)
        if not valid or current != candidate:
            candidate, since = (current, monotonic()) if valid else (None, None)
        elif monotonic() - since >= stable_seconds:
            del _closed_generations[port]
            return
        pause(.05)
    raise RuntimeError('USB关闭后未观察到新的稳定枚举；本次未打开SDK。请检查连接或重新插拔，再按R重新发现。')


def resolve(root=SYSFS_USB):
    """Return the unique current port or raise a diagnostic without opening USB."""
    try:
        devices = []
        for entry in root.iterdir():
            if not _DEVICE_NAME.fullmatch(entry.name):
                continue
            vendor = (entry / 'idVendor').read_text(encoding='ascii').strip().lower()
            product = (entry / 'idProduct').read_text(encoding='ascii').strip().lower()
            if vendor == '3068' and product == '0009':
                devices.append(entry.name)
    except OSError as exc:
        code = f'（错误号 {exc.errno}）' if exc.errno is not None else ''
        raise RuntimeError(f'无法读取 USB sysfs{code}，无法确认固定端口；请检查系统 USB 状态及读取权限。') from exc
    except UnicodeError:
        raise RuntimeError('USB sysfs 内容编码错误，无法确认固定端口；请检查系统 USB 状态。')
    devices.sort()
    if not devices:
        raise DeviceAbsent('未检测到 USB 设备 3068:0009；请检查连接及供电后重试。')
    if len(devices) != 1:
        ports = '、'.join(devices)
        raise RuntimeError(f'检测到多个 USB 设备 3068:0009：{ports}；'
                           '请确认并仅保留指定设备后重试。')
    return devices[0]


def check(port, root=SYSFS_USB):
    """Return a Chinese diagnostic, or None when exactly one device matches."""
    try:
        current = resolve(root)
    except RuntimeError as exc:
        return str(exc)
    if current != port:
        return (f'USB 设备 3068:0009 当前端口为 {current}，配置端口为 {port}，两者不一致；'
                '请确认设备与物理连接，将设备接回配置端口，或经人工确认后更新固定端口配置并重新打包。')
    return None


def main(argv=None):
    args = sys.argv[1:] if argv is None else argv
    if len(args) == 2 and args[0] == '--require-ts-config':
        try:
            from .unified_config import read_config
            _, ts = read_config(args[1] or None, models=(2,))
            if ts is None:
                raise ValueError('未配置 TS5009 节点')
        except (OSError, ValueError, UnicodeError) as exc:
            print('未检测到 FD2，无法启动 TS5009：' + str(exc), file=sys.stderr)
            return 1
        return 0
    if len(args) == 2 and args[0] == '--optional':
        try:
            port = resolve()
            if args[1] != 'auto' and args[1] != port:
                print(f'USB 预检失败：USB 设备 3068:0009 当前端口为 {port}，配置端口为 {args[1]}，两者不一致。', file=sys.stderr)
                return 1
            print(port)
            return 0
        except DeviceAbsent:
            return 3
        except RuntimeError as exc:
            print('USB 预检失败：' + str(exc), file=sys.stderr)
            return 1
    if len(args) != 1 or not args[0]:
        print('USB 预检需要一个固定端口。', file=sys.stderr)
        return 2
    if args[0] in ('auto', '--resolve'):
        try:
            port = resolve()
            if args[0] == '--resolve':
                print(port)
            return 0
        except RuntimeError as exc:
            print('USB 预检失败：' + str(exc), file=sys.stderr)
            return 1
    error = check(args[0])
    if error:
        print('USB 预检失败：' + error, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
