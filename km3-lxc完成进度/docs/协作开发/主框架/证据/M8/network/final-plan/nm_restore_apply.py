"""Concrete review-only M8 transaction. Not executed on board before root GO.

Run from the protected staged directory with site.json and the two scripts.
The rollback timer intentionally remains waiting after success for independent
SSH acceptance; the parent session cancels it only after that acceptance.
"""
import hashlib,json,os,stat,subprocess,sys,time
from pathlib import Path
from nm_restore_design import PROFILE,RULE,RULE_DIRS,RULE_BASENAME,rule_path,render,require

def orchestrate(io,site,stage,plan,snapshot):
    """IO is injected so every ordered mutation/rollback can be tested offline."""
    unit='km3-m8-network-rollback-'+site['run_id']
    # Recheck every destination together before staging or creating a timer.
    io.validate_destinations(site,plan)
    io.stage_rollback(stage,site,plan,snapshot)
    io.run(['systemd-run','--unit='+unit,'--on-active='+str(site['rollback_seconds'])+'s','--timer-property=AccuracySec=1s','/usr/bin/python3',stage+'/nm_restore_rollback.py',stage])
    timer=io.run(['systemctl','show',unit+'.timer','-p','ActiveState','-p','SubState'])
    require('ActiveState=active' in timer and 'SubState=waiting' in timer,'rollback timer not active/waiting')
    remaining=io.timer_remaining(unit+'.timer')
    require(site['rollback_seconds']-30<=remaining<=site['rollback_seconds']+10,'rollback deadline lacks reviewed margin')
    for path,contents in plan['files'].items():io.write_generated(path,contents,0o600 if path==PROFILE else 0o644)
    io.run(['udevadm','control','--reload-rules'])
    # Simulation may execute builtins; it is deliberately after the live guard.
    props=io.udev_test(snapshot['control_path']+'/net/'+site['iface'])
    require(props.get('ID_MM_CANDIDATE')=='0' and props.get('ID_MM_PORT_IGNORE')=='1','udev rule did not win installed rule ordering')
    # Only this exact profile is loaded; no system-wide connection reload.
    io.run(['nmcli','connection','load',PROFILE])
    io.check_primary(snapshot)
    io.check_safety()
    io.write_driver('/sys/bus/usb/drivers/cdc_ether/unbind',snapshot['control_name'])
    io.wait_net(site['iface'],False,15)
    io.check_at_ports(snapshot)
    io.check_modem(snapshot)
    io.write_driver('/sys/bus/usb/drivers/cdc_ether/bind',snapshot['control_name'])
    io.run(['udevadm','settle','--timeout=15'])
    io.wait_net(site['iface'],True,15)
    io.run(['nmcli','--wait','50','connection','up',plan['profile_uuid'],'ifname',site['iface']])
    io.check_primary(snapshot)
    io.check_at_ports(snapshot)
    io.check_modem(snapshot)
    io.verify_backup(site,plan)
    io.check_safety()
    io.run(['curl','--silent','--show-error','--fail','--noproxy','*','--tlsv1.3','--interface',site['iface'],'--max-time','15','--output','/dev/null','--write-out','%{http_code}\n',site['health_url']],expect_stdout='200')
    return {'apply_rc':0,'rollback_timer':unit+'.timer','timer_intentionally_left_waiting':True,'independent_ssh_acceptance_required':True}

class LiveIO:
    def __init__(self):self.commands=[]
    def run(self,args,expect_stdout=None):
        try:p=subprocess.run(args,text=True,capture_output=True,timeout=65)
        except (subprocess.TimeoutExpired,OSError) as error:
            self.commands.append({'argv':args,'rc':124 if isinstance(error,subprocess.TimeoutExpired) else 127,'stdout':'','stderr':type(error).__name__})
            raise ValueError('command interrupted '+repr(args)+' '+type(error).__name__) from error
        self.commands.append({'argv':args,'rc':p.returncode,'stdout':p.stdout,'stderr':p.stderr})
        require(p.returncode==0,'command failed '+repr(args)+' rc='+str(p.returncode))
        if expect_stdout is not None:require(p.stdout.strip()==expect_stdout,'unexpected command result')
        return p.stdout
    def stage_rollback(self,stage,site,plan,snapshot):
        base=Path(stage);require(base.parent==Path('/data/km3-maintenance'),'invalid staging parent')
        for p in [base,*base.parents]:
            s=p.lstat();require(s.st_uid==0 and not s.st_mode&0o022 and not stat.S_ISLNK(s.st_mode),'unsafe staging path')
        for name in ['nm_restore_rollback.py','nm_restore_apply.py','nm_restore_design.py','site.json']:
            p=base/name;s=p.lstat();require(stat.S_ISREG(s.st_mode) and s.st_nlink==1 and s.st_uid==0 and not s.st_mode&0o022,'unsafe staged implementation')
            fd=os.open(p,os.O_RDONLY|os.O_NOFOLLOW)
            try:os.fsync(fd)
            finally:os.close(fd)
        data={'site':site,'profile_uuid':plan['profile_uuid'],'installed_files':plan['files'],'original_files':{k:'absent' for k in plan['files']},'runtime_policy':plan['rollback_runtime_policy'],**snapshot}
        path=base/'rollback.json';require(not path.exists() and not path.is_symlink(),'rollback manifest already exists')
        fd=os.open(path,os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_NOFOLLOW,0o600)
        with os.fdopen(fd,'w') as out:out.write(json.dumps(data,indent=2)+'\n');out.flush();os.fsync(out.fileno())
        fd=os.open(base,os.O_RDONLY|os.O_DIRECTORY)
        try:os.fsync(fd)
        finally:os.close(fd)
    def timer_remaining(self,unit):
        # busctl retains the raw uint64 microsecond deadline; systemctl's human
        # timespan rendering is not used for the safety decision.
        obj='/org/freedesktop/systemd1/unit/'+''.join(c if c.isalnum() else '_'+format(ord(c),'02x') for c in unit)
        raw=self.run(['busctl','get-property','org.freedesktop.systemd1',obj,'org.freedesktop.systemd1.Timer','NextElapseUSecMonotonic']).split()
        require(len(raw)==2 and raw[0]=='t','invalid timer monotonic property')
        return int(raw[1])/1e6-time.monotonic()
    def write_generated(self,raw,contents,mode):
        require(mode==(0o600 if raw==PROFILE else 0o644),'unexpected generated mode')
        p=validate_generated_path(raw,absent=True,writable=True,path_factory=Path)
        # Defense in depth after the complete transaction preflight. Publication
        # still uses O_EXCL + NOFOLLOW and link-without-replacement.
        tmp=p.with_name(p.name+'.km3-m8-tmp')
        fd=os.open(tmp,os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_NOFOLLOW,mode)
        try:
            with os.fdopen(fd,'w') as out:out.write(contents);out.flush();os.fsync(out.fileno())
            os.link(tmp,p,follow_symlinks=False)
        finally:tmp.unlink(missing_ok=True)
        directory=os.open(p.parent,os.O_RDONLY|os.O_DIRECTORY)
        try:os.fsync(directory)
        finally:os.close(directory)
    def validate_destinations(self,site,plan):
        validate_destinations(site,plan)
    def udev_test(self,path):
        args=['udevadm','test',path]
        p=subprocess.run(args,text=True,capture_output=True,timeout=30)
        # udev test emits environment properties, which can include serial IDs.
        # Never export raw output from this command in the public receipt.
        self.commands.append({'argv':args,'rc':p.returncode,'stdout':'[withheld: fixed property whitelist only]','stderr':'[withheld: test diagnostics]'})
        require(p.returncode==0,'udev property test failed')
        return {k:v for line in p.stdout.splitlines() if '=' in line for k,v in [line.split('=',1)] if k in ['ID_MM_CANDIDATE','ID_MM_PORT_IGNORE']}
    def write_driver(self,raw,value):
        require(raw in ['/sys/bus/usb/drivers/cdc_ether/unbind','/sys/bus/usb/drivers/cdc_ether/bind'],'forbidden driver operation')
        require(repr(value) and ':' in value and '/' not in value,'invalid control interface token')
        Path(raw).write_text(value)
        self.commands.append({'sysfs_write':raw,'value':value,'rc':0})
    def wait_net(self,iface,exists,seconds):
        deadline=time.monotonic()+seconds
        while time.monotonic()<deadline:
            if (Path('/sys/class/net')/iface).exists()==exists:return
            time.sleep(.2)
        raise ValueError('target network enumeration timeout')
    def check_primary(self,snapshot):
        for iface in [snapshot['main_iface'],snapshot['direct_iface']]:
            data=json.loads(self.run(['ip','-j','-4','addr','show','dev',iface]))
            selected=[(a['local'],a['prefixlen']) for d in data for a in d.get('addr_info',[]) if a['scope']=='global']
            require(selected==snapshot['addresses'][iface],'protected address changed '+iface)
        routes=json.loads(self.run(['ip','-j','-4','route','show','default']))
        original=snapshot['primary_default']
        require(any(all(r.get(k)==v for k,v in original.items()) for r in routes),'original primary default changed')
        require(min(r.get('metric',0) for r in routes if r.get('dev')==snapshot['main_iface'])<min([r.get('metric',0) for r in routes if r.get('dev')!=snapshot['main_iface']]+[4294967295]),'main route lost preference')
        require(self.run(['nmcli','-g','GENERAL.CON-UUID','device','show',snapshot['main_iface']]).strip()==snapshot['main_uuid'],'main profile changed')
        ssh=json.loads(self.run(['ip','-j','route','get',snapshot['ssh_peer']]))[0]
        require(all(ssh.get(k)==v for k,v in snapshot['ssh_route'].items()),'SSH return route changed')
    def check_at_ports(self,snapshot):
        for raw,expected in snapshot['at_ports'].items():
            p=Path(raw)
            require(p.exists() and str(p.resolve())==expected,'AT port changed')
            require((p/'driver').resolve()==Path('/sys/bus/usb-serial/drivers/option1'),'AT driver changed')
    def modem_status(self):
        args=['mmcli','-m','0','-J'];p=subprocess.run(args,text=True,capture_output=True,timeout=20)
        require(p.returncode==0,'modem public status unavailable')
        obj=json.loads(p.stdout)['modem'];g=obj['generic']
        selected={k:g.get(k) for k in ['device','primary-port','state','power-state']}
        selected['registration-state']=obj.get('3gpp',{}).get('registration-state')
        self.commands.append({'argv':args,'rc':p.returncode,'selected_public_only':selected})
        return selected
    def check_modem(self,snapshot):require(self.modem_status()==snapshot['modem_status'],'AT modem registration/state changed')
    def check_safety(self):
        cfg=json.loads(Path('/etc/km3/device.json').read_text())
        require(cfg['network'].get('sync_enabled') is False,'SYNC guard changed')
        for name in ['can0','can1']:
            p=Path('/sys/class/net')/name
            require(not int((p/'flags').read_text().strip(),16)&1 and (p/'statistics/tx_packets').read_text().strip()=='0','CAN DOWN/TX0 guard changed')
        text=self.run(['systemctl','show','km3-rt-controller','km3-core','km3-video','km3-can','-p','ActiveState'])
        require(text.splitlines().count('ActiveState=active')==4,'KM3 service state changed')
    def verify_backup(self,site,plan):
        require(self.run(['nmcli','-g','GENERAL.CON-UUID','device','show',site['iface']]).strip()==plan['profile_uuid'],'wrong backup connection')
        data=json.loads(self.run(['ip','-j','-4','addr','show','dev',site['iface']]))
        require(any(d.get('addr_info') for d in data),'backup lacks IPv4')
        routes=json.loads(self.run(['ip','-j','-4','route','show','default']))
        require(any(r.get('dev')==site['iface'] and r.get('metric')==site['route_metric'] and r.get('gateway') for r in routes),'backup default missing/wrong metric')

def validate_generated_path(raw,absent=True,writable=False,path_factory=Path):
    """Only reviewed literal destinations; inspect metadata, never foreign bytes."""
    allowed={PROFILE,*(directory+'/'+RULE_BASENAME for directory in RULE_DIRS)}
    require(type(raw) is str and raw in allowed,'generated path not allowlisted')
    p=path_factory(raw)
    for parent in p.parents:
        st=parent.lstat()
        require(stat.S_ISDIR(st.st_mode) and st.st_uid==0 and st.st_gid==0 and not st.st_mode&0o022,'unsafe generated parent')
    require(p.parent.resolve()==p.parent,'noncanonical generated parent')
    if writable:
        require(not os.statvfs(p.parent).f_flag & os.ST_RDONLY,'read-only generated filesystem')
    for target in [p,path_factory(raw+'.km3-m8-tmp')]:
        if absent:
            require(not target.exists() and not target.is_symlink(),'owned destination/temp already exists')
        elif target.exists() or target.is_symlink():
            st=target.lstat()
            require(stat.S_ISREG(st.st_mode) and st.st_uid==0 and st.st_gid==0 and not st.st_mode&0o022 and st.st_nlink in [1,2],'unsafe owned generated file')
    return p

def validate_destinations(site,plan):
    require(plan==render(site),'plan differs from approved renderer')
    # Both targets, sibling temps and *all* ancestors precede any publication.
    for raw in plan['files']:validate_generated_path(raw,absent=True,writable=True,path_factory=Path)
    if rule_path(site).startswith('/usr/lib/'):
        for directory in ['/etc/udev/rules.d','/run/udev/rules.d','/usr/local/lib/udev/rules.d']:
            shadow=Path(directory+'/'+RULE_BASENAME)
            require(not shadow.exists() and not shadow.is_symlink(),'higher-priority udev rule or mask exists')


def validate_unconfigured_ipv4(raw,iface):
    """Accept iproute2's [] only after caller verified target sysfs and rc=0.

    A per-device -4 query can return either [] or one device with addr_info=[].
    Reject every other shape and every address; an unknown result is not empty.
    """
    devices=json.loads(raw)
    require(type(devices) is list and len(devices)<=1,'malformed backup IPv4 device array')
    for device in devices:
        require(type(device) is dict and device.get('ifname')==iface,'backup IPv4 interface mismatch')
        require('addr_info' in device and type(device['addr_info']) is list,'malformed backup IPv4 address array')
        require(not device['addr_info'],'backup already configured')

def preflight(io,site,plan):
    import re
    require(os.geteuid()==0,'root required')
    require(Path('/proc/device-tree/serial-number').read_text().strip('\0\n')==site['expected_serial'],'serial drift')
    require(Path('/proc/sys/kernel/random/boot_id').read_text().strip()==site['expected_boot'],'boot drift')
    require(hashlib.sha256(Path('/etc/km3/device.json').read_bytes()).hexdigest()==site['expected_config_sha256'],'config drift')
    io.check_safety()
    io.validate_destinations(site,plan)
    p=Path('/sys/class/net')/site['iface'];require(p.exists(),'backup target sysfs missing');control=(p/'device').resolve();usb=control.parent
    require((control/'driver').resolve()==Path('/sys/bus/usb/drivers/cdc_ether'),'wrong driver')
    require(control.name.endswith(':1.'+str(int(site['usb_interface_number'],16))),'wrong control interface')
    require((control/'bInterfaceClass').read_text().strip()=='02' and (control/'bInterfaceSubClass').read_text().strip()=='06','not ECM control')
    for key,val in [('idVendor',site['usb_vendor']),('idProduct',site['usb_product'])]:require((usb/key).read_text().strip()==val,'USB identity drift')
    data=[q for q in usb.glob(usb.name+':*') if (q/'driver').is_symlink() and (q/'driver').resolve()==Path('/sys/bus/usb/drivers/cdc_ether')]
    require(len(data)==2 and all((q/'bInterfaceClass').read_text().strip() in ['02','0a'] for q in data),'unexpected ECM function layout')
    args=['udevadm','info','--query=property','--path='+str(p)]
    response=subprocess.run(args,text=True,capture_output=True,timeout=20)
    io.commands.append({'argv':args,'rc':response.returncode,'stdout':'[withheld: exact public USB match checked]','stderr':'[withheld]'})
    require(response.returncode==0,'udev identity query failed')
    props=dict(line.split('=',1) for line in response.stdout.splitlines() if '=' in line)
    require(all(props.get(k)==site[v] for k,v in [('ID_PATH','usb_id_path'),('ID_USB_INTERFACE_NUM','usb_interface_number'),('ID_NET_DRIVER','usb_driver')]),'public udev identity drift')
    addresses={}
    for iface in [site['main_iface'],site['direct_iface']]:
        parsed=json.loads(io.run(['ip','-j','-4','addr','show','dev',iface]))
        addresses[iface]=[(a['local'],a['prefixlen']) for d in parsed for a in d.get('addr_info',[]) if a['scope']=='global']
    require(addresses[site['direct_iface']]==[(str(__import__('ipaddress').IPv4Interface(site['direct_cidr']).ip),int(site['direct_cidr'].split('/')[1]))],'direct address drift')
    routes=json.loads(io.run(['ip','-j','-4','route','show','default']))
    require(len(routes)==1 and routes[0]['dev']==site['main_iface'],'expected sole main default')
    require(site['route_metric']>routes[0].get('metric',0),'backup metric not lower-priority')
    validate_unconfigured_ipv4(io.run(['ip','-j','-4','addr','show','dev',site['iface']]),site['iface'])
    mainuuid=io.run(['nmcli','-g','GENERAL.CON-UUID','device','show',site['main_iface']]).strip()
    peer=os.environ.get('SSH_CONNECTION','').split()
    require(peer,'must run through the reviewed SSH channel')
    ssh_peer=str(__import__('ipaddress').ip_address(peer[0]))
    ssh=json.loads(io.run(['ip','-j','route','get',ssh_peer]))[0]
    require(ssh.get('dev')==site['main_iface'],'SSH does not return over main interface')
    # All destination profile/udev files are new. No system connection file,
    # private key, trust file, SIM/APN or WiFi profile content is opened.
    modem=io.modem_status();require(modem['state']=='registered' and modem['power-state']=='on','modem baseline not registered/on')
    ports={}
    for tty in Path('/sys/class/tty').glob('ttyUSB*'):
        q=tty/'device'
        if q.exists() and usb in q.resolve().parents:
            require((q/'driver').resolve()==Path('/sys/bus/usb-serial/drivers/option1'),'unexpected serial driver')
            ports[str(q)]=str(q.resolve())
    require(len(ports)==3,'expected all three existing option ports')
    return {'main_iface':site['main_iface'],'direct_iface':site['direct_iface'],'main_uuid':mainuuid,'addresses':addresses,'primary_default':{k:routes[0][k] for k in ['dst','gateway','dev','metric']},'ssh_peer':ssh_peer,'ssh_route':{k:ssh[k] for k in ['dev','gateway','prefsrc'] if k in ssh},'control_path':str(control),'control_name':control.name,'usb_parent':str(usb),'modem_status':modem,'at_ports':ports}

if __name__=='__main__':
    stage=str(Path(__file__).resolve().parent);io=LiveIO();site=json.loads((Path(stage)/'site.json').read_text());plan=render(site)
    try:
        require('udev_rules_dir' in site,'final controller requires explicit udev_rules_dir')
        snapshot=preflight(io,site,plan)
        result=orchestrate(io,site,stage,plan,snapshot)
    except Exception as error:
        result={'apply_rc':1,'error':str(error),'timer_not_cancelled':True,'next':'STOP; inspect timer/rollback and independent primary SSH; no automatic retry'}
    result['commands']=io.commands
    (Path(stage)/'apply-receipt.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result,indent=2));sys.exit(result['apply_rc'])
