const byId = (id) => document.getElementById(id);
const assets = new URL('./assets/', document.baseURI);
const number = new Intl.NumberFormat('zh-CN', { maximumFractionDigits: 1 });
const motion = matchMedia('(prefers-reduced-motion: reduce)');
const ui = {
  stage: byId('stage'), art: byId('stage-art'), target: byId('render-target'),
  point: byId('focus-point'), axis: byId('axis-corner'),
  mode: byId('display-mode'), modeText: byId('display-mode-text'),
  stageView: byId('stage-view'), stageSelection: byId('stage-selection'), orientation: byId('stage-orientation'),
  mobileSelection: byId('mobile-selection'),
  notice: byId('stage-notice'), tip: byId('viewer-tip'),
  preview: byId('fallback-image'), picture: byId('fallback-picture'),
  tools: byId('viewer-tools'), viewList: byId('view-list'),
  isolate: byId('isolate-module'), reset: byId('reset-view'), copy: byId('copy-link'),
  explosion: byId('toggle-explosion'), strength: byId('explosion-range'), strengthValue: byId('explosion-value'),
  stageExplosion: byId('stage-explosion'),
  copyStatus: byId('copy-status'), manual: byId('share-manual'), shareUrl: byId('share-url'),
  modules: byId('module-list'), catalogState: byId('catalog-state'),
  code: byId('selection-code-text'), swatch: byId('selection-swatch'),
  name: byId('selection-name'), summary: byId('selection-summary'), size: byId('module-dimensions'),
};
const moduleButtons = new Map();
const viewButtons = new Map();
const knownViews = ['iso', 'front', 'back', 'left', 'right', 'top', 'bottom'];
let manifest, modules, views, viewEngine;
let display = 'loading';
let displayReason = '';
let current = { module: '', view: 'iso', isolate: false, explosion: 0 };
let slidingExplosion = false;
let freeView = false;
let shownImage = 'iso.webp';
const failedImages = new Set();
let copyTimer;

function validVector(value) {
  return Array.isArray(value) && value.length === 3 && value.every(Number.isFinite);
}

function validBounds(value) {
  return value && validVector(value.min) && validVector(value.max)
    && value.min.every((n, i) => n <= value.max[i]);
}

function filename(name, extensions) {
  return typeof name === 'string' && /^[A-Za-z0-9_-]+\.[A-Za-z0-9]+$/.test(name)
    && extensions.some(ext => name.toLowerCase().endsWith(ext));
}

function identifier(value) {
  return typeof value === 'string' && /^[A-Za-z0-9][A-Za-z0-9_-]*$/.test(value);
}

function text(value) {
  return typeof value === 'string' && value.trim().length > 0;
}

function validate(data) {
  const system = data?.coordinateSystem;
  if (data?.schemaVersion !== 1 || !text(data.title) || !text(data.modelId) || !text(data.revision)
      || system?.unit !== 'm' || system.up !== '+Y' || system.wall !== '+Z' || system.width !== '+X'
      || !validBounds(data.bounds) || !data.bounds.min.some((n, i) => n < data.bounds.max[i])
      || !filename(data.model, ['.glb']) || !filename(data.fallback, ['.webp', '.png'])
      || !Array.isArray(data.modules) || !Array.isArray(data.views)) {
    throw new Error('Invalid scene schema');
  }
  const checkedModules = new Map();
  for (const item of data.modules) {
    if (!identifier(item?.id) || checkedModules.has(item.id) || !text(item.name)
        || !text(item.code) || !text(item.summary) || !validBounds(item.bounds)
        || !/^#[a-f\d]{6}$/i.test(item.color)) {
      throw new Error('Invalid module descriptor');
    }
    checkedModules.set(item.id, item);
  }
  const checkedViews = new Map();
  for (const item of data.views) {
    if (!identifier(item?.id) || checkedViews.has(item.id) || !text(item.label) || !text(item.description)
        || !validVector(item.direction) || !validVector(item.up)) {
      throw new Error('Invalid view descriptor');
    }
    const [x, y, z] = item.direction, [a, b, c] = item.up;
    if (Math.hypot(y * c - z * b, z * a - x * c, x * b - y * a) < 1e-7) {
      throw new Error('Degenerate camera basis');
    }
    checkedViews.set(item.id, item);
  }
  if (!knownViews.every(id => checkedViews.has(id))) throw new Error('Missing preset view');
  modules = checkedModules;
  views = checkedViews;
  return data;
}

function assetUrl(name) {
  return new URL(name, assets).href;
}

function spansMm(bounds) {
  return bounds.max.map((n, i) => (n - bounds.min[i]) * 1000);
}

function populateIdentity() {
  byId('model-id').textContent = manifest.modelId;
  byId('model-title').textContent = manifest.title;
  document.title = manifest.title + ' · KM3 机械结构';
  const revision = byId('revision');
  revision.textContent = '版本 ' + manifest.revision;
  byId('download-model').href = assetUrl(manifest.model);

  const measured = spansMm(manifest.bounds);
  ['width', 'height', 'depth'].forEach((axis, i) => {
    byId('assembly-' + axis).textContent = number.format(measured[i]);
  });
  byId('dimensions').hidden = false;

  const source = manifest.source;
  if (text(source?.file)) {
    const name = source.file.split(/[\\/]/).pop();
    byId('source-file').textContent = name;
    byId('source-file').title = name;
    const time = byId('export-time');
    if (text(source.exportedAt) && Number.isFinite(Date.parse(source.exportedAt))) {
      time.dateTime = source.exportedAt;
      time.textContent = source.exportedAt.slice(0, 10);
      time.title = '导出时间：' + source.exportedAt;
    } else {
      time.hidden = true;
    }
    revision.title = '来源：' + name;
    revision.setAttribute('aria-label', '查看版本来源：' + manifest.revision);
    revision.href = '#source-info';
    byId('source-info').hidden = false;
  }
  byId('module-count').textContent = modules.size + ' 个模块';
  byId('module-count').hidden = false;
  byId('hoist-note').hidden = !modules.has('hoist');
}

function makeModuleButtons() {
  const items = [{ id: '', name: '完整总装', code: 'ALL', color: '#285e59' }, ...modules.values()];
  for (const item of items) {
    const li = document.createElement('li');
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'module-button';
    button.dataset.module = item.id;
    if (item.id) button.id = 'module-' + item.id;
    button.setAttribute('aria-pressed', 'false');
    const swatch = document.createElement('span');
    swatch.className = 'swatch';
    swatch.style.setProperty('--swatch', item.color);
    swatch.setAttribute('aria-hidden', 'true');
    const label = document.createElement('span');
    label.textContent = item.name;
    label.className = 'module-label';
    const code = document.createElement('code');
    code.textContent = item.code;
    code.className = 'module-code';
    button.append(swatch, label, code);
    button.addEventListener('click', () => change({ module: item.id }));
    moduleButtons.set(item.id, button);
    li.append(button);
    ui.modules.append(li);
  }
  ui.catalogState.hidden = true;
  ui.modules.hidden = false;
  byId('mobile-catalog').hidden = false;
  byId('to-model').hidden = false;
}

function makeViewButtons() {
  const compactLabel = { iso: '轴测', front: '正视', back: '后视', left: '左视', right: '右视', top: '俯视', bottom: '仰视' };
  const items = [...knownViews, ...Array.from(views.keys()).filter(id => !knownViews.includes(id))];
  for (const id of items) {
    const item = views.get(id);
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'view-button';
    button.id = 'view-' + item.id;
    button.dataset.view = item.id;
    button.textContent = compactLabel[item.id] ?? item.label;
    button.title = item.description;
    button.setAttribute('aria-label', item.label + '：' + item.description);
    button.setAttribute('aria-pressed', 'false');
    button.addEventListener('click', () => change({ view: item.id }, true));
    viewButtons.set(item.id, button);
    ui.viewList.append(button);
  }
  ui.tools.hidden = false;
}

function readAddress() {
  const params = new URLSearchParams(location.search);
  const candidate = params.get('module');
  const hashModule = location.hash.startsWith('#module-') ? location.hash.slice(8) : '';
  const module = modules.has(candidate) ? candidate : (candidate === null && modules.has(hashModule) ? hashModule : '');
  const view = params.get('view');
  const strength = params.get('explode');
  const explosion = strength !== null && /^(?:0(?:\.[0-9]+)?|\.[0-9]+|1(?:\.0+)?)$/.test(strength)
    ? Math.round(Number(strength) * 100) : params.get('exploded') === '1' ? 100 : 0;
  return { module, view: views.has(view) ? view : 'iso', isolate: Boolean(module && params.get('isolate') === '1'), explosion };
}

function stateUrl(state = current) {
  const url = new URL(location.href);
  for (const key of ['module', 'view', 'isolate', 'explode', 'exploded']) url.searchParams.delete(key);
  if (state.module) url.searchParams.set('module', state.module);
  url.searchParams.set('view', state.view);
  if (state.module && state.isolate) url.searchParams.set('isolate', '1');
  if (state.explosion === 100) url.searchParams.set('exploded', '1');
  else if (state.explosion > 0) url.searchParams.set('explode', String(state.explosion / 100));
  if (url.hash.startsWith('#module-')) url.hash = '';
  return url;
}

function writeHistory(method) {
  const href = stateUrl().href;
  if (location.href !== href) history[method](null, '', href);
}

function change(update, forceView = false, historyMethod = 'pushState', playExplosion = false) {
  const explosionMode = Object.hasOwn(update, 'explosion') ? playExplosion ? 'animate' : 'direct' : 'keep';
  const before = current;
  current = { ...current, ...update };
  if (!current.module) current.isolate = false;
  const anyChange = before.module !== current.module || before.view !== current.view || before.isolate !== current.isolate
    || before.explosion !== current.explosion;
  if (!anyChange && !forceView) {
    if (explosionMode === 'direct') viewEngine?.apply(false, 'direct');
    return;
  }
  const refit = forceView || before.isolate !== current.isolate
    || (before.module !== current.module && (freeView || current.isolate));
  if (refit) freeView = false;
  writeHistory(historyMethod);
  clearCopy();
  updateScreen();
  viewEngine?.apply(refit, explosionMode);
}

window.addEventListener('popstate', () => {
  if (!manifest) return;
  current = readAddress();
  slidingExplosion = false;
  freeView = false;
  clearCopy();
  updateScreen();
  viewEngine?.apply(true, 'direct');
});

function staticFile(view) {
  if (filename(view?.image, ['.webp', '.png', '.jpg', '.jpeg'])) return view.image;
  return view?.id === 'iso' ? manifest?.fallback : null;
}

function showImage(name, label) {
  const file = name || 'iso.webp';
  ui.preview.alt = (manifest?.title || '墙面机器人') + '总装 · ' + label + '（静态图）';
  ui.picture.hidden = false;
  if (shownImage === file) return;
  shownImage = file;
  ui.preview.src = assetUrl(file);
}

ui.preview.addEventListener('error', () => {
  failedImages.add(shownImage);
  if (display === 'live') return;
  if (manifest) updateScreen();
  else ui.picture.hidden = true;
});

function showNotice(message) {
  ui.notice.textContent = message;
  ui.notice.hidden = !message;
}

function setDisplay(mode, reason = '') {
  display = mode;
  displayReason = reason;
  ui.mode.dataset.display = mode;
  ui.modeText.textContent = mode === 'live' ? '实时三维' : mode === 'loading' ? '正在加载' : '静态预览';
  ui.stage.dataset.mode = mode;
  ui.target.hidden = mode !== 'live';
  ui.axis.hidden = mode !== 'live';
  if (mode === 'live') {
    ui.picture.hidden = true;
    if (!motion.matches) ui.target.classList.add('model-arrive');
  } else {
    ui.point.hidden = true;
  }
  if (manifest) updateScreen();
  else showNotice(reason);
}

function updateCameraLabels() {
  const view = views.get(current.view);
  ui.stageView.textContent = display === 'live' && freeView ? '自由视角' : view.label;
  ui.stageView.title = view.description;
  for (const [id, button] of viewButtons) {
    button.setAttribute('aria-pressed', String(id === current.view && !(display === 'live' && freeView)));
    button.disabled = display !== 'live' && !staticFile(views.get(id));
  }
}

function updateExplosionReadout(strength) {
  const live = display === 'live';
  // Keep 0% and 100% reserved for the actual endpoints, rather than rounding there early.
  const value = strength <= 0 ? 0 : strength >= 100 ? 100 : Math.max(1, Math.min(99, Math.round(strength)));
  const percent = value + '%';
  const label = !live ? '静态图不支持模块分离' : value ? percent + '，模块分离' : '0%，原始装配';
  const shown = live ? String(value) : '0';
  if (ui.strength.value !== shown) ui.strength.value = shown;
  if (ui.strength.getAttribute('aria-valuetext') !== label) ui.strength.setAttribute('aria-valuetext', label);
  const output = live ? percent : '—';
  if (ui.strengthValue.textContent !== output) ui.strengthValue.textContent = output;
  const stageText = '爆炸视图 · ' + percent;
  if (ui.stageExplosion.textContent !== stageText) ui.stageExplosion.textContent = stageText;
  ui.stageExplosion.hidden = !(live && value > 0);
}

function updateScreen() {
  const module = modules.get(current.module);
  const selectionText = '当前：' + (module?.name || '完整总装');
  if (ui.mobileSelection.textContent !== selectionText) ui.mobileSelection.textContent = selectionText;
  for (const [id, button] of moduleButtons) button.setAttribute('aria-pressed', String(id === current.module));
  updateCameraLabels();
  const view = views.get(current.view);
  const live = display === 'live';
  ui.stageSelection.textContent = live && module
    ? (current.isolate ? '仅显示 · ' : '定位 · ') + module.name
    : (live ? '完整总装' : '静态总装');
  ui.isolate.disabled = !live || !module;
  ui.isolate.setAttribute('aria-pressed', String(Boolean(live && current.isolate)));
  ui.isolate.title = !live ? '仅实时三维支持隔离'
    : !module ? '选中模块后可隔离查看' : current.isolate ? '恢复完整总装并定位模块' : '隐藏其他模块以检查当前结构';
  ui.reset.disabled = !(live || current.view !== 'iso');
  ui.reset.title = live ? '恢复轴测视角，保留模块和隔离状态' : '恢复轴测静态图';
  ui.explosion.disabled = !live;
  ui.explosion.setAttribute('aria-pressed', String(live && current.explosion > 0));
  ui.explosion.title = !live ? '仅实时三维支持爆炸视图'
    : current.explosion ? '收拢至原始装配，不改变观察方向' : '以模块为单位展开总装';
  ui.explosion.querySelector('span').textContent = live && current.explosion ? '收拢模型' : '爆炸视图';
  ui.strength.disabled = !live;
  updateExplosionReadout(viewEngine?.explosionStrength ?? current.explosion);
  ui.code.textContent = module ? '模块 ' + module.code : '总装';
  ui.name.textContent = module?.name || '完整总装';
  ui.swatch.style.setProperty('--swatch', module?.color || '#285e59');
  ui.summary.textContent = module?.summary || '从装配目录选择模块，在总装中查看它的位置与相邻结构。';
  ui.size.replaceChildren();
  ui.size.hidden = !module;
  if (module) {
    const label = document.createElement('dt');
    label.textContent = '包络 X × Y × Z';
    const values = document.createElement('dd');
    values.textContent = spansMm(module.bounds).map(n => number.format(n)).join(' × ') + ' mm';
    ui.size.append(label, values);
  }
  ui.tip.textContent = live
    ? '拖动旋转 · 滚轮或双指缩放 · 聚焦视窗后用方向键与 +/−'
    : '选中模块可阅读说明；静态总装图不显示模块高亮或隔离。';
  ui.orientation.hidden = true;
  if (live) {
    showNotice('');
  } else {
    const image = staticFile(view);
    const hasView = image && !failedImages.has(image);
    const fallback = hasView ? image : manifest.fallback;
    const showStaticNotice = (message) => showNotice([message, display === 'static' && current.explosion
      ? '当前静态图未表达爆炸分离。' : ''].filter(Boolean).join(' '));
    if (!fallback || failedImages.has(fallback)) {
      ui.picture.hidden = true;
      showStaticNotice(display === 'loading' ? displayReason : '静态总装图不可用，请尝试下载 GLB 或打开场景索引。');
    } else {
      const shownView = hasView ? view : views.get('iso');
      showImage(fallback, shownView.label);
      ui.stageView.textContent = shownView.label;
      ui.orientation.textContent = shownView.description;
      ui.orientation.hidden = false;
      if (!hasView) showStaticNotice('该视角的静态图不可用，正在显示轴测总装图。');
      else showStaticNotice(displayReason);
    }
  }
}

function clearCopy() {
  clearTimeout(copyTimer);
  ui.copyStatus.hidden = true;
  ui.manual.hidden = true;
}

function legacyCopy(href) {
  ui.manual.hidden = false;
  ui.shareUrl.value = href;
  ui.shareUrl.focus({ preventScroll: true });
  ui.shareUrl.select();
  ui.shareUrl.setSelectionRange(0, href.length);
  try { return document.execCommand('copy'); } catch { return false; }
}

ui.copy.addEventListener('click', async () => {
  clearCopy();
  const href = stateUrl().href;
  const sharesPreset = display === 'live' && freeView;
  let copied = false;
  if (navigator.clipboard?.writeText) {
    try { await navigator.clipboard.writeText(href); copied = true; } catch { /* LAN or denied permission */ }
  }
  if (!copied) copied = legacyCopy(href);
  if (copied) {
    ui.manual.hidden = true;
    ui.copy.focus({ preventScroll: true });
    ui.copyStatus.textContent = sharesPreset ? '已复制链接（视角为最近的预设）' : '已复制当前链接';
    ui.copyStatus.hidden = false;
    copyTimer = setTimeout(() => { ui.copyStatus.hidden = true; }, 5000);
  }
});
ui.shareUrl.addEventListener('keydown', (event) => {
  if (event.key === 'Escape') { clearCopy(); ui.copy.focus(); }
});
function jumpTo(element) {
  element.focus({ preventScroll: true });
  element.scrollIntoView({ behavior: 'instant', block: 'start' });
}

function localJump(link, destination) {
  link.addEventListener('click', (event) => {
    if (event.metaKey || event.shiftKey || event.altKey || event.ctrlKey) return;
    event.preventDefault();
    jumpTo(destination);
  });
}
localJump(byId('to-catalog'), byId('catalog-heading'));
localJump(byId('to-model'), byId('model-viewer'));

ui.isolate.addEventListener('click', () => change({ isolate: !current.isolate }));
ui.reset.addEventListener('click', () => change({ view: 'iso' }, true));
ui.explosion.addEventListener('click', () => {
  slidingExplosion = false;
  change({ explosion: current.explosion ? 0 : 100 }, false, 'pushState', true);
});
ui.strength.addEventListener('input', () => {
  if (display !== 'live') return;
  // A continuous drag is a single history entry, not one entry per pointer movement.
  change({ explosion: ui.strength.valueAsNumber }, false, slidingExplosion ? 'replaceState' : 'pushState');
  slidingExplosion = true;
});
for (const event of ['change', 'blur', 'pointercancel']) {
  ui.strength.addEventListener(event, () => { slidingExplosion = false; });
}
byId('hoist-jump').addEventListener('click', () => {
  change({ module: 'hoist' });
  moduleButtons.get('hoist')?.focus({ preventScroll: true });
});

class ViewerUnavailable extends Error {}

async function createModelViewer() {
  const canvas = document.createElement('canvas');
  const context = canvas.getContext('webgl2', { alpha: true, antialias: true, depth: true });
  if (!context) throw new ViewerUnavailable('WebGL 不可用。仍可切换静态视角与查看模块说明。');
  const [THREE, { OrbitControls }, { GLTFLoader }] = await Promise.all([
    import('./vendor/three.module.min.js'),
    import('./vendor/OrbitControls.js'),
    import('./vendor/GLTFLoader.js'),
  ]);
  let renderer;
  try {
    renderer = new THREE.WebGLRenderer({ canvas, context, alpha: true, antialias: true });
  } catch (error) {
    throw new ViewerUnavailable('WebGL 初始化失败。仍可切换静态视角与查看模块说明。', { cause: error });
  }
  renderer.setClearColor(0xffffff, 0);
  renderer.setPixelRatio(Math.min(window.devicePixelRatio || 1, 2));
  renderer.outputColorSpace = THREE.SRGBColorSpace;

  const scene = new THREE.Scene();
  scene.add(new THREE.HemisphereLight(0xfffaf1, 0x495d69, 2.05));
  const key = new THREE.DirectionalLight(0xfff8e8, 2.2);
  key.position.set(3, 6, 4);
  const fill = new THREE.DirectionalLight(0xe5effd, 1.35);
  fill.position.set(-4, 2, -3);
  scene.add(key, fill);
  renderer.toneMapping = THREE.ACESFilmicToneMapping;
  renderer.toneMappingExposure = 1.06;

  const manager = new THREE.LoadingManager();
  manager.setURLModifier((url) => {
    const target = new URL(url, assets);
    if (target.protocol === 'blob:' || target.protocol === 'data:' || target.href.startsWith(assets.href)) return target.href;
    throw new Error('External GLB resource not allowed');
  });
  let model;
  try {
    const response = await fetch(assetUrl(manifest.model), { signal: AbortSignal.timeout(45000) });
    if (!response.ok) throw new Error('GLB HTTP ' + response.status);
    const gltf = await new GLTFLoader(manager).parseAsync(await response.arrayBuffer(), assets.href);
    model = gltf.scene;
  } catch (error) {
    renderer.dispose();
    renderer.forceContextLoss();
    throw error;
  }
  scene.add(model);
  model.updateMatrixWorld(true);

  const locations = new Map();
  const meshes = [];
  const definitions = new Map();
  function material(color, selected = false) {
    const value = new THREE.MeshStandardMaterial({
      color, roughness: .75, metalness: .16, side: THREE.DoubleSide,
    });
    if (selected) {
      value.emissive.copy(value.color);
      value.emissiveIntensity = .16;
    }
    return value;
  }
  const neutral = material('#a4a9a6');
  const ungrouped = material('#7a8b8e');
  for (const module of modules.values()) {
    const color = new THREE.Color(module.color);
    definitions.set(module.id, {
      base: material(color), active: material(color, true),
    });
  }
  model.traverse((object) => {
    if (modules.has(object.name)) {
      if (locations.has(object.name)) throw new Error('Duplicate GLB module: ' + object.name);
      locations.set(object.name, object);
    }
    if (!object.isMesh) return;
    let parent = object;
    while (parent && !modules.has(parent.name)) parent = parent.parent;
    const id = parent?.name || '';
    // Module color is authoritative; preserve mesh geometry and its GLB world transform.
    meshes.push({ node: object, id, tint: definitions.get(id) });
  });
  const found = new Set(meshes.map(mesh => mesh.id));
  if (!meshes.length || Array.from(modules.keys()).some(id => !locations.has(id) || !found.has(id))) {
    renderer.dispose();
    renderer.forceContextLoss();
    throw new Error('GLB does not match scene module names');
  }

  const allBounds = toBox(manifest.bounds);
  const allSpans = allBounds.getSize(new THREE.Vector3());
  const diameter = allSpans.length();
  const assemblyCenter = allBounds.getCenter(new THREE.Vector3());
  const explodedBounds = new THREE.Box3();
  const axisOffsets = [
    [0, 0, -1], [0, 0, 1], [-1, 0, 0], [1, 0, 0], [0, -1, 0], [0, 1, 0],
  ];
  // Prefer each module's radial direction. Keep almost-central roots on stable distinct axes.
  const separation = new Map();
  const radialTiers = [];
  const centerLimit = diameter * .055;
  const findTier = (direction) => radialTiers.find(tier => tier.direction.dot(direction) >= .94);
  for (const module of modules.values()) {
    const node = locations.get(module.id);
    const bounds = toBox(module.bounds);
    const relative = bounds.getCenter(new THREE.Vector3()).sub(assemblyCenter);
    const radius = relative.length();
    const direction = radius > centerLimit ? relative.normalize() : new THREE.Vector3(...axisOffsets[
      [...module.id].reduce((hash, char) => (Math.imul(hash, 31) + char.charCodeAt(0)) >>> 0, 0) % axisOffsets.length
    ]);
    separation.set(module.id, { node, bounds, radius, direction });
  }
  // Spread modules on nearly parallel rays by radius instead of moving them as a block.
  // The additional tier distance is capped so broad modules remain in the overall frame.
  const inverseParent = new THREE.Matrix3();
  for (const entry of [...separation.values()].sort((a, b) => a.radius - b.radius)) {
    const { node, bounds, direction, radius } = entry;
    let cluster = findTier(direction);
    if (!cluster) {
      cluster = { direction, count: 0 };
      radialTiers.push(cluster);
    }
    const tier = Math.min(cluster.count++, 3);
    const span = Math.min(1, bounds.getSize(new THREE.Vector3()).length() / diameter);
    const distance = diameter * (.14 + .10 * (1 - span) + .05 * Math.min(1, radius / (diameter * .28)) + .06 * tier);
    entry.worldOffset = direction.clone().multiplyScalar(distance);
    entry.displayBounds = bounds.clone();
    // World displacement is a vector, so only invert the parent's linear transform.
    inverseParent.setFromMatrix4(node.parent.matrixWorld).invert();
    entry.localOffset = entry.worldOffset.clone().applyMatrix3(inverseParent);
    entry.origin = node.position.clone();
    entry.matrix = node.matrixAutoUpdate ? null : node.matrix.clone();
  }
  const viewAxes = [
    [new THREE.Vector3(1, 0, 0), byId('axis-x-line'), byId('axis-x-text')],
    [new THREE.Vector3(0, 1, 0), byId('axis-y-line'), byId('axis-y-text')],
    [new THREE.Vector3(0, 0, 1), byId('axis-z-line'), byId('axis-z-text')],
  ];
  const camera = new THREE.OrthographicCamera(-1, 1, 1, -1, diameter * .001, diameter * 32);
  const invCameraRotation = new THREE.Quaternion();
  const projected = new THREE.Vector3();
  const fadePoint = ui.point;
  const focusMaterial = new THREE.LineBasicMaterial({ color: '#214c48', depthTest: false, depthWrite: false, transparent: true, opacity: .58 });
  const focusCorners = new THREE.LineSegments(new THREE.BufferGeometry(), focusMaterial);
  focusCorners.renderOrder = 4;
  focusCorners.visible = false;
  scene.add(focusCorners);

  let controls;
  let applying = false;
  let onScreen = true;
  let selectedBounds = null;
  let previousSelection = null;
  let renderedExplosion = 0;
  // The URL owns the intended endpoint; only the renderer owns intermediate positions.
  let explosionPlayback = null;
  let lost = false;
  let frame = 0;
  let width = 0;
  let height = 0;
  canvas.tabIndex = 0;
  canvas.setAttribute('aria-label', '三维模型。方向键旋转，加减键缩放。');
  canvas.setAttribute('aria-describedby', 'viewer-tip');
  ui.target.replaceChildren(canvas);

  function toBox(bounds) {
    return new THREE.Box3(new THREE.Vector3(...bounds.min), new THREE.Vector3(...bounds.max));
  }

  function corners(box) {
    return [box.min.x, box.max.x].flatMap(x => [box.min.y, box.max.y].flatMap(y =>
      [box.min.z, box.max.z].map(z => new THREE.Vector3(x, y, z))));
  }

  function visibleBounds() {
    return current.isolate && selectedBounds ? selectedBounds : renderedExplosion ? explodedBounds : allBounds;
  }

  function updateFrustum() {
    if (!width || !height) return;
    const expanded = renderedExplosion > 0 && !current.isolate;
    const aspect = width / height;
    const direction = camera.position.clone().sub(controls.target).normalize();
    const right = new THREE.Vector3().crossVectors(camera.up, direction).normalize();
    const up = new THREE.Vector3().crossVectors(direction, right);
    const center = controls.target;
    // Project each box analytically to avoid allocating all eight corners for every animation frame.
    const project = (box, axis) => {
      const x = (box.min.x + box.max.x) / 2 - center.x;
      const y = (box.min.y + box.max.y) / 2 - center.y;
      const z = (box.min.z + box.max.z) / 2 - center.z;
      const mean = x * axis.x + y * axis.y + z * axis.z;
      const radius = ((box.max.x - box.min.x) * Math.abs(axis.x) + (box.max.y - box.min.y) * Math.abs(axis.y)
        + (box.max.z - box.min.z) * Math.abs(axis.z)) / 2;
      return [mean - radius, mean + radius];
    };
    const reference = expanded ? allBounds : visibleBounds();
    let [minX, maxX] = project(reference, right);
    let [minY, maxY] = project(reference, up);
    if (expanded) {
      let left = Infinity, rightEdge = -Infinity, bottom = Infinity, top = -Infinity;
      for (const { displayBounds } of separation.values()) {
        const [x0, x1] = project(displayBounds, right);
        const [y0, y1] = project(displayBounds, up);
        left = Math.min(left, x0);
        rightEdge = Math.max(rightEdge, x1);
        bottom = Math.min(bottom, y0);
        top = Math.max(top, y1);
      }
      // Blend ordinary and tight framing near zero so the first moving frame doesn't jump.
      const blend = Math.min(1, renderedExplosion / 22);
      minX = Math.min(left, THREE.MathUtils.lerp(minX, left, blend));
      maxX = Math.max(rightEdge, THREE.MathUtils.lerp(maxX, rightEdge, blend));
      minY = Math.min(bottom, THREE.MathUtils.lerp(minY, bottom, blend));
      maxY = Math.max(top, THREE.MathUtils.lerp(maxY, top, blend));
    }
    let halfWidth = Math.max(-minX, maxX);
    let halfHeight = Math.max(-minY, maxY);
    let padding = width <= 570 ? 1.11 : 1.16;
    if (expanded) {
      // Center the projected union, not the projection of a single enclosing world box.
      const shift = right.multiplyScalar((minX + maxX) / 2).addScaledVector(up, (minY + maxY) / 2);
      camera.position.add(shift);
      controls.target.add(shift);
      halfWidth = (maxX - minX) / 2;
      halfHeight = (maxY - minY) / 2;
      if (width > 570) padding = THREE.MathUtils.lerp(padding, 1.08, Math.min(1, renderedExplosion / 22));
    }
    const span = Math.max(halfWidth / aspect, halfHeight, diameter * .015) * padding;
    camera.left = -span * aspect;
    camera.right = span * aspect;
    camera.top = span;
    camera.bottom = -span;
    camera.updateProjectionMatrix();
  }

  function fitView() {
    const view = views.get(current.view);
    const direction = new THREE.Vector3(...view.direction).normalize();
    const pivot = visibleBounds().getCenter(new THREE.Vector3());
    applying = true;
    controls?.dispose();
    camera.up.set(...view.up).normalize();
    camera.position.copy(pivot).addScaledVector(direction, diameter * 2.5);
    camera.zoom = 1;
    controls = new OrbitControls(camera, canvas);
    controls.target.copy(pivot);
    controls.enableDamping = false;
    controls.enablePan = false;
    controls.rotateSpeed = .68;
    controls.enableZoom = true;
    controls.zoomSpeed = .8;
    controls.minZoom = .48;
    controls.maxZoom = 13;
    controls.update();
    updateFrustum();
    controls.addEventListener('change', () => {
      if (!applying && !freeView) {
        freeView = true;
        updateCameraLabels();
      }
      requestDraw();
    });
    applying = false;
  }

  function updateExplosion(percent) {
    if (renderedExplosion === percent) return false;
    renderedExplosion = percent;
    const strength = percent / 100;
    explodedBounds.makeEmpty();
    for (const { node, bounds, displayBounds, worldOffset, localOffset, origin, matrix } of separation.values()) {
      node.position.copy(origin).addScaledVector(localOffset, strength);
      if (matrix) {
        node.matrix.copy(matrix);
        node.matrix.elements[12] += localOffset.x * strength;
        node.matrix.elements[13] += localOffset.y * strength;
        node.matrix.elements[14] += localOffset.z * strength;
        node.matrixWorldNeedsUpdate = true;
      }
      displayBounds.copy(bounds).translate(worldOffset.clone().multiplyScalar(strength));
      explodedBounds.union(displayBounds);
    }
    positionFocusCorners();
    updateExplosionReadout(percent);
    return true;
  }

  function positionFocusCorners() {
    const entry = separation.get(current.module);
    if (entry) focusCorners.position.copy(entry.worldOffset).multiplyScalar(renderedExplosion / 100);
  }

  function canDraw() {
    return !lost && onScreen && !document.hidden && width > 0 && height > 0;
  }

  function setExplosionMode(mode) {
    if (mode === 'keep') return false;
    const to = current.explosion;
    const from = renderedExplosion;
    if (mode === 'animate' && !motion.matches && canDraw() && to !== from) {
      const duration = (to > from ? 740 : 500) * Math.sqrt(Math.abs(to - from) / 100);
      explosionPlayback = { from, to, duration: Math.max(120, duration), start: null };
      return false;
    }
    explosionPlayback = null;
    return updateExplosion(to);
  }

  function advanceExplosion(timestamp) {
    if (!explosionPlayback) return;
    const playback = explosionPlayback;
    playback.start ??= timestamp;
    const progress = Math.min(1, (timestamp - playback.start) / playback.duration);
    const eased = progress * progress * (3 - 2 * progress);
    const percent = progress === 1 ? playback.to : playback.from + (playback.to - playback.from) * eased;
    if (progress === 1) explosionPlayback = null;
    if (updateExplosion(percent)) followExplosionBounds();
  }

  function stopHiddenPlayback() {
    if (frame) {
      cancelAnimationFrame(frame);
      frame = 0;
    }
    if (explosionPlayback && setExplosionMode('direct') && controls) followExplosionBounds();
  }

  function onVisibilityChange() {
    if (canDraw()) requestDraw();
    else stopHiddenPlayback();
  }

  function onMotionChange() {
    if (motion.matches && explosionPlayback) {
      if (setExplosionMode('direct') && controls) followExplosionBounds();
      requestDraw();
    }
  }

  function followExplosionBounds() {
    const center = visibleBounds().getCenter(new THREE.Vector3());
    camera.position.add(center.clone().sub(controls.target));
    controls.target.copy(center);
    if (!freeView) camera.zoom = 1;
    updateFrustum();
  }

  function updateAxis() {
    invCameraRotation.copy(camera.quaternion).invert();
    for (const [axis, line, label] of viewAxes) {
      projected.copy(axis).applyQuaternion(invCameraRotation);
      const direct = Math.hypot(projected.x, projected.y) < .12;
      const x = projected.x;
      const y = -projected.y;
      const anchorX = direct ? 0 : x * 40;
      const anchorY = direct ? 14 : y * 34 + (Math.abs(y) < .2 ? -8 : 0);
      line.setAttribute('x2', String(47 + x * 27));
      line.setAttribute('y2', String(43 + y * 27));
      label.setAttribute('x', String(47 + anchorX));
      label.setAttribute('y', String(43 + anchorY));
      label.setAttribute('text-anchor', anchorX < -7 ? 'start' : anchorX > 7 ? 'end' : 'middle');
    }
  }

  function updateFocus() {
    if (!selectedBounds || current.isolate) {
      fadePoint.hidden = true;
      return;
    }
    selectedBounds.getCenter(projected).project(camera);
    const visible = Math.abs(projected.x) < .94 && Math.abs(projected.y) < .94 && Math.abs(projected.z) < 1;
    fadePoint.hidden = !visible;
    if (visible) {
      fadePoint.style.left = ((projected.x / 2 + .5) * 100).toFixed(3) + '%';
      fadePoint.style.top = ((.5 - projected.y / 2) * 100).toFixed(3) + '%';
    }
  }

  function fail(reason) {
    if (lost) return;
    lost = true;
    cancelAnimationFrame(frame);
    explosionPlayback = null;
    controls?.dispose();
    observer.disconnect();
    resizeObserver.disconnect();
    document.removeEventListener('visibilitychange', onVisibilityChange);
    motion.removeEventListener('change', onMotionChange);
    renderer.dispose();
    viewEngine = undefined;
    canvas.remove();
    setDisplay('static', reason);
  }

  function requestDraw() {
    if (frame || !canDraw()) return;
    frame = requestAnimationFrame((timestamp) => {
      frame = 0;
      if (!canDraw()) {
        stopHiddenPlayback();
        return;
      }
      try {
        advanceExplosion(timestamp);
        renderer.render(scene, camera);
        updateAxis();
        updateFocus();
        if (explosionPlayback) requestDraw();
      } catch (error) {
        console.error('机械模型绘制失败', error);
        fail('三维绘制失败。仍可切换静态视角与查看模块说明。');
      }
    });
  }

  const observer = new IntersectionObserver(([entry]) => {
    onScreen = entry.isIntersecting;
    onVisibilityChange();
  });
  observer.observe(ui.stage);
  const resizeObserver = new ResizeObserver(() => {
    width = ui.target.clientWidth;
    height = ui.target.clientHeight;
    if (!width || !height) {
      stopHiddenPlayback();
      return;
    }
    if (!controls) return;
    renderer.setPixelRatio(Math.min(window.devicePixelRatio || 1, 2));
    renderer.setSize(width, height, false);
    updateFrustum();
    requestDraw();
  });
  resizeObserver.observe(ui.target);
  document.addEventListener('visibilitychange', onVisibilityChange);
  motion.addEventListener('change', onMotionChange);
  canvas.addEventListener('webglcontextlost', (event) => {
    event.preventDefault();
    fail('WebGL 已断开。仍可切换静态视角与查看模块说明。');
  });
  canvas.addEventListener('keydown', (event) => {
    if (!controls || lost || event.altKey || event.ctrlKey || event.metaKey) return;
    const angle = Math.PI / 18;
    switch (event.key) {
      case 'ArrowUp': controls.rotateUp(-angle); break;
      case 'ArrowDown': controls.rotateUp(angle); break;
      case 'ArrowLeft': controls.rotateLeft(angle); break;
      case 'ArrowRight': controls.rotateLeft(-angle); break;
      case '+': case '=': controls.dollyIn(.86); break;
      case '-': case '_': controls.dollyOut(.86); break;
      default: return;
    }
    event.preventDefault();
  });

  return {
    get explosionStrength() { return renderedExplosion; },
    apply(refit = true, explosionMode = 'keep') {
      if (lost) return;
      const selection = modules.get(current.module);
      for (const { node, id, tint } of meshes) {
        node.visible = !current.isolate || id === current.module;
        node.material = selection ? (id === selection.id ? tint.active : neutral) : tint?.base || ungrouped;
      }
      const changedExplosion = setExplosionMode(explosionMode);
      const selected = selection && separation.get(selection.id);
      selectedBounds = selected?.displayBounds ?? null;
      focusCorners.visible = Boolean(selectedBounds && !current.isolate);
      if (selection?.id !== previousSelection) {
        previousSelection = selection?.id;
        if (selected) {
          const box = selected.bounds.clone().expandByScalar(diameter * .006);
          const points = [];
          for (const start of corners(box)) {
            for (const axis of ['x', 'y', 'z']) {
              const end = start.clone();
              end[axis] = start[axis] === box.min[axis] ? box.max[axis] : box.min[axis];
              points.push(start, end.lerp(start, .79));
            }
          }
          focusCorners.geometry.dispose();
          focusCorners.geometry = new THREE.BufferGeometry().setFromPoints(points);
          positionFocusCorners();
        }
      }
      if (refit || !controls) fitView();
      else if (changedExplosion) followExplosionBounds();
      requestDraw();
    },
  };
}

async function boot() {
  setDisplay('loading', '正在读取版本与装配目录…');
  try {
    const response = await fetch(assetUrl('scene.json'), { signal: AbortSignal.timeout(15000) });
    if (!response.ok) throw new Error('Scene HTTP ' + response.status);
    manifest = validate(await response.json());
  } catch (error) {
    console.error('机械模型场景索引不可用', error);
    ui.catalogState.textContent = '无法读取模块目录。可重新加载页面，或下载 GLB 查看模型。';
    setDisplay('static', '场景索引不可用，正在显示静态总装图。');
    return;
  }
  populateIdentity();
  makeModuleButtons();
  makeViewButtons();
  current = readAddress();
  writeHistory('replaceState');
  setDisplay('loading', '正在加载三维模型…');
  try {
    viewEngine = await createModelViewer();
    setDisplay('live');
    viewEngine.apply(true, 'direct');
  } catch (error) {
    if (!(error instanceof ViewerUnavailable)) console.error('机械模型读取失败', error);
    setDisplay('static', error instanceof ViewerUnavailable ? error.message
      : '三维模型加载失败。仍可切换静态视角与查看模块说明。');
  }
}

boot();
