import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import {createRequire} from 'node:module';
import {definitions, classify, omit, views} from './index.mjs';

const [raw, step, evaluation, output, scratch] = process.argv.slice(2);
for (const p of [raw, step, evaluation, output, scratch]) if (!p) throw Error('usage: node mesh.mjs RAW.GLB SOURCE.STEP EVAL.JSON ASSETS_DIR SCRATCH_DIR');
const require = createRequire(path.join(path.resolve(scratch), 'package.json'));
const {MeshoptSimplifier: opt} = await import(require.resolve('meshoptimizer'));
await opt.ready;
if (!opt.supported) throw Error('meshoptimizer WASM not supported');
const target = Number(process.env.KM3_TARGET_TRIANGLES || 98000);
const errorMul = Number(process.env.KM3_ERROR_SCALE || 1);
const shapePriority={suction:.37,propulsion:.62,frame:.62};
if (!Number.isFinite(target) || target < 25000 || target > 150000 || !Number.isFinite(errorMul) || errorMul < .25 || errorMul > 3) throw Error('bad simplification settings');
const sha256 = async p => { const hash = crypto.createHash('sha256'); for await (const chunk of fs.createReadStream(p)) hash.update(chunk); return hash.digest('hex'); };

function openGLB(file) {
  const fd = fs.openSync(file, 'r');
  const read = (size, offset) => {
    const b = Buffer.allocUnsafeSlow(size);
    for (let at=0; at<b.length;) { const r=fs.readSync(fd,b,at,b.length-at,offset+at); if (!r) throw Error('short GLB read'); at+=r; }
    return b;
  };
  const header=read(20,0);
  if (header.toString('ascii',0,4)!=='glTF' || header.readUInt32LE(4)!==2 || header.readUInt32LE(8)!==fs.fstatSync(fd).size || header.toString('ascii',16,20)!=='JSON') throw Error('unexpected GLB header');
  const jsonSize=header.readUInt32LE(12), g=JSON.parse(read(jsonSize,20));
  const bin=read(8,20+jsonSize);
  if (bin.toString('ascii',4,7)!=='BIN' || bin.readUInt32LE(0)!==fs.fstatSync(fd).size-(28+jsonSize) || (g.extensionsRequired||[]).length) throw Error('expected plain GLB with one BIN');
  const accessor=id=>{
    const a=g.accessors[id], v=g.bufferViews[a.bufferView];
    const ctor = ({5123: Uint16Array, 5125: Uint32Array, 5126: Float32Array})[a.componentType];
    const width = ({SCALAR:1,VEC3:3})[a.type];
    if (!ctor || !width || a.sparse || a.normalized || v.buffer!==0 || v.byteStride) throw Error('unexpected GLB accessor');
    const bytes=a.count*width*ctor.BYTES_PER_ELEMENT;
    if ((a.byteOffset??0)+bytes>v.byteLength || (v.byteOffset??0)+v.byteLength>bin.readUInt32LE(0)) throw Error('accessor outside BIN');
    return new ctor(read(bytes,28+jsonSize+(v.byteOffset??0)+(a.byteOffset??0)).buffer);
  };
  return {g,accessor,close:()=>fs.closeSync(fd)};
}

// Row-major affine 3x4 internally; glTF stores matrices column-major.
const I=[1,0,0,0,0,1,0,0,0,0,1,0];
function matrix(node) {
  if (node.matrix) return [0,4,8,12,1,5,9,13,2,6,10,14].map(i=>node.matrix[i]);
  const [x,y,z,w]=node.rotation??[0,0,0,1], [a,b,c]=node.scale??[1,1,1], [d,e,f]=node.translation??[0,0,0];
  return [(1-2*(y*y+z*z))*a,2*(x*y-z*w)*b,2*(x*z+y*w)*c,d,
          2*(x*y+z*w)*a,(1-2*(x*x+z*z))*b,2*(y*z-x*w)*c,e,
          2*(x*z-y*w)*a,2*(y*z+x*w)*b,(1-2*(x*x+y*y))*c,f];
}
function mul(a,b) {
  const m = [];
  for (let i=0;i<12;i+=4) for(let j=0;j<4;j++) m.push(a[i]*b[j]+a[i+1]*b[4+j]+a[i+2]*b[8+j]+(j===3?a[i+3]:0));
  return m;
}
const det=m=>m[0]*(m[5]*m[10]-m[6]*m[9])-m[1]*(m[4]*m[10]-m[6]*m[8])+m[2]*(m[4]*m[9]-m[5]*m[8]);
function transform(p,m) {
  for(let i=0;i<p.length;i+=3) {
    const x=p[i], y=p[i+1], z=p[i+2];
    p[i]=m[0]*x+m[1]*y+m[2]*z+m[3];
    p[i+1]=m[4]*x+m[5]*y+m[6]*z+m[7];
    p[i+2]=m[8]*x+m[9]*y+m[10]*z+m[11];
  }
}
const empty=()=>({min:[Infinity,Infinity,Infinity],max:[-Infinity,-Infinity,-Infinity]});
function add(b,x,y,z) {
  if (x<b.min[0]) b.min[0]=x;if(x>b.max[0]) b.max[0]=x;
  if (y<b.min[1]) b.min[1]=y;if(y>b.max[1]) b.max[1]=y;
  if (z<b.min[2]) b.min[2]=z;if(z>b.max[2]) b.max[2]=z;
}
function bounds(p,indices) {
  const b=empty();
  for(let i=0;i<(indices?.length??p.length/3);i++) { const k=indices?3*indices[i]:3*i;add(b,p[k],p[k+1],p[k+2]); }
  return b;
}
function merge(a,b) { add(a,...b.min);add(a,...b.max); }
const span=b=>b.max.map((x,i)=>x-b.min[i]);
const distance=(a,b)=>Math.max(...['min','max'].flatMap(k=>a[k].map((n,i)=>Math.abs(n-b[k][i]))));
function volume(p,idx,b) {
  const [x,y,z]=b.min;
  let v=0;
  for(let i=0;i<idx.length;i+=3){
    const a=3*idx[i],b=3*idx[i+1],c=3*idx[i+2];
    const ax=p[a]-x,ay=p[a+1]-y,az=p[a+2]-z,bx=p[b]-x,by=p[b+1]-y,bz=p[b+2]-z,cx=p[c]-x,cy=p[c+1]-y,cz=p[c+2]-z;
    v+=ax*(by*cz-bz*cy)+ay*(bz*cx-bx*cz)+az*(bx*cy-by*cx);
  }
  return Math.abs(v)/6;
}

const source=await sha256(step);
if (source!=='635d1a39ed7d5d05a79b5d320395c7a5db60ae69a26bef3d6c3a6bbb18be4559') throw Error('unverified STEP; recheck mappings and coordinate validation for each revision');
const ev=JSON.parse(fs.readFileSync(evaluation,'utf8'));
const {g,accessor,close}=openGLB(raw);
if (g.asset.generator!=='SolidCraft 0.44.1' || g.scenes.length!==1) throw Error('unexpected SolidCraft version/scene count');
const roots=g.scenes[g.scene??0].nodes;
if(roots.length!==1 || g.nodes[roots[0]].children?.length!==1) throw Error('expected exporter => assembly root');
const conversion=mul(matrix(g.nodes[roots[0]]),matrix(g.nodes[g.nodes[roots[0]].children[0]]));
if(conversion.some((x,i)=>Math.abs(x-I[i]*.001)>1e-10)) throw Error('raw GLB coordinate axes require a new audited bake');
const parts=[];
function walk(i,m,labels) {
  const n=g.nodes[i], a=mul(m,matrix(n)), names=[...labels,n.name??''];
  if (n.mesh!==undefined) for(const p of g.meshes[n.mesh].primitives) {
    if ((p.mode??4)!==4 || p.indices===undefined) throw Error('expected indexed triangles');
    const branch=names.slice(2);
    parts.push({group:classify(branch),branch,mat:a,mesh:n.mesh,p,tri:g.accessors[p.indices].count/3});
  }
  for (const j of n.children??[]) walk(j,a,names);
}
for (const i of roots) walk(i,I,[]);
if (parts.length!==ev.body_count) throw Error('eval does not describe the same number of bodies');
const groups=Object.fromEntries(Object.keys(definitions).map(id=>[id,{id,parts:[],bounds:empty(),rawBounds:empty(),triangleCount:0,rawTriangles:0,rawParts:0,keptParts:0}]));
const rawBounds=empty(), evalBounds=empty(), omitCounts={};
const evalInfo=ev.bodies.map(body=>{
  if (!body.bbox) return null;
  const box={min:body.bbox.min.map(n=>n/1000),max:body.bbox.max.map(n=>n/1000)};
  merge(evalBounds,box);return {box,closed:body.closed===true};
});
let rawTriangles=0,rawVolume=0,comparableRawVolume=0,simplifiedVolume=0,matchedClosed=0,matchedOpen=0,unmatched=0;
let maxPartAxisDelta=0;

// Phase 1. Read baked world coordinates for exact overall/body AABBs and identify the closed CAD solids.
for(const part of parts) {
  const {p,mat,group,branch}=part;
  const xyz=accessor(p.attributes.POSITION);transform(xyz,mat);
  const idx=accessor(p.indices);
  part.box=bounds(xyz,idx);part.size=span(part.box);part.maxSpan=Math.max(...part.size);
  const comparison=evalInfo[part.mesh];
  // SolidCraft output preserves the evaluation's body order. Compare each actual AABB before using the closed flag.
  if(comparison && distance(comparison.box,part.box)<.0018) {
    part.compare=comparison.closed;
    if(part.compare){matchedClosed++;part.rawVolume=volume(xyz,idx,part.box);rawVolume+=part.rawVolume;}
    else matchedOpen++;
  } else {
    // If ordinal does not match, use a unique matching AABB only. Do not mix unrelated or ambiguous bodies into volume.
    const matches=evalInfo.filter(v=>v && distance(v.box,part.box)<.00055);
    if(matches.length===1){
      part.compare=matches[0].closed;
      if(part.compare){matchedClosed++;part.rawVolume=volume(xyz,idx,part.box);rawVolume+=part.rawVolume;}else matchedOpen++;
    }else unmatched++;
  }
  merge(rawBounds,part.box);
  const module=groups[group];
  merge(module.rawBounds,part.box);module.rawTriangles+=part.tri;module.rawParts++;
  rawTriangles+=part.tri;
}
if (distance(evalBounds,rawBounds)>.002 || matchedClosed+matchedOpen < parts.length*.90) throw Error('STEP world coordinates / tessellation failed comparison: '+JSON.stringify({rawBounds,evalBounds,matchedClosed,matchedOpen,unmatched}));

// Keep one representative of the true global/module extremes, not hundreds of coplanar duplicates.
function extremes(list,box){
  for(const k of ['min','max']) for(let i=0;i<3;i++) {
    const candidate=list.filter(p=>Math.abs(p.box[k][i]-box[k][i])<.00002).sort((a,b)=>b.maxSpan-a.maxSpan)[0];
    if(candidate){candidate.extremes??=[];candidate.extremes.push([k,i]);}
  }
}
extremes(parts,rawBounds);
for(const module of Object.values(groups)) extremes(parts.filter(p=>p.group===module.id),module.rawBounds);
let weights=0, minima=0;
for(const part of parts) {
  const reason=omit(part.group,part.branch,part.maxSpan,part.size);
  if (reason && !part.extremes) { omitCounts[reason]=(omitCounts[reason]??0)+1; part.drop=true;continue; }
  // Geometric scale dominates over raw CAD surface subdivision; wide and genuinely complex parts gain budget.
  const [a,b,c]=part.size;
  part.min=Math.min(part.tri,Math.max(22,Math.min(85,24+Math.round(part.maxSpan*150))));
  part.weight=Math.pow(Math.sqrt(Math.max(1e-10,a*b+b*c+a*c)),.67)*Math.pow(Math.log2(Math.max(8,part.tri))/12,.7);
  minima+=part.min;weights+=part.weight;
}

// Weld repeated CAD face-boundary points within a 0.01 mm grid, but retain an original position.
function weld(p,indices) {
  const seen=new Map(), remap=new Uint32Array(p.length/3);
  let used=0;
  for(let i=0;i<p.length;i+=3){
    const x=p[i],y=p[i+1],z=p[i+2],key=Math.round(x*100000)+','+Math.round(y*100000)+','+Math.round(z*100000);
    let at=seen.get(key);
    if(at===undefined){at=used/3;seen.set(key,at);p[used++]=x;p[used++]=y;p[used++]=z;}
    remap[i/3]=at;
  }
  const idx=new Uint32Array(indices.length);let n=0;
  for(let i=0;i<indices.length;i+=3){const a=remap[indices[i]],b=remap[indices[i+1]],c=remap[indices[i+2]];if(a!==b&&a!==c&&b!==c){idx[n++]=a;idx[n++]=b;idx[n++]=c;}}
  return [p.subarray(0,used),idx.subarray(0,n)];
}

// Adaptive source-vertex clustering for densely fragmented CAD tessellation.
// Coordinates are cell-relative; the output always references an existing input vertex.
function clusterVertices(vertices,indices,box,locked,cell) {
  const groups=new Map(), remap=new Uint32Array(vertices.length/3);
  const [a,b,c]=box.min;
  // Prefer the point nearest the cell center; protected extrema occupy their own cells.
  for(let k=0;k<remap.length;k++) {
    const j=3*k, x=(vertices[j]-a)/cell,y=(vertices[j+1]-b)/cell,z=(vertices[j+2]-c)/cell;
    const ix=Math.floor(x),iy=Math.floor(y),iz=Math.floor(z);
    const key=locked[k]?'L'+k:ix+','+iy+','+iz;
    const err=(x-ix-.5)**2+(y-iy-.5)**2+(z-iz-.5)**2;
    let g=groups.get(key);
    if(!g){g={index:k,err,cell:groups.size};groups.set(key,g);}
    else if(err<g.err){g.index=k;g.err=err;}
    remap[k]=g.cell;
  }
  const reps=Array.from(groups.values(),g=>g.index), active=new Set(), out=new Uint32Array(indices.length);
  let n=0;
  // Sorting only the key removes redundant coplanar triangles without modifying the retained winding.
  for(let i=0;i<indices.length;i+=3) {
    const a=remap[indices[i]],b=remap[indices[i+1]],c=remap[indices[i+2]];
    if(a===b||a===c||b===c) continue;
    const lo=Math.min(a,b,c),hi=Math.max(a,b,c),mid=a+b+c-lo-hi,key=lo+','+mid+','+hi;
    if(active.has(key))continue;
    active.add(key);out[n++]=reps[a];out[n++]=reps[b];out[n++]=reps[c];
  }
  return out.subarray(0,n);
}

// Preserve engineering edge creases while exporting standard, renderer-independent NORMAL accessors.
function addNormals(p,idx,mod) {
  const mapping=new Array(p.length/3), faces=mod.indices, positions=mod.positions, normals=mod.normals;
  for(let j=0;j<idx.length;j+=3){
    const a=3*idx[j],b=3*idx[j+1],c=3*idx[j+2];
    const x1=p[b]-p[a],y1=p[b+1]-p[a+1],z1=p[b+2]-p[a+2],x2=p[c]-p[a],y2=p[c+1]-p[a+1],z2=p[c+2]-p[a+2];
    const x=y1*z2-z1*y2,y=z1*x2-x1*z2,z=x1*y2-y1*x2,len=Math.hypot(x,y,z);
    if (len<1e-16) continue;
    for(let k=j;k<j+3;k++){
      const root=idx[k];let fan=mapping[root];if(!fan)fan=mapping[root]=[];
      let v=fan.find(v=>v[1]*x+v[2]*y+v[3]*z>.77*len);
      if(!v){const n=positions.length/3;positions.push(p[3*root],p[3*root+1],p[3*root+2]);normals.push(0,0,0);v=[n,x/len,y/len,z/len];fan.push(v);}
      const q=3*v[0]; normals[q]+=x;normals[q+1]+=y;normals[q+2]+=z;faces.push(v[0]);
    }
  }
}

// A pass may miss budget because the meshoptimizer error cap, manifoldness and protected vertices are hard limits.
function simplify(pass){
  let maxError=0;
  comparableRawVolume=0;simplifiedVolume=0;maxPartAxisDelta=0;
  const records={};
  for(const mod of Object.values(groups)) {
    mod.positions=[];mod.normals=[];mod.indices=[];mod.keptParts=0;
  }
  for(const part of parts) {
    if(part.drop)continue;
    const {p,mat,group}=part, module=groups[group];
    const xyz=accessor(p.attributes.POSITION);transform(xyz,mat);
    const input=accessor(p.indices);
    if(det(mat)<0)for(let k=0;k<input.length;k+=3)[input[k+1],input[k+2]]=[input[k+2],input[k+1]];
    const [vertices,indices]=weld(xyz,input);
    const goal=Math.min(indices.length/3,part.min+Math.floor(Math.max(0,target*pass-minima)*part.weight/weights));
    const lock=new Uint8Array(vertices.length/3);
    for(const [k,a] of part.extremes??[]){
      let best=0;for(let j=1;j<lock.length;j++) if(k==='min'?vertices[j*3+a]<vertices[best*3+a]:vertices[j*3+a]>vertices[best*3+a]) best=j;
      lock[best]=1;
    }
    const trust=shapePriority[group]??1;
    const error=Math.max(.00024,Math.min(.00215,part.maxSpan*.012))*errorMul*trust;
    let result=indices, obtained=0;
    if(goal*3<indices.length) [result,obtained]=opt.simplifyWithAttributes(indices,vertices,3,new Float32Array(0),0,[],lock,goal*3,error,['ErrorAbsolute','Permissive']);
    // For non-manifold, densely segmented CAD parts, try a second, source-vertex-only simplifier.
    // Its error is normalized to the part's largest box dimension. Reject overly distorted results.
    if(result.length>goal*3*1.12 && vertices.length>30) {
      const tol=Math.min(.35,Math.max(.035,.011/part.maxSpan))*errorMul*trust;
      const maxDrift=Math.max(.00075,Math.min(.008,part.maxSpan*.085));
      const volumeAllowance=Math.max(.00000007,part.rawVolume*.33)*trust;
      for(const factor of [1,2.2,4.4,8.8]) {
        const [low,lowError]=opt.simplifySloppy(indices,vertices,3,lock,Math.min(result.length,Math.floor(goal*factor)*3),tol);
        if (low.length>=12 && low.length<result.length && distance(part.box,bounds(vertices,low))<maxDrift) {
          const candidateVolume=part.compare?volume(vertices,low,part.box):0;
          if(!part.compare || Math.abs(candidateVolume-part.rawVolume)<volumeAllowance) { result=low;obtained=lowError*part.maxSpan;break; }
        }
      }
    }
    // On dense segmented parts use a small local grid followed by a short edge-collapse pass.
    // Bound the grid diagonal and the final per-part AABB drift; skip candidate if a major solid loses volume.
    if(result.length>goal*3*1.2 && part.maxSpan>.007){
      const maxCell=Math.min(.0055,Math.max(.00048,part.maxSpan*.038))*errorMul*trust;
      for(const cell of [maxCell,maxCell*.60,maxCell*.34]){
        const clustered=clusterVertices(vertices,indices,part.box,lock,cell);
        if(clustered.length<12)continue;
        const [low,lowError]=clustered.length>goal*3?opt.simplifyWithAttributes(clustered,vertices,3,new Float32Array(0),0,[],lock,goal*3,cell*1.6,['ErrorAbsolute','Permissive']):[clustered,0];
        if(low.length<12 || low.length>=result.length || distance(part.box,bounds(vertices,low))>Math.max(.00045,cell*1.45))continue;
        if (part.compare && Math.abs(volume(vertices,low,part.box)-part.rawVolume)>Math.max(.00000018,part.rawVolume*.36)*trust)continue;
        result=low;obtained=lowError;
        if(low.length<=goal*3*1.4)break;
      }
    }
    if (result.length===0) { result=indices;obtained=0; }
    const after=bounds(vertices,result);
    maxPartAxisDelta=Math.max(maxPartAxisDelta,distance(part.box,after));
    if(part.compare){comparableRawVolume+=part.rawVolume;simplifiedVolume+=volume(vertices,result,after);}
    const len=module.indices.length;
    addNormals(vertices,result,module);
    if(module.indices.length>len) module.keptParts++;
    maxError=Math.max(maxError,obtained);
    records[group]=(records[group]??0)+(module.indices.length-len)/3;
  }
  return {maxError,records,triangles:Object.values(records).reduce((a,b)=>a+b,0)};
}
const budgetScale=.55;
const geometry=simplify(budgetScale);
console.log('mesh pass',geometry.triangles,geometry.records);

const arrays=[];
const json={asset:{version:'2.0',generator:'KM3 semantic mesh pipeline'},extensionsUsed:['KHR_mesh_quantization'],extensionsRequired:['KHR_mesh_quantization'],scene:0,scenes:[{nodes:[]}],nodes:[],meshes:[],materials:[],accessors:[],bufferViews:[],buffers:[{byteLength:0}]};
const component={5123:Uint16Array,5125:Uint32Array,5126:Float32Array};
function saveNormals(normals){
  // KHR_mesh_quantization: signed normalized byte normals with 4-byte aligned stride.
  const n=normals.length/3,data=Buffer.alloc(n*4), off=json.buffers[0].byteLength;
  for(let i=0;i<n;i++)for(let k=0;k<3;k++)data.writeInt8(Math.round(normals[i*3+k]*127),i*4+k);
  json.accessors.push({bufferView:json.bufferViews.length,componentType:5120,normalized:true,count:n,type:'VEC3'});
  json.bufferViews.push({buffer:0,byteOffset:off,byteLength:data.length,target:34962,byteStride:4});
  json.buffers[0].byteLength+=data.length;arrays.push(data);
  return json.accessors.length-1;
}
function save(array,type,componentType,target,b){
  const vals=component[componentType].from(array);
  const data=Buffer.from(vals.buffer), length=data.length;
  const off=json.buffers[0].byteLength, pad=(4-length%4)%4;
  const accessor={bufferView:json.bufferViews.length,componentType,count:vals.length/(type==='VEC3'?3:1),type};
  if(b)Object.assign(accessor,b);
  json.bufferViews.push({buffer:0,byteOffset:off,byteLength:length,target});
  json.buffers[0].byteLength=off+length+pad;
  arrays.push(data);if(pad)arrays.push(Buffer.alloc(pad));
  json.accessors.push(accessor);
  return json.accessors.length-1;
}
const srgb=x=>x<=.04045?x/12.92:Math.pow((x+.055)/1.055,2.4);
const finalBounds=empty(), modules=[];
for(const mod of Object.values(groups)) {
  if (!mod.indices.length) continue;
  const {id,positions,normals,indices}=mod,[code,name,color,summary]=definitions[id];
  const exact=Float32Array.from(positions);
  mod.bounds=bounds(exact,indices);merge(finalBounds,mod.bounds);
  for(let i=0;i<normals.length;i+=3){const len=Math.hypot(normals[i],normals[i+1],normals[i+2]);if(len){normals[i]/=len;normals[i+1]/=len;normals[i+2]/=len;}else normals[i+1]=1;}
  const position=save(exact,'VEC3',5126,34962,mod.bounds),normal=saveNormals(normals),index=save(indices,'SCALAR',positions.length/3<=65536?5123:5125,34963);
  json.scenes[0].nodes.push(json.nodes.length);
  json.nodes.push({name:id,mesh:json.meshes.length});
  json.meshes.push({primitives:[{attributes:{POSITION:position,NORMAL:normal},indices:index,material:json.materials.length}]});
  json.materials.push({doubleSided:true,pbrMetallicRoughness:{baseColorFactor:[...color.slice(1).match(/../g).map(x=>srgb(parseInt(x,16)/255)),1],metallicFactor:0,roughnessFactor:.76}});
  modules.push({id,name,code,color,summary,bounds:mod.bounds,triangleCount:indices.length/3});
}
if (distance(finalBounds,rawBounds)>.002) throw Error('final bounds drift > 2mm');
const header=Buffer.alloc(12),jh=Buffer.alloc(8),bh=Buffer.alloc(8),body=Buffer.from(JSON.stringify(json));
const pad=Buffer.alloc((4-body.length%4)%4,32), total=28+body.length+pad.length+json.buffers[0].byteLength;
header.write('glTF');header.writeUInt32LE(2,4);header.writeUInt32LE(total,8);jh.writeUInt32LE(body.length+pad.length);jh.write('JSON',4);bh.writeUInt32LE(json.buffers[0].byteLength);bh.write('BIN\0',4);
fs.mkdirSync(output,{recursive:true});
fs.writeFileSync(path.join(output,'model.glb'),Buffer.concat([header,jh,body,pad,bh,...arrays]));
const lengthMm=(x)=>Math.round(x*1000000)/1000;
const [width,height,depth]=span(finalBounds).map(lengthMm);
const scene={schemaVersion:1,modelId:'ZZ07-Z00-00',revision:'2026-11-03-ref1',title:'KM3 墙面作业机器人',source:{file:'ZZ07-Z00-00 KM3装配.STEP',exportedAt:'2026-11-03T02:27:27',sha256:source},coordinateSystem:{unit:'m',up:'+Y',wall:'+Z',width:'+X'},bounds:finalBounds,dimensionsMm:{width,height,depth},model:'model.glb',fallback:'iso.webp',fallbackSource:'简化模型的静态渲染',views,modules,stats:{triangles:geometry.triangles,bytes:total}};
fs.writeFileSync(path.join(output,'scene.json'),JSON.stringify(scene,null,2)+'\n','utf8');
const stats={rawBytes:fs.statSync(raw).size,rawTriangles,rawBounds,rawBodyCount:parts.length,evalBounds,cadVolumeM3:ev.total.volume_mm3*1e-9,matchedClosed,matchedOpen,unmatched,rawVolume,comparableRawVolume,simplifiedVolume,omitCounts,maxPartAxisDelta,maxSimplifierErrorM:geometry.maxError,budgetScale,target,errorScale:errorMul,modules:Object.values(groups).map(m=>({id:m.id,rawParts:m.rawParts,keptParts:m.keptParts,rawTriangles:m.rawTriangles,triangles:m.indices.length/3,rawBounds:m.rawBounds,bounds:m.bounds})), triangles:geometry.triangles,bytes:total,bounds:finalBounds};
fs.writeFileSync(path.join(scratch,'metrics.json'),JSON.stringify(stats,null,2)+'\n','utf8');
close();
console.log(JSON.stringify({output, bytes:total, triangles:geometry.triangles, matchedClosed,matchedOpen,unmatched,omitCounts,maxPartAxisDelta,comparableRawVolume,simplifiedVolume}));
