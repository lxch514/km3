// Non-sensitive semantic index. No raw part paths are copied into deployment assets.
export const definitions = {
  hoist: ['B', '吊装机构', '#ba704d', '爬绳器与滑动安装组件集中在上端；本组也含上下分布的导绳固定件，包络因此跨过机身中段。此图不作为吊点确认或安全吊装、承载的依据。'],
  brush: ['D', '滚刷机构', '#568f94', '机体下方相邻布置的滚刷及外罩。'],
  suction: ['E', '吸盘组件', '#5e9a80', '贴墙面上有明确名称的吸盘及其安装座。'],
  obstacle: ['F', '越障机构', '#9478a3', '机架上的四组越障组件，保留其安装和轮组位置。'],
  'stain-removal': ['G', '除渍机构', '#aa874f', 'CAD 中标为喷水除渍的组件，保留外形与安装位置。'],
  propulsion: ['H', '推进机构', '#697db1', '左右两端的推进器总装及明确标注的连接件。'],
  frame: ['A', '机架', '#75848d', '机身框架、盖板及明确归入机身的外部结构，不含另行识别的机构。'],
  controls: ['C', '主控', '#8e8770', '机身中的主控柜外部结构；设备内部件不在此模型中。'],
  other: ['—', '其他未归类件', '#889398', '原装配中保留但归属未确认的几何。'],
};

// Nearest explicit module overrides the encompassing structural branch.
export function classify(branch) {
  const top = branch[0] ?? '';
  const sub = branch[1] ?? '';
  if (/^ZZ07-B00|^(?:后)?导绳固定件/.test(top)) return 'hoist';
  if (/^(?:毛刷总装|毛刷外罩连接固定件)/.test(top)) return 'brush';
  if (/^ZZ07-G00/.test(top)) return 'stain-removal';
  if (/^推进器(?:组装|固定连接件)/.test(top)) return 'propulsion';
  if (/^ZZ07-A00-00/.test(top)) {
    if (/^ZZ07-F00/.test(sub)) return 'obstacle';
    if (/^吸盘组件/.test(sub)) return 'suction';
    if (/^主控:/.test(sub)) return 'controls';
    if (/^(?:ZZ07-A00-|顶盖|外敷件|前部固定板|后部固定板|主体框架组装|接头排)/.test(sub)) return 'frame';
  }
  return 'other';
}

export function omit(group, branch, maxSpan, size) {
  // Keep unknown geometry unless scale and an explicit detail name both support removal.
  if (group === 'controls' && !/^(?:控制柜(?:加强筋|固定件|盖子)|铝板|散热风扇)/.test(branch[2] ?? '')) return 'control-enclosure-only';
  if (/^(?:KM3-1标识牌|商标)/.test(branch[1] ?? '')) return 'identification-mark';
  const names = branch.slice(1).join(' / ');
  // Fine wheel coil packs; retain the ring, wheel supports, drive frame and relative layout.
  if (group === 'obstacle' && /1.2mm线径弹簧/.test(names) && maxSpan < .055 && size.filter(s=>s<.018).length>=1) return 'fine-wheel-spring';
  // Within the unnamed small slider imports keep large envelope members; repeated small fittings carry no verified semantic role.
  if (/^滑块1:/.test(branch[0] ?? '') && maxSpan <= .029) return 'small-slider-fitting';
  if (maxSpan <= .037 && /螺[钉栓母丝柱]|(?:^|[ /])(?:平垫|弹垫)|\bGB(?:818|9074)|\b(?:washer|screw|bolt)\b/i.test(names)) return 'named-fastener';
  if (maxSpan <= .017 && /滚动体|钢球|轴承|滚针|滚珠|挡圈|卡簧|弹簧|\b(?:oring|o-ring|bearing)\b/i.test(names)) return 'small-internal-detail';
  return null;
}

export const views = [
  ['iso', '轴测', '从贴墙面右上方观察整机。', [1, .72, 1.24], [0, 1, 0]],
  ['front', '正视', '由贴墙面（+Z）看向机体；画面上方为 +Y。', [0, 0, 1], [0, 1, 0]],
  ['back', '后视', '由背墙侧（−Z）看向机体；画面上方为 +Y。', [0, 0, -1], [0, 1, 0]],
  ['left', '左视', '由 −X 看向机体；画面上方为 +Y。', [-1, 0, 0], [0, 1, 0]],
  ['right', '右视', '由 +X 看向机体；画面上方为 +Y。', [1, 0, 0], [0, 1, 0]],
  ['top', '俯视', '由 +Y 向下观察；画面上方朝贴墙侧（+Z）。', [0, 1, 0], [0, 0, 1]],
  ['bottom', '仰视', '由 −Y 向上观察；画面上方朝贴墙侧（+Z）。', [0, -1, 0], [0, 0, 1]],
].map(([id, label, description, direction, up]) => ({id, label, description, direction, up, image: id + '.webp'}));
