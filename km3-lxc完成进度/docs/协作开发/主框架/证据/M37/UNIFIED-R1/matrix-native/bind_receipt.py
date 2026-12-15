from pathlib import Path
import json,hashlib
base=Path('/home/zakiu/km3-worktrees/ts5009-lift/docs/协作开发/主框架/证据/M37/UNIFIED-R1/matrix-native')
match=json.loads((base/'frozen-source-match.json').read_text());after=json.loads((base/'inputs-after.json').read_text());receipt=json.loads((base/'arm-build-receipt-proposed.json').read_text())
assert match['matched'] and after['unchanged'] and match['cpp_input_aggregate_sha256']==after['aggregate_sha256']==receipt['cpp_input_aggregate_sha256']
assert json.loads((base/'13-arm-build.json').read_text())['rc']==0
for name,sha in receipt['artifacts'].items():assert hashlib.sha256((Path(receipt['build_root'])/name).read_bytes()).hexdigest()==sha
receipt['source_sha']=match['frozen_source_sha'];receipt['source_binding']={'build_start_head':match['build_start_head'],'configure_preceded_freeze_commit':True,'method':'all429 pre-build file SHA256 values match frozen git blob bytes and unchanged post-build files','evidence':'frozen-source-match.json','source_label_at_configure_was_not_frozen_commit':True}
(base/'arm-build-receipt.json').write_text(json.dumps(receipt,ensure_ascii=False,indent=2)+'\n');print(json.dumps(receipt,ensure_ascii=False,indent=2))
