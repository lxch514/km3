from pathlib import Path
import subprocess,json,hashlib,io
root=Path('/home/zakiu/km3-worktrees/ts5009-lift');base=root/'docs/协作开发/主框架/证据/M37/UNIFIED-R1/matrix-native';sha='ee6120c2bbd7b7249660cd035a3bedd996bb1acf'
before=json.loads((base/'inputs-before.json').read_text());files=before['files'];requests=''.join(sha+':'+p+'\n' for p in files).encode()
result=subprocess.run(['git','cat-file','--batch'],cwd=root,input=requests,capture_output=True,check=True);stream=io.BytesIO(result.stdout);changed=[];missing=[]
for path,expected in files.items():
    header=stream.readline().decode().strip();parts=header.split()
    if parts[-1]=='missing':missing.append(path);continue
    assert len(parts)==3 and parts[1]=='blob',(path,header)
    content=stream.read(int(parts[2]));assert stream.read(1)==b'\n'
    if hashlib.sha256(content).hexdigest()!=expected:changed.append(path)
record={'frozen_source_sha':sha,'build_start_head':'d26845a2c57860e6e225a2fd65858d32c92b6dbd','configure_preceded_freeze_commit':True,'input_count':len(files),'cpp_input_aggregate_sha256':before['aggregate_sha256'],'missing_from_commit':missing,'different_bytes':changed,'matched':not missing and not changed}
(base/'frozen-source-match.json').write_text(json.dumps(record,ensure_ascii=False,indent=2)+'\n');print(json.dumps(record,ensure_ascii=False,indent=2));assert record['matched']
