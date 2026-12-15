import json,re,subprocess,sys,urllib.parse
from pathlib import Path
R=Path.cwd();B=R/'docs/协作开发/主框架';E=B/'证据/M37/PHYSICAL-R2';C=E/'final-doc-checks';C.mkdir(exist_ok=True)
FILES=[B/name for name in ('M37-重新上电实物复测-2026-11-18.md','M37-放闸稳定期判据修正-2026-11-17.md','M37-放闸实物验收-2026-11-17.md','M37-放闸实物验收计划-2026-11-17.md','M37-完整手动驱动验收-2026-11-17.md','M37-完整手动驱动续作-2026-11-17.md','M37-板上部署实测-2026-11-17.md','M37-最终报告-2026-11-17.md','M37-PID暂缓续作验收-2026-11-17.md','M37-进度台账.md','M37-待用户裁决清单.md')]+[R/'docs/硬件手册/TS5009-36B'/name for name in ('README.md','现场验收-2026-11-17.md')]
def anchors(p):
 t=p.read_text();a=set(re.findall(r'<a\s+(?:id|name)=[\"\x27]([^\"\x27]+)[\"\x27]',t));counts={}
 for line in t.splitlines():
  m=re.match(r'^#{1,6}\s+(.+?)\s*#*$',line)
  if m:
   slug=re.sub(r'[^\w\- ]','',m[1].lower()).replace(' ','-');count=counts.get(slug,0);counts[slug]=count+1;a.add(slug+('-'+str(count) if count else ''))
 return a
rows=[];external=[];errors=[]
for p in FILES:
 for m in re.finditer(r'(?<!!)\[[^\]]*\]\(([^)]+)\)',p.read_text()):
  url=m[1].strip().strip('<>')
  if re.match(r'^[a-zA-Z][\w+.-]*:',url):external.append({'file':str(p.relative_to(R)),'target':url});continue
  url=urllib.parse.unquote(url);path,_,frag=url.partition('#')
  if path.startswith(('/docs/','/device/','/tools/')):target=R/path.lstrip('/')
  elif path.startswith('/'):target=Path(path)
  else:target=(p.parent/path) if path else p
  assert 'harness' not in target.parts,'forbidden link target must not be accessed'
  ok=target.exists()
  if ok and frag:ok=target.is_file() and frag in anchors(target)
  row={'file':str(p.relative_to(R)),'target':url,'valid':ok};rows.append(row)
  if not ok:errors.append(row)
checks=[]
for name,cmd in [('software-frozen',['git','diff','--exit-code','d0d58565ca40067a57abba1c1978c58e04cd0286','--','device','common','tools']),('protected-scope',['git','diff','--exit-code','adb099a','--','device/drivers/ts5009_36b/registration.json','common','server','android','docs/架构设计']),('authored-doc-whitespace',['git','diff','--check','--',*[str(p.relative_to(R)) for p in FILES]]),('task-literal-copy',['cmp','/home/zakiu/km3/docs/协作开发/主框架/M37-TS5009抬降驱动任务书-2026-11-17.md',str(B/'M37-TS5009抬降驱动任务书-2026-11-17.md')])]:
 x=subprocess.run(cmd,cwd=R,capture_output=True);(C/(name+'.stdout.raw')).write_bytes(x.stdout);(C/(name+'.stderr.raw')).write_bytes(x.stderr);checks.append({'argv':cmd,'rc':x.returncode,'stdout':name+'.stdout.raw','stderr':name+'.stderr.raw'})
result={'rc':0 if not errors and all(x['rc']==0 for x in checks) else 1,'source_sha':'d0d58565ca40067a57abba1c1978c58e04cd0286','documents':len(FILES),'local_links':len(rows),'external_skipped':len(external),'invalid_links':errors,'links':rows,'external':external,'scope_checks':checks,'final_four_gates':'final-doc-checks/summary.json','review':'Root reviewed PHYSICAL-R2 new report and entry diffs; decoded release2/0/0 settling, single A4, 3938dps over3780, driver fault, 3STOP ACK and no post-motion92. 60attempt RX+12preceding readonly RX exactly kernel72. Helper68 no skips; original47 testAST retained. Final physical state/restoration unverified; no hardware after OS exit; unchanged software matrix not rerun.'}
(E/'ROOT-final-doc-review.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n');print(json.dumps({k:v for k,v in result.items() if k not in ('links','external','scope_checks')},ensure_ascii=False,indent=2));sys.exit(result['rc'])
