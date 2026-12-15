#!/usr/bin/env python3
"""Exact KM3 API vhost transaction. Only after reviewed explicit --apply."""
import argparse
import importlib.util
import json
import os
import re
from pathlib import Path
import secrets
import shutil
import socket
import struct
import ssl
import sys
import time

spec = importlib.util.spec_from_file_location('server_remote',Path(__file__).with_name('server_deploy_remote.py'))
remote = importlib.util.module_from_spec(spec);spec.loader.exec_module(remote)
DOMAIN = None
CERTROOT = None
WEBROOT = None
INCLUDE = '    include /certs/km3-server-ingress/api.conf;\n'
FRAGMENT = Path('/root/rtmp/certs/km3-server-ingress/api.conf')


def configure_site(value):
    global DOMAIN, CERTROOT, WEBROOT
    site = remote.configure_site(value)
    DOMAIN = site['api_domain']
    CERTROOT = Path('/root/rtmp/certs') / DOMAIN
    WEBROOT = Path('/root/rtmp/well-known') / DOMAIN
    return site


def authoritative_a(ns):
    site = remote.require_site()
    token = secrets.randbits(16)
    question = b''.join(bytes([len(part)])+part.encode() for part in DOMAIN.split('.'))+b'\0'+struct.pack('!HH',1,1)
    query = struct.pack('!HHHHHH',token,0,1,0,0,0)+question
    with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as sock:
        sock.settimeout(10);sock.sendto(query,(socket.gethostbyname(ns),53));data,_ = sock.recvfrom(4096)
    ident,flags,questions,answers,_,_ = struct.unpack('!HHHHHH',data[:12])
    if ident != token or flags & 15 or not flags & 0x0400: raise RuntimeError('STOP: authoritative DNS invalid '+ns)
    def name_end(offset):
        while data[offset]:
            if data[offset]&0xc0 == 0xc0: return offset+2
            offset += 1+data[offset]
        return offset+1
    offset = 12
    for _ in range(questions): offset=name_end(offset)+4
    result=[]
    for _ in range(answers):
        offset=name_end(offset)
        kind,cls,ttl,length=struct.unpack('!HHIH',data[offset:offset+10]);offset+=10
        if kind==1 and cls==1 and length==4: result.append(socket.inet_ntoa(data[offset:offset+4]))
        offset+=length
    if result != [site['expected_public_ipv4']]: raise RuntimeError('STOP: authoritative A mismatch '+ns)
    print(json.dumps({'authoritative':ns,'A':result}),flush=True)


def vhost(address,port,https=False):
    remote.require_site()
    text = f'''server {{
    listen 80;
    server_name {DOMAIN};
    location ^~ /.well-known/acme-challenge/ {{
        root /well-known/{DOMAIN};
        default_type text/plain;
        try_files $uri =404;
    }}
    location / {{ {'return 308 https://'+DOMAIN+'$request_uri;' if https else 'return 404;'} }}
}}
'''
    if https:
        text += f'''server {{
    listen 443 ssl;
    server_name {DOMAIN};
    ssl_protocols TLSv1.3;
    ssl_certificate /certs/{DOMAIN}/current/fullchain.pem;
    ssl_certificate_key /certs/{DOMAIN}/current/privkey.pem;
    # Do not serve API content over older TLS, including shared-context handshakes.
    if ($ssl_protocol != TLSv1.3) {{ return 426; }}
    client_max_body_size 1m;
    location /api/v1/ {{
        proxy_pass http://{address}:{port};
        proxy_http_version 1.1;
        proxy_set_header Upgrade $http_upgrade;
        proxy_set_header Connection $connection_upgrade;
        proxy_set_header Host $host;
        proxy_set_header X-Real-IP $remote_addr;
        proxy_set_header X-Forwarded-For $remote_addr;
        proxy_set_header X-Forwarded-Proto https;
        proxy_read_timeout 3600s;
        proxy_send_timeout 3600s;
        proxy_buffering off;
    }}
    location = /readyz {{ proxy_pass http://{address}:{port}/readyz; }}
    location / {{ return 404; }}
}}
'''
    return text


def inode_write(path, content):
    inode=path.stat().st_ino
    with path.open('r+b') as out:
        out.seek(0);out.write(content);out.truncate();out.flush();os.fsync(out.fileno())
    if path.stat().st_ino != inode: raise RuntimeError('nginx inode changed')


def api_request(path, protocol):
    context=ssl.create_default_context()
    context.minimum_version=protocol;context.maximum_version=protocol
    with socket.create_connection(('127.0.0.1',443),timeout=10) as raw:
        with context.wrap_socket(raw,server_hostname=DOMAIN) as stream:
            certificate=stream.getpeercert()
            if certificate.get('subjectAltName') != (('DNS',DOMAIN),):
                raise RuntimeError('API SAN must contain only the exact API domain')
            stream.sendall(('GET '+path+' HTTP/1.1\r\nHost: '+DOMAIN+'\r\nConnection: close\r\n\r\n').encode())
            data=b''
            while b'\r\n\r\n' not in data:
                part=stream.recv(4096)
                if not part: break
                data+=part
            return {'path':path,'tls':stream.version(),'status':int(data.split(b' ',2)[1]),'certificate_san':certificate['subjectAltName']}


def api_gate():
    deadline=time.monotonic()+15
    for path in ['/api/v1/healthz','/api/v1/readyz','/readyz']:
        while True:
            try:
                result=api_request(path,ssl.TLSVersion.TLSv1_3)
                print(json.dumps({'api_gate':result}),flush=True)
                if result['status']==200: break
            except (OSError,RuntimeError):
                pass
            if time.monotonic()>=deadline: raise RuntimeError('API readiness gate failed')
            remote.memory_gate();time.sleep(0.25)
    try:
        result=api_request('/api/v1/healthz',ssl.TLSVersion.TLSv1_2)
    except ssl.SSLError:
        print(json.dumps({'api_tls12':'handshake rejected'}),flush=True)
    else:
        print(json.dumps({'api_tls12':result}),flush=True)
        if result['status']!=426: raise RuntimeError('TLS1.2 API request was not rejected')


def nginx_transaction(text,stage,*,https=False):
    before=remote.snapshot()
    if FRAGMENT.is_symlink() or FRAGMENT.parent.is_symlink(): raise RuntimeError('unexpected ingress symlink')
    previous=remote.NGINX.read_bytes()
    old_fragment=FRAGMENT.read_bytes() if FRAGMENT.exists() else None
    backup=stage/('ingress-backup-'+str(time.time_ns()));backup.mkdir(mode=0o700)
    (backup/'nginx.conf').write_bytes(previous)
    if old_fragment is not None: (backup/'api.conf').write_bytes(old_fragment)
    (backup/'manifest.json').write_text(json.dumps({'nginx_sha256':remote.sha(remote.NGINX),'nginx_inode':remote.NGINX.stat().st_ino,'fragment_sha256':remote.sha(FRAGMENT) if old_fragment is not None else None,'baseline':before},indent=2))
    activated=False
    try:
        if INCLUDE.encode() not in previous:
            if DOMAIN.encode() in previous: raise RuntimeError('domain already in main nginx config')
            if previous.rstrip().endswith(b'}'):
                position=previous.rfind(b'}')
                inode_write(remote.NGINX,previous[:position]+INCLUDE.encode()+previous[position:])
            else: raise RuntimeError('cannot identify final http closing brace')
        FRAGMENT.parent.mkdir(mode=0o755,exist_ok=True);FRAGMENT.parent.chmod(0o755)
        FRAGMENT.write_text(text);FRAGMENT.chmod(0o644)
        remote.run(['docker','exec','rtmp-server','nginx','-t'])
        activated=True
        remote.run(['docker','exec','rtmp-server','nginx','-s','reload'])
        if https: api_gate()
        remote.memory_gate();remote.compare(before,remote.snapshot())
    except Exception:
        remote.RESOURCE_CHECKS=False
        inode_write(remote.NGINX,previous)
        if old_fragment is None:
            if FRAGMENT.exists(): FRAGMENT.unlink()
        else: FRAGMENT.write_bytes(old_fragment)
        remote.run(['docker','exec','rtmp-server','nginx','-t'])
        if activated: remote.run(['docker','exec','rtmp-server','nginx','-s','reload'])
        raise
    print(json.dumps({'nginx_sha256':remote.sha(remote.NGINX),'nginx_inode':remote.NGINX.stat().st_ino,'fragment_sha256':remote.sha(FRAGMENT),'backup':str(backup)}),flush=True)


def acme_module(library):
    spec = importlib.util.spec_from_file_location('reviewed_acme',library)
    module = importlib.util.module_from_spec(spec);spec.loader.exec_module(module)
    module.DOMAIN=DOMAIN;module.STATE=Path('/var/lib/km3-server/acme')
    module.WEBROOT=WEBROOT;module.CERTROOT=CERTROOT;module.CONFIG=Path('/etc/km3-server/acme.conf')
    return module


def docker_object_absent(result,name):
    if result.returncode!=1:return False
    return re.search(r'\bno such (?:object|container):?\s+/?'+re.escape(name.lower())+r'(?:\s|$)',result.stderr.lower()) is not None


def cleanup_acme_container(name,token,cidfile):
    inspected=remote.run(['docker','inspect','--format','{"Id":{{json .Id}},"Name":{{json .Name}},"Labels":{{json .Config.Labels}}}',name],check=False)
    if inspected.returncode:
        if docker_object_absent(inspected,name):return
        raise RuntimeError('cannot verify temporary ACME container cleanup')
    state=json.loads(inspected.stdout)
    if state['Name']!='/'+name or state.get('Labels',{}).get('km3.server.acme.run')!=token:
        raise RuntimeError('temporary ACME ownership mismatch; refuse cleanup')
    if cidfile.exists() and cidfile.read_text().strip()!=state['Id']:
        raise RuntimeError('temporary ACME CID mismatch; refuse cleanup')
    remote.run(['docker','rm','--force',state['Id']])
    print(json.dumps({'own_acme_container_removed':state['Id'],'run_token':token}),flush=True)


def run_acme_command(acme,arguments,data,stage):
    if arguments[:2]!=[acme.DOCKER,'run']:
        return remote.run(arguments,data=data,text=False,private=True,timeout=600).stdout
    token=secrets.token_hex(16)
    name='km3-server-acme-'+token
    cidfile=stage/('acme-'+token+'.cid')
    if cidfile.exists():raise RuntimeError('temporary ACME CID file already exists')
    existing=remote.run(['docker','inspect','--format','{{.Id}}',name],check=False)
    if existing.returncode==0:raise RuntimeError('temporary ACME name already exists')
    if not docker_object_absent(existing,name):raise RuntimeError('temporary ACME absence not established')
    command=[*arguments[:2],'--name',name,'--label','km3.server.acme.run='+token,'--cidfile',str(cidfile),*arguments[2:]]
    try:
        return remote.run(command,data=data,text=False,private=True,timeout=600).stdout
    finally:
        # Killing Docker CLI does not establish daemon-managed container termination.
        guarded=remote.RESOURCE_CHECKS;remote.RESOURCE_CHECKS=False
        try:cleanup_acme_container(name,token,cidfile)
        finally:remote.RESOURCE_CHECKS=guarded


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('operation',choices=['http','issue','https','renew'])
    parser.add_argument('--apply',action='store_true')
    parser.add_argument('--site',type=Path,required=True,help='external public maintenance site JSON')
    parser.add_argument('--stage',type=Path,required=True)
    parser.add_argument('--listen',required=True)
    parser.add_argument('--port',type=int,required=True)
    parser.add_argument('--acme-library',type=Path)
    args=parser.parse_args()
    configure_site(json.loads(args.site.read_text()))
    # Validate rendering parameters before root actions.
    import ipaddress
    if not ipaddress.ip_address(args.listen).is_private or not 1024 <= args.port <=65535: parser.error('invalid backend endpoint')
    if not args.apply:
        print(vhost(args.listen,args.port,args.operation=='https'));print('DRY RUN: no writes or reload');return
    if os.geteuid()!=0: raise RuntimeError('root required')
    os.umask(0o077);remote.RESOURCE_CHECKS=True;remote.memory_gate()
    if args.operation in ['http','https']:
        nginx_transaction(vhost(args.listen,args.port,args.operation=='https'),args.stage,https=args.operation=='https');return
    before=remote.snapshot()
    for ns in remote.require_site()['authoritative_nameservers']: authoritative_a(ns)
    if not args.acme_library: raise RuntimeError('reviewed ACME library required')
    acme=acme_module(args.acme_library)
    def guarded_acme_run(arguments,data=None):
        try: return run_acme_command(acme,arguments,data,args.stage)
        except Exception: raise acme.DeploymentError('guarded ACME command failed') from None
    acme.run=guarded_acme_run
    config=acme.private_configuration(acme.CONFIG)
    acme.disk_gate();acme.prepare()
    current=CERTROOT/'current'
    previous=os.readlink(current) if current.is_symlink() else None
    try:
        acme.certbot(config,args.operation)
        files=acme.certificate_files();fingerprint=acme.validate_certificate(files)
        changed=acme.publish(files,fingerprint,args.operation=='renew')
        remote.memory_gate();remote.compare(before,remote.snapshot())
    except Exception:
        remote.RESOURCE_CHECKS=False
        if previous is not None:
            acme.switch_link(previous)
            if args.operation=='renew':
                remote.run(['docker','exec','rtmp-server','nginx','-t'])
                remote.run(['docker','exec','rtmp-server','nginx','-s','reload'])
        elif current.is_symlink(): current.unlink()
        # New native services are the only workloads we may stop on the memory gate.
        available=int(__import__('re').search(r'^MemAvailable:\s+(\d+)',Path('/proc/meminfo').read_text(),__import__('re').M)[1])
        if available < 300*1024:
            remote.run(['systemctl','stop','km3-server.service'],check=False)
            remote.run(['systemctl','stop','postgresql@16-main.service'],check=False)
        raise
    print(json.dumps({'certificate_sha256':fingerprint,'changed':changed}),flush=True)

if __name__=='__main__':
    try: main()
    except Exception as error:
        # Third-party command exceptions can contain contact/credentials; never echo details.
        print('INGRESS STOP: reviewed operation failed; inspect private server evidence',file=sys.stderr)
        raise SystemExit(1)
