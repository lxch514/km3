"""Onboard-only conservative rollback for the exact M8 network transaction."""
import json,os,stat,subprocess,sys,time
from pathlib import Path
from nm_restore_design import PROFILE,render
import nm_restore_apply as apply

def validate_generated_path(raw,absent=False):
    # Pass Path explicitly so tests can map absolute paths into an isolated root.
    return apply.validate_generated_path(raw,absent=absent,path_factory=Path)

def need(ok,message):
    if not ok:raise ValueError(message)

def main(folder):
    base=Path(folder)
    need(base.parent==Path('/data/km3-maintenance') and base.name.startswith('m8-network-') and not base.is_symlink(),'unsafe rollback stage')
    for p in [base,*base.parents]:
        s=p.lstat();need(not stat.S_ISLNK(s.st_mode) and s.st_uid==0 and not s.st_mode&0o022,'unsafe rollback parent')
    manifest=json.loads((base/'rollback.json').read_text());site=manifest['site'];errors=[];records=[]
    approved=render(site)
    need(manifest['installed_files']==approved['files'] and manifest['profile_uuid']==approved['profile_uuid'],'rollback manifest differs from approved site plan')
    need(manifest['original_files']=={raw:'absent' for raw in approved['files']},'rollback original state differs')
    # Reject arbitrary manifest paths and unsafe ownership before any command.
    for raw in approved['files']:validate_generated_path(raw,absent=False)
    need(Path('/proc/device-tree/serial-number').read_text().strip('\0\n')==site['expected_serial'],'rollback serial drift')
    need(Path('/proc/sys/kernel/random/boot_id').read_text().strip()==site['expected_boot'],'rollback boot drift')
    def run(args,allowed=(0,)):
        try:p=subprocess.run(args,text=True,capture_output=True,timeout=45)
        except (subprocess.TimeoutExpired,OSError) as error:
            p=subprocess.CompletedProcess(args,124 if isinstance(error,subprocess.TimeoutExpired) else 127,'',type(error).__name__)
        records.append({'argv':args,'rc':p.returncode,'stdout':p.stdout,'stderr':p.stderr})
        if p.returncode not in allowed:errors.append('command failed '+repr(args))
        return p
    # Validate physical identity before even a device-disconnect operation.
    control=Path(manifest['control_path']);usb=Path(manifest['usb_parent'])
    need(control.parent==usb and control.name==manifest['control_name'],'rollback control path drift')
    for key,value in [('idVendor',site['usb_vendor']),('idProduct',site['usb_product'])]:need((usb/key).read_text().strip()==value,'rollback USB identity drift')
    need((control/'bInterfaceNumber').read_text().strip()==site['usb_interface_number'],'rollback interface number drift')
    need((control/'bInterfaceClass').read_text().strip()=='02' and (control/'bInterfaceSubClass').read_text().strip()=='06','rollback ECM class drift')
    if (control/'driver').exists():need((control/'driver').resolve()==Path('/sys/bus/usb/drivers/cdc_ether'),'rollback driver drift')
    net=Path('/sys/class/net')/site['iface']
    if net.exists():need((net/'device').resolve()==control,'rollback target interface moved')
    for raw,expected in manifest['at_ports'].items():
        q=Path(raw);need(q.exists() and str(q.resolve())==expected and (q/'driver').resolve()==Path('/sys/bus/usb-serial/drivers/option1'),'rollback serial port drift')
    # Recover a mid-unbind crash while the high-metric profile is still installed.
    # Only the ECM control/data function is rebound, never the composite parent.
    if not (control/'driver').exists():
        try:
            need(control.name==manifest['control_name'] and control.parent==Path(manifest['usb_parent']),'rollback control identity drift')
            for key,value in [('idVendor',site['usb_vendor']),('idProduct',site['usb_product'])]:need((control.parent/key).read_text().strip()==value,'rollback USB identity drift')
            profile=Path('/etc/NetworkManager/system-connections/km3-backup-uplink.nmconnection')
            if not profile.exists():
                # No network mutation occurs before the timer, so a crash before
                # profile installation cannot also have unbound this function.
                raise ValueError('ECM unbound but reviewed high-metric profile absent')
            need(profile.read_text()==manifest['installed_files'][str(profile)],'rollback profile drift')
            loaded=run(['nmcli','connection','load',str(profile)])
            need(loaded.returncode==0,'cannot restore reviewed high-metric profile before bind')
            Path('/sys/bus/usb/drivers/cdc_ether/bind').write_text(control.name)
            run(['udevadm','settle','--timeout=15'])
        except Exception as e:errors.append('restore ECM binding: '+str(e))
    # Disconnect is deliberate: block autoactivation of a newly generated default
    # profile while the reviewed custom profile is being removed.
    run(['nmcli','--wait','20','device','disconnect',site['iface']],(0,10))
    profile=Path('/etc/NetworkManager/system-connections/km3-backup-uplink.nmconnection')
    if profile.exists():
        # Verify disk ownership/content before asking NM to delete a profile;
        # deletion itself may remove the corresponding keyfile.
        if not profile.is_symlink() and profile.read_text()==manifest['installed_files'][str(profile)]:
            run(['nmcli','connection','delete','uuid',manifest['profile_uuid']],(0,10))
        else:errors.append('profile edited by another actor; skip UUID deletion')
    else:
        run(['nmcli','connection','delete','uuid',manifest['profile_uuid']],(0,10))
    for raw,expected in manifest['installed_files'].items():
        try:
            path=Path(raw)
            need(raw in approved['files'],'rollback path not allowlisted')
            validate_generated_path(raw,absent=False)
            need(not path.is_symlink(),'rollback target symlink')
            if path.exists():
                # Do not destroy another actor's edits, including during rollback.
                need(path.read_text()==expected,'generated file changed after install')
                path.unlink()
            # This first-field plan only admits both files originally absent.
            need(manifest['original_files'][raw]=='absent','rollback original state differs')
            tmp=Path(raw+'.km3-m8-tmp')
            if tmp.exists() or tmp.is_symlink():
                s=tmp.lstat()
                need(stat.S_ISREG(s.st_mode) and s.st_uid==0 and not s.st_mode&0o022 and s.st_nlink in [1,2],'unsafe rollback temporary file')
                # Preflight proves this exact temp path originally absent;
                # it can be incomplete after a killed atomic-write stage.
                tmp.unlink()
        except Exception as e:errors.append(str(e))
    run(['udevadm','control','--reload-rules'])
    snapshot=run(['ip','-j','-4','addr','show','dev',site['iface']],(0,1))
    routes=run(['ip','-j','-4','route','show','table','main'])
    try:
        backup=json.loads(snapshot.stdout)
        need(not any(x.get('addr_info') for x in backup),'backup IPv4 remains after rollback')
        observed=json.loads(routes.stdout)
        need(not any(x.get('dst')=='default' and x.get('dev')==site['iface'] for x in observed),'backup default remains after rollback')
        need(any(all(r.get(k)==v for k,v in manifest['primary_default'].items()) for r in observed),'primary default changed')
        for iface in [site['main_iface'],site['direct_iface']]:
            p=run(['ip','-j','-4','addr','show','dev',iface])
            found=[[a['local'],a['prefixlen']] for d in json.loads(p.stdout) for a in d.get('addr_info',[]) if a['scope']=='global']
            need(found==manifest['addresses'][iface],'protected address changed')
        p=run(['nmcli','-g','GENERAL.CON-UUID','device','show',site['main_iface']])
        need(p.stdout.strip()==manifest['main_uuid'],'primary profile changed')
        if 'ssh_peer' in manifest:
            p=run(['ip','-j','route','get',manifest['ssh_peer']]);ssh=json.loads(p.stdout)[0]
            need(all(ssh.get(k)==v for k,v in manifest['ssh_route'].items()),'SSH return route changed')
    except Exception as e:errors.append('post-rollback network guard: '+str(e))
    result={'rollback_rc':1 if errors else 0,'errors':errors,'commands':records,'bounded_runtime_equivalence':manifest['runtime_policy']}
    (base/'rollback-receipt.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result,indent=2));return result['rollback_rc']

if __name__=='__main__':sys.exit(main(sys.argv[1]))
