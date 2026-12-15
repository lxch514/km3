#!/usr/bin/env python3
"""KM3 主机侧一键部署：Python 标准库；默认只读，显式 --apply 安装。"""
import argparse
import datetime
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import board_backup_uplink as backup_uplink

from deploy_board_remote import BINS, LIB, RULE, LIMITATIONS, DeployError, digest, elf_check, elf_needed, require, safe_path, token, unpack, validate_device_id, device_id_from_serial

REPO = Path(__file__).resolve().parent.parent
REMOTE = Path(__file__).with_name('deploy_board_remote.py')
SOURCE_ROOTS = ('device', 'common', 'tools/hwtui', 'tools/pmp4010_cpp_test')
TOOL_SOURCES = ('tools/deploy_board.sh', 'tools/deploy_board.py', 'tools/deploy_board_remote.py',
                'tools/provision_board.py', 'tools/provision_board_remote.py', 'tools/provision_user_key.py',
                'tools/board_backup_uplink.py')


def execute(argv, **kwargs):
    result = subprocess.run([str(a) for a in argv], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            timeout=kwargs.pop('timeout', 1200), **kwargs)
    require(result.returncode == 0, '命令失败 rc={}：{}\n{}'.format(
        result.returncode, shlex.join([str(a) for a in argv]), result.stderr.decode(errors='replace')[-6000:]))
    return result


def source_identity(repo=REPO):
    entries = {}
    for relative in SOURCE_ROOTS:
        for path in sorted((repo / relative).rglob('*')):
            # 只遍历明确源码根；禁止从仓库根递归、跟随链接或收集证据和日志。
            if path.is_file() and not path.is_symlink() and not any(
                part in ('__pycache__', '.git') or part.startswith('build') for part in path.relative_to(repo).parts
            ) and path.suffix in ('.cpp', '.cc', '.hpp', '.h', '.c', '.cmake', '.txt', '.json', '.py', '.proto', '.service', '.rules'):
                entries[path.relative_to(repo).as_posix()] = digest(path.read_bytes())
    for name in TOOL_SOURCES:
        entries[name] = digest((repo / name).read_bytes())
    head = execute(['git', '-C', repo, 'rev-parse', 'HEAD']).stdout.decode().strip()
    status = execute(['git', '-C', repo, 'status', '--porcelain', '--untracked-files=normal', '--',
                      *SOURCE_ROOTS, *TOOL_SOURCES]).stdout.decode()
    return {'git_head': head, 'dirty': bool(status.strip()), 'dirty_scope': list(SOURCE_ROOTS) + list(TOOL_SOURCES),
            'source_sha256': digest(json.dumps(entries, sort_keys=True).encode()), 'files': entries}


def build(build_dir, evidence, with_manual=False):
    build_dir.mkdir(parents=True, exist_ok=True)
    commands = [
        ['cmake', '-S', str(REPO / 'device'), '-B', str(build_dir),
         '-DCMAKE_TOOLCHAIN_FILE=' + str(REPO / 'device/cmake/aarch64-linux-gnu.cmake'),
         '-DCMAKE_BUILD_TYPE=Release', '-DKM3_SANITIZER=none', '-DKM3_BUILD_TESTS=OFF', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON'],
        ['cmake', '--build', str(build_dir), '--target', *BINS, 'pmp4010_velocity', '--parallel', '2'],
    ]
    manual_dir = build_dir / 'pmp4010-manual'
    if with_manual:
        commands.extend([
            ['cmake', '-S', str(REPO / 'tools/pmp4010_cpp_test'), '-B', str(manual_dir),
             '-DCMAKE_TOOLCHAIN_FILE=' + str(REPO / 'device/cmake/aarch64-linux-gnu.cmake'),
             '-DCMAKE_BUILD_TYPE=Release', '-DPMP4010_SANITIZER=none', '-DBUILD_TESTING=OFF'],
            ['cmake', '--build', str(manual_dir), '--parallel', '2'],
        ])
    for index, argv in enumerate(commands):
        print('[构建 {}/{}] {}'.format(index + 1, len(commands), shlex.join(argv)), flush=True)
        if index == 1:
            generated = (build_dir / 'CMakeCache.txt').read_text() + (build_dir / 'compile_commands.json').read_text()
            require(not re.search(r'KM3_ALLOW_UNVERIFIED_OD|PMP4010_OD_VERIFIED|fsanitize', generated),
                    '构建参数含 OD 绕过宏或 sanitizer；请使用新的 --build-dir')
        try:
            result = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=1800)
        except subprocess.TimeoutExpired as exc:
            log = evidence / ('build-{}.log'.format(index + 1))
            log.write_bytes(exc.stdout or b'')
            log.chmod(0o600)
            raise DeployError('构建超时；已保留输出：' + str(log)) from exc
        (evidence / ('build-{}.log'.format(index + 1))).write_bytes(result.stdout)
        (evidence / ('build-{}.log'.format(index + 1))).chmod(0o600)
        require(result.returncode == 0, '交叉构建失败 rc={}；请查看 {}'.format(result.returncode, evidence))
    cache = (build_dir / 'CMakeCache.txt').read_text()
    require(re.search(r'^KM3_SANITIZER:[^=]+=none$', cache, re.M), '构建缓存不是 sanitizer=none')
    require(not re.search(r'KM3_ALLOW_UNVERIFIED_OD|PMP4010_OD_VERIFIED|fsanitize', cache),
            '构建缓存含 OD 绕过宏或 sanitizer 参数；请使用新的 --build-dir')
    return manual_dir if with_manual else None


def package(build_dir, version, source, output, manual_dir=None, repo=REPO):
    files = {}

    def add(name, path, mode=0o644, elf=False):
        require(path.is_file(), '缺少必要产物/源码：' + str(path))
        data = path.read_bytes()
        if elf:
            elf_check(data, name)
        require(name not in files, '重复包路径：' + name)
        files[name] = (data, mode)

    for name in BINS:
        add(name, build_dir / name, 0o755, True)
    # CMake 的 SONAME 链只接受同构建目录内的真实文件；打包为常规文件，杜绝远端链接逃逸。
    lib = build_dir / 'libpmp4010_velocity.so'
    require(lib.exists() and lib.resolve().is_relative_to(build_dir.resolve()), '速度共享库缺失或链接逃出构建目录')
    data = lib.read_bytes()
    elf_check(data, LIB)
    files[LIB] = (data, 0o644)
    for alias in ('libpmp4010_velocity.so.1', 'libpmp4010_velocity.so.1.0.0'):
        path = build_dir / alias
        require(path.exists() and path.resolve() == lib.resolve() and path.read_bytes() == data,
                '速度库 SONAME 链缺失/不同版本：' + alias)
        files['hwtools/drivers/pmp4010/' + alias] = (data, 0o644)
    for path in sorted((repo / 'tools/hwtui').glob('*.py')):
        if not path.name.startswith(('test_', 'verify_')):
            add('hwtools/hwtui/' + path.name, path)
    for driver in sorted((repo / 'device/drivers').iterdir()):
        if not driver.is_dir() or driver.name.startswith('_') or not (driver / 'tools').is_dir():
            continue
        for path in sorted((driver / 'tools').glob('*.py')):
            if not path.name.startswith(('_test', 'test_', 'verify_')):
                add('hwtools/drivers/' + driver.name + '/' + path.name, path)
        if (driver / 'driver/od.json').is_file():
            add('hwtools/drivers/' + driver.name + '/od.json', driver / 'driver/od.json')
    if manual_dir:
        add('hwtools/pmp4010_manual_test', manual_dir / 'pmp4010_manual_test', 0o755, True)
    add('device.json', repo / 'device/config/device.json')
    add(RULE, repo / 'device/deploy' / RULE)
    add('setup_can.py', repo / 'device/deploy/setup_can.py')
    add('launch_process.py', repo / 'device/deploy/launch_process.py')
    for path in sorted((repo / 'device/deploy/systemd').glob('*.service')):
        add('units/' + path.name, path)
    cache_path = build_dir / 'CMakeCache.txt'
    require(cache_path.is_file(), '缺 CMakeCache 构建证据')
    cache = cache_path.read_text()
    manifest = {'schema': 1, 'version': token(version), 'source': source, 'sanitizer': 'none',
                'built_at_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
                'capabilities': {'production_pmp4010_driver': False, 'rt_motion_integration': False,
                                 'core_video_skeleton': False, 'software_mock_framework': True, 'physical_actuators_verified': False, 'manual_cpp_tool': bool(manual_dir),
                                 'cmake_cache_sha256': digest(cache.encode()),
                                 'elf_dt_needed': {name: elf_needed(data) for name, (data, mode) in files.items()
                                                   if data.startswith(b'\x7fELF')},
                                 'optional_dependency_cache': [line for line in cache.splitlines() if
                                     re.match(r'(Protobuf|ZeroMQ|spdlog|fmt|SQLite3|OPENSSL|KM3_ENABLE_PROTO)[^=]*=', line)]},
                'limitations': LIMITATIONS,
                'files': {name: {'sha256': digest(data), 'size': len(data), 'mode': mode}
                          for name, (data, mode) in sorted(files.items())}}
    files['manifest.json'] = (json.dumps(manifest, ensure_ascii=False, indent=2).encode(), 0o644)
    with tarfile.open(output, 'w:gz') as archive:
        for name, (data, mode) in sorted(files.items()):
            item = tarfile.TarInfo(name)
            item.size, item.mode = len(data), mode
            archive.addfile(item, io.BytesIO(data))
    output.chmod(0o600)
    blob = output.read_bytes()
    unpack(blob, digest(blob))
    return manifest, blob


class SSH:
    def __init__(self, args):
        require(bool(re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_.:-]{0,252}', args.host)), 'SSH 主机格式非法，不能包含选项或 shell 字符')
        require(bool(re.fullmatch(r'[A-Za-z_][A-Za-z0-9_-]{0,63}', args.user)), 'SSH 用户格式非法')
        require(1 <= args.port <= 65535, 'SSH 端口必须为 1..65535')
        self.base = ['ssh', '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=8', '-o', 'ConnectionAttempts=1',
                     '-o', 'ServerAliveInterval=15', '-o', 'ServerAliveCountMax=2',
                     '-o', 'StrictHostKeyChecking=accept-new', '-p', str(args.port),
                     args.user + '@' + args.host]
        self.records = []

    def call(self, args, blob=b''):
        argv = self.base + [shlex.join(['python3', '-c', backup_uplink.remote_source(REMOTE), *args])]
        try:
            result = subprocess.run(argv, input=blob, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=600)
        except subprocess.TimeoutExpired as exc:
            self.records.append({'action': 'apply' if '--apply' in args else 'check', 'exit_code': 124,
                                 'stdout': (exc.stdout or b'').decode(errors='replace'),
                                 'stderr': (exc.stderr or b'').decode(errors='replace'), 'error': 'SSH 等待超时'})
            raise DeployError('SSH 等待超时；请查看 receipt，核对板端 journal 后再重试，不要猜测安装结果') from exc
        record = {'action': 'apply' if '--apply' in args else 'check', 'exit_code': result.returncode,
                  'stdout': result.stdout.decode(errors='replace'), 'stderr': result.stderr.decode(errors='replace')}
        self.records.append(record)
        try:
            data = json.loads(record['stdout'])
        except ValueError:
            raise DeployError('SSH/板端 Python 未返回有效 JSON，rc={}：{}'.format(result.returncode, record['stderr'][-4000:]))
        record['response'] = data
        if result.returncode != 0 or 'error' in data:
            error = data.get('error', record['stderr'][-4000:])
            try:
                detail = json.loads(error)
            except (TypeError, ValueError):
                detail = None
            if isinstance(detail, dict):
                failed = next((item for item in reversed(detail.get('command_results', []))
                               if item.get('exit_code') != 0), None)
                message = '板端执行失败 rc={}；阶段：{}；错误：{}'.format(
                    result.returncode, detail.get('phase', '未知'), detail.get('error', '未知'))
                if failed:
                    message += '\n失败命令：{}\nrc={}\nstdout：{}\nstderr：{}'.format(
                        shlex.join(failed['argv']), failed['exit_code'], failed.get('stdout', ''), failed.get('stderr', ''))
                message += '\n恢复结果：{}；清理错误：{}'.format(detail.get('rollback', '未知'), detail.get('cleanup_errors', []))
            else:
                message = '板端执行失败 rc={}：{}'.format(result.returncode, error)
            raise DeployError(message)
        return data


def parser():
    result = argparse.ArgumentParser(description='KM3 设备一键部署：默认只读检查和计划，显式 --apply 才安装。',
                                     epilog='默认安装不启动服务；显式 --activate 才启用并启动（CAN 仅配置接口、不发帧）。失败后查看本地 receipt.json；修正提示问题后用新版本重试。')
    result.add_argument('--host', default='192.168.0.246', help='SSH 地址/配置别名（默认 192.168.0.246）')
    result.add_argument('--user', default='root', help='维护 SSH 用户（默认 root；业务文件归 km3）')
    result.add_argument('--port', type=int, default=22, help='SSH 端口（默认 22）')
    action = result.add_mutually_exclusive_group()
    action.add_argument('--check', '--dry-run', action='store_true', help='只读检查和部署计划（默认）')
    action.add_argument('--apply', action='store_true', help='交叉重建当前源码，校验并安装；单独使用不启动服务')
    result.add_argument('--build-dir', type=Path, default=REPO / 'build-board-deploy-arm64', help='交叉构建输出目录，每次 apply 都重新配置和构建')
    result.add_argument('--version', help='新版本名；默认 UTC 时间+git HEAD；禁止覆盖同名版本')
    result.add_argument('--device-id', default='', help='首次设备 ID；省略时由实测 serial 派生，升级保留现值')
    result.add_argument('--data-source', default='/mnt/ssd', help='已挂载可写数据盘根（默认 /mnt/ssd），创建 km3-data bind 到 /data')
    result.add_argument('--activate', action='store_true', help='显式停止/替换单元/启用启动四服务；失败恢复原服务状态，要求已完成字段置备')
    result.add_argument('--preserve-can-state', action='store_true', help='M7升级：要求CAN DOWN/TX0且CAN服务active/exited；不改动CAN单元，失败回滚保守保持旧RT停止')
    result.add_argument('--initialize-security-state', action='store_true', help='仅首次置备：允许缺失replay初始化；历史command_seq高水位永久丢失，旧签名命令可能重受理，要求--activate')
    result.add_argument('--with-manual-tool', action='store_true', help='同时重建并打包独立 C++ PMP4010 手动工具')
    result.add_argument('--backup-uplink-site', type=Path, help='外部持久备份上行站点JSON；只核对并保留既有配置及活动连接，不做网络变更')
    return result


def main(argv=None, ssh_class=SSH):
    args = parser().parse_args(argv)
    evidence = None
    ssh = None
    receipt = {'exit_code': 1, 'events': [], 'limitations': LIMITATIONS}
    try:
        require(not args.initialize_security_state or args.activate, '--initialize-security-state要求--activate')
        if args.initialize_security_state:
            receipt['security_state_initialization_risk'] = '历史command_seq高水位永久丢失，旧签名命令可能重新被受理；回滚不得恢复或删除replay/latch/trust'
            print('风险：' + receipt['security_state_initialization_risk'], flush=True)
        safe_path(args.data_source)
        if args.version:
            token(args.version)
        if args.device_id:
            validate_device_id(args.device_id)
        site = backup_uplink.load(args.backup_uplink_site) if args.backup_uplink_site else None
        backup_flags = ['--backup-uplink-site-json', json.dumps(site, sort_keys=True)] if site else []
        # 无参数始终只读；不以 TTY 自动升级写权限，适用于交互与流水线。
        ssh = ssh_class(args)
        evidence = Path(tempfile.mkdtemp(prefix='km3-board-deploy-'))
        receipt.update({'target': '{}@{}:{}'.format(args.user, args.host, args.port),
                        'action': 'apply' if args.apply else 'check', 'started_at': time.time()})
        print('[1/4] 只读检查 {}@{}:{} …'.format(args.user, args.host, args.port), flush=True)
        check_args = ['--data-source', args.data_source] + (['--activate'] if args.activate else []) + (['--preserve-can-state'] if args.preserve_can_state else [])
        status = ssh.call(check_args + backup_flags)
        receipt['preflight'] = status
        print('架构：{}；serial：{}；安装：{}'.format(status['architecture'], status['serial'], status['installation']))
        if status['installation'] == '首次安装':
            print('设备 ID：' + (args.device_id or device_id_from_serial(status['serial'])))
        else:
            print('设备 ID：保留现有配置中的值')
        for unit, detail in status['services'].items():
            state = '未安装' if detail.get('LoadState') == 'not-found' else detail.get('LoadState', '未知')
            print('  {}：{} / {} / {}'.format(unit, state, detail.get('ActiveState', '未知'), detail.get('UnitFileState') or '无启用状态'))
        print('数据计划：' + json.dumps(status.get('storage_plan', {}), ensure_ascii=False))
        if status.get('data_disk'):
            print('磁盘可用：{:.1f} GiB；UUID：{}'.format(status['data_disk']['free_bytes'] / 1024 ** 3, status['data_disk']['uuid']))
        print('构建计划：当前源码 → {}；Release，sanitizer=none；三个正式服务 + 速度库 + Python 维护工具（无 fixture）'.format(args.build_dir))
        for limit in LIMITATIONS:
            print('功能边界：' + limit)
        for blocker in status['blockers']:
            print('阻止安装：' + blocker)
        if not args.apply:
            apply_cmd = [str(REPO / 'tools/deploy_board.sh'), '--host', args.host, '--user', args.user,
                         '--port', str(args.port), '--data-source', args.data_source, '--build-dir', str(args.build_dir), '--apply']
            for flag, value in (('--version', args.version), ('--device-id', args.device_id)):
                if value:
                    apply_cmd.extend([flag, value])
            if args.activate:
                apply_cmd.append('--activate')
            if args.preserve_can_state:
                apply_cmd.append('--preserve-can-state')
            if args.initialize_security_state:
                apply_cmd.append('--initialize-security-state')
            if args.with_manual_tool:
                apply_cmd.append('--with-manual-tool')
            if args.backup_uplink_site:
                apply_cmd.extend(['--backup-uplink-site', str(args.backup_uplink_site)])
            print('只读检查结束；未构建、未上传或写入设备。安装命令：' + shlex.join(apply_cmd))
            receipt['exit_code'] = 0 if status['ready'] else 2
            return receipt['exit_code']
        require(status['ready'], '预检未就绪，请按“阻止安装”提示处理后重试')
        source = source_identity()
        version = args.version or (datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S%fZ-') + source['git_head'][:8])
        require(not any(part in ('harness', 'driver-dashboard') for part in args.build_dir.parts),
                '构建目录不能指向受保护目录')
        build_dir = args.build_dir.expanduser().resolve()
        require(build_dir != REPO and not build_dir.is_relative_to(REPO / 'device') and
                not build_dir.is_relative_to(REPO / 'common') and
                not build_dir.is_relative_to(REPO / 'tools') and
                not build_dir.is_relative_to(REPO / 'harness'), '构建输出目录不能位于源码/工具/受保护目录内')
        print('[2/4] 重建当前源码 …', flush=True)
        manual = build(build_dir, evidence, args.with_manual_tool)
        require(source == source_identity(), '构建过程中源码发生变化，停止打包；请稳定源码后重试')
        print('[3/4] 打包并校验 SHA256、AArch64、共享库链 …', flush=True)
        manifest, blob = package(build_dir, version, source, evidence / 'package.tar.gz', manual)
        require(source == source_identity(), '打包过程中源码变化，请重试')
        receipt.update({'manifest': manifest, 'package_sha256': digest(blob)})
        print('[4/4] 上传新版本 {}，板端校验、安装并原子切换 …'.format(version), flush=True)
        result = ssh.call(['--data-source', args.data_source, '--apply', '--package-sha256', digest(blob),
                           '--device-id', args.device_id, '--expected-serial', status['serial'],
                           '--expected-boot-id', status['boot_id']] + (['--activate'] if args.activate else []) + (['--preserve-can-state'] if args.preserve_can_state else []) + (['--initialize-security-state'] if args.initialize_security_state else []) + backup_flags, blob)
        receipt['remote_receipt'] = result
        receipt['exit_code'] = 0
        print('安装完成：{}；启动状态详见远端 receipt。'.format(version))
        print('之前版本：{}；如需回退，停机后按部署文档的离线链接回退步骤操作。'.format(result.get('previous') or '无'))
        return 0
    except (DeployError, OSError, subprocess.SubprocessError, ValueError, KeyError) as exc:
        receipt['error'] = str(exc)
        print('部署失败：{}\n下一步：查看证据中的失败阶段，核对回滚状态/PID/hash后再处理；partial时保持停止，不自动重试。'.format(exc), file=sys.stderr)
        return 1
    finally:
        if evidence:
            receipt['ssh'] = ssh.records if ssh else []
            receipt['finished_at'] = time.time()
            (evidence / 'receipt.json').write_text(json.dumps(receipt, ensure_ascii=False, indent=2) + '\n')
            (evidence / 'receipt.json').chmod(0o600)
            print('本地证据：' + str(evidence / 'receipt.json'), flush=True)


if __name__ == '__main__':
    sys.exit(main())
