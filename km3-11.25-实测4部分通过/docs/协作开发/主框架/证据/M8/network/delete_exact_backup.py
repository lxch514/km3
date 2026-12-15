import hashlib,json,os,shutil,stat,subprocess
from pathlib import Path

expected='/data/km3-maintenance/networkmanager-20261106T024958Z'
p=Path(expected)
serial=Path('/proc/device-tree/serial-number').read_text().strip('\0\n')
assert serial=='f0f4bb9470d87104', 'serial mismatch'
cfg=Path('/etc/km3/device.json').read_bytes()
print(json.dumps({'serial':serial,'boot_id':Path('/proc/sys/kernel/random/boot_id').read_text().strip(),'current':os.readlink('/opt/km3/current'),'config_sha256':hashlib.sha256(cfg).hexdigest(),'exact_authorized_target':expected}),flush=True)
assert str(p)==os.path.normpath(expected) and p.resolve()==p
for parent in reversed(p.parents):
 s=parent.lstat()
 assert stat.S_ISDIR(s.st_mode) and not stat.S_ISLNK(s.st_mode)
 assert s.st_uid==0 and not s.st_mode&0o022
assert p.parent==Path('/data/km3-maintenance')
before={n.name:{'mode':oct(stat.S_IMODE(n.lstat().st_mode)),'inode':n.lstat().st_ino} for n in p.parent.iterdir() if n.name!=p.name}
mounts=[]
for line in Path('/proc/self/mountinfo').read_text().splitlines():
 name=line.split()[4].replace('\\040',' ')
 if name==expected or name.startswith(expected+'/'):mounts.append(name)
assert not mounts, 'target or descendant is mount'
assert not p.is_symlink() and p.is_dir(), 'exact target missing or unsafe'
counts={'files':0,'directories':0,'symlinks':0}
for root,dirs,files in os.walk(p,followlinks=False):
 for name in dirs+files:
  s=(Path(root)/name).lstat()
  counts['symlinks' if stat.S_ISLNK(s.st_mode) else 'directories' if stat.S_ISDIR(s.st_mode) else 'files']+=1
print(json.dumps({'metadata_only':True,'entry_counts':counts,'unrelated_sibling_names':sorted(before),'target_or_descendant_mounts':mounts}),flush=True)
# No content is opened, copied, hashed or backed up. rmtree does not follow symlinks.
assert shutil.rmtree.avoids_symlink_attacks
shutil.rmtree(p)
assert not p.exists() and not p.is_symlink()
after={n.name:{'mode':oct(stat.S_IMODE(n.lstat().st_mode)),'inode':n.lstat().st_ino} for n in p.parent.iterdir()}
assert before==after, 'unrelated sibling metadata changed'
print(json.dumps({'deletion_rc':0,'target_absent':True,'unrelated_siblings_unchanged':True}),flush=True)
