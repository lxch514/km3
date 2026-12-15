from pathlib import Path
import subprocess,json,hashlib,sys
root=Path('/home/zakiu/km3-worktrees/ts5009-lift');base=root/'docs/协作开发/主框架/证据/M37/UNIFIED-R1/matrix-native'
names=subprocess.check_output(['git','ls-files','--cached','--others','--exclude-standard','-z','--','device','common'],cwd=root).decode().split('\0')
extensions={'.cpp','.cc','.c','.cxx','.hpp','.h','.hxx','.in','.inc','.def','.S','.s','.cmake','.proto','.py','.json','.so','.a'}
files={n:hashlib.sha256((root/n).read_bytes()).hexdigest() for n in sorted(set(names)) if n and ((root/n).suffix in extensions or (root/n).name=='CMakeLists.txt') and (root/n).is_file()}
material=''.join(n+' '+v+'\n' for n,v in files.items()).encode();out={'scope':'tracked and untracked nonignored device/common C++/CMake/header/proto/native test scripts/config/vendor link inputs','file_count':len(files),'aggregate_sha256':hashlib.sha256(material).hexdigest(),'files':files}
if sys.argv[1]=='after':
    before=json.loads((base/'inputs-before.json').read_text());out['unchanged']=files==before['files'];out['changed']=[n for n in set(files)|set(before['files']) if files.get(n)!=before['files'].get(n)]
(base/('inputs-'+sys.argv[1]+'.json')).write_text(json.dumps(out,ensure_ascii=False,indent=2)+'\n');print(json.dumps({k:v for k,v in out.items() if k!='files'},ensure_ascii=False));sys.exit(0 if out.get('unchanged',True) else 1)
