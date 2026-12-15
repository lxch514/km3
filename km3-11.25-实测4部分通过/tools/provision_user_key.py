#!/usr/bin/env python3
"""只经 SSH 增补人工核对的 G30 P-256 SPKI 公钥；默认只读。"""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
import sys
from deploy_board import SSH

REMOTE = r'''
import base64,fcntl,hashlib,json,os,pwd,stat,sys,time
from pathlib import Path
request=json.load(sys.stdin)
p=Path(request['path'])
if not p.is_absolute() or str(p)!=os.path.normpath(p):raise ValueError('授权路径非法')
if os.geteuid()!=0:raise ValueError('要求root SSH')
for x in [*reversed(p.parents),p]:
 if not x.exists() and not x.is_symlink():continue
 s=x.lstat()
 if stat.S_ISLNK(s.st_mode) or s.st_uid!=0 or s.st_mode & 0o022:raise ValueError('信任路径不是root控制')
key=request['entry'];raw=base64.b64decode(key['spki_der_base64'],validate=True)
if hashlib.sha256(raw).hexdigest()!=key['key_id']:raise ValueError('公钥摘要不匹配')
old=p.read_bytes() if p.exists() else b'{"version":1,"keys":[]}'
value=json.loads(old)
if set(value)!= {'version','keys'} or value['version']!=1 or not isinstance(value['keys'],list):raise ValueError('原信任表格式非法')
if p.exists():
 s=p.stat()
 if s.st_nlink!=1 or stat.S_IMODE(s.st_mode)!=0o640 or s.st_gid!=pwd.getpwnam('km3').pw_gid:raise ValueError('原信任表权限必须0640 root:km3')
ids=[v['key_id'] for v in value['keys']]
if len(ids)!=len(set(ids)):raise ValueError('原信任表重复key_id')
if key['key_id'] in ids and next(v for v in value['keys'] if v['key_id']==key['key_id'])!=key:raise ValueError('既有key_id冲突')
changed=key['key_id'] not in ids
if changed:value['keys'].append(key)
new=(json.dumps(value,indent=2)+'\n').encode()
r={'key_id':key['key_id'],'public_sha256':hashlib.sha256(raw).hexdigest(),'before_sha256':hashlib.sha256(old).hexdigest(),'after_sha256':hashlib.sha256(new).hexdigest(),'changed':changed,'apply':request['apply']}
if request['apply']:
 if request['confirm']!=key['key_id']:raise ValueError('必须逐字匹配人工核对指纹')
 if request['expected_before']!=r['before_sha256']:raise ValueError('信任表已变化，重新dry-run')
 if changed:
  # 只备份公钥信任表，不读取设备私钥。
  with (p.parent/'.authorized-users.lock').open('a') as lock:
   fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
   if (p.read_bytes() if p.exists() else b'{"version":1,"keys":[]}')!=old:raise ValueError('信任表并发变化')
   backup=p.with_name(p.name+'.before-'+str(time.time_ns()))
   if p.exists():
    with backup.open('xb') as out:out.write(old)
    backup.chmod(0o600)
    r['backup']=str(backup)
   temp=p.with_name(p.name+'.new-'+str(time.time_ns()))
   with temp.open('xb') as out:out.write(new);out.flush();os.fsync(out.fileno())
   temp.chmod(0o640);os.chown(temp,0,pwd.getpwnam('km3').pw_gid);os.replace(temp,p)
r['reload_required']='人工授权后重启km3-core以加载信任表；本工具不重启服务'
print(json.dumps(r,indent=2))
'''


def public_entry(path):
    raw = path.read_bytes()
    result = subprocess.run(['openssl', 'pkey', '-pubin', '-inform', 'DER', '-text', '-noout'],
                            input=raw, capture_output=True)
    if result.returncode or b'ASN1 OID: prime256v1' not in result.stdout:
        raise ValueError('要求 P-256 SPKI DER 公钥')
    canonical = subprocess.run(['openssl', 'pkey', '-pubin', '-inform', 'DER', '-outform', 'DER'],
                               input=raw, capture_output=True, check=True).stdout
    if canonical != raw:
        raise ValueError('要求规范 SPKI DER，无额外尾部数据')
    return {'key_id': hashlib.sha256(raw).hexdigest(), 'spki_der_base64': base64.b64encode(raw).decode()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', required=True, help='explicit board SSH address; no site default')
    parser.add_argument('--user', default='root')
    parser.add_argument('--port', type=int, default=22)
    parser.add_argument('--public-key', type=Path, required=True, help='G30 导出的公开 SPKI DER；不接受私钥')
    parser.add_argument('--authorized-file', default='/etc/km3/authorized_users.json')
    parser.add_argument('--apply', action='store_true')
    parser.add_argument('--confirm-fingerprint', default='', help='用户人工核对后提供的完整小写 SHA256 key_id')
    parser.add_argument('--expected-before-sha256', default='')
    args = parser.parse_args()
    entry = public_entry(args.public_key)
    print(json.dumps({'key_id': entry['key_id'], 'public_sha256': entry['key_id']}), file=sys.stderr)
    if args.apply and args.confirm_fingerprint != entry['key_id']:
        raise ValueError('apply 要求与用户确认指纹完全匹配的 --confirm-fingerprint')
    request = {'entry': entry, 'path': args.authorized_file, 'apply': args.apply,
               'confirm': args.confirm_fingerprint, 'expected_before': args.expected_before_sha256}
    result = subprocess.run(SSH(args).base + [shlex.join(['python3', '-c', REMOTE])],
                            input=json.dumps(request).encode(), capture_output=True, timeout=30)
    sys.stdout.buffer.write(result.stdout);sys.stderr.buffer.write(result.stderr)
    return result.returncode


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        print(str(error), file=sys.stderr);sys.exit(1)
