#!/usr/bin/env python3
"""Static design artwork only. Does not import or invoke the bench application."""
from pathlib import Path
import json
import unicodedata
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent
CELL, LINE, PAD, CAP = 12, 26, 24, 66
BG, FG, MUTED = '#111820', '#e5eaf0', '#8593a2'
ACCENT, ERROR, SELECT = '#75c9e8', '#ffb499', '#213f50'
FONT = ImageFont.truetype('/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc', 20)
MONO = ImageFont.truetype('/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf', 20)
TITLE = ImageFont.truetype('/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc', 25)
SMALL = ImageFont.truetype('/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc', 18)

def width(s):
    return sum(0 if unicodedata.combining(c) else 2 if unicodedata.east_asian_width(c) in 'WF' else 1 for c in s)

def fit(s, n, right=False):
    assert width(s) <= n, (s, width(s), n)
    return (' '*(n-width(s))+s) if right else s+' '*(n-width(s))

class Frame:
    def __init__(self, name, cols, rows, caption):
        self.name, self.cols, self.rows, self.caption = name, cols, rows, caption
        self.lines = [' '*cols for _ in range(rows)]
        self.styles = {}
        self.overlay = None
    def put(self, row, s, style=None):
        self.lines[row] = fit(s, self.cols)
        if style: self.styles[row] = style
        return self
    def footer(self, msg, keys):
        self.put(self.rows-2, msg, 'status')
        self.put(self.rows-1, keys, 'muted')
        return self

DATA = [
    ('A / ID1', '120.00 mm', '0.00 mm/s', '失能', '无'),
    ('A / ID2', '118.50 mm', '2.00 mm/s', '运动中', '125.00 mm'),
    ('A / ID3', '121.20 mm', '0.00 mm/s', '保持', '121.20 mm'),
    ('A / ID4', '-- mm', '-- mm/s', '未连接', '无'),
    ('B / ID1', '20.00 度', '0.00 度/s', '保持', '20.00 度'),
    ('B / ID2', '20.00 度', '0.00 度/s', '执行中', '20.50 度'),
    ('B / ID3', '18.20 度', '0.00 度/s', '失能', '无'),
    ('B / ID4', '-- 度', '-- 度/s', '等待反馈', '无'),
]

def wide_table(frame, selected=5, group=False, error=False):
    header = '   '+fit('型号 / ID', 16)+fit('反馈位置', 22)+fit('反馈实速', 22)+fit('状态', 20)+('组目标' if group else '位置目标')
    frame.put(3, header, 'muted').put(4, '-'*116, 'muted')
    for i, (ident, pos, speed, status, goal) in enumerate(DATA):
        if group:
            goal = ['122.00 mm', '125.00 mm', '123.20 mm', '未选入', '-', '-', '-', '-'][i]
        if error and i == 5:
            status, goal = '目标被拒绝', '30.00 度 / 未执行'
        mark = '>' if i == selected else ' '
        membership = '*' if group and i in (0, 1, 2) else ' '
        frame.put(5+i, mark+membership+' '+fit(ident,16)+fit(pos,22,True)+fit(speed,22,True)+'  '+fit(status,18)+goal, 'selected' if i == selected else None)

def main():
    f=Frame('01-main-120x32',120,32,'推荐主屏 / 120 × 32 / 全部电机常驻')
    f.put(0,'机身抬降  /  单台                                      A 4台  |  B 4台', 'accent')
    f.put(1,'A PMP4010   B P65MAX-S                                  设计示例 / 非实测','muted')
    wide_table(f)
    f.put(14,'当前 B / ID2    原生位置','accent')
    f.put(16,'p 位置目标   20.50 度        r 相对目标        f/b 相对移动  +0.2 / -0.2 度')
    f.put(18,'增益         Kp 3.0   Kd 1.0  [设计示例]')
    f.put(19,'l 角度范围   [-180.0, 180.0] 度              a 步长 0.2 度')
    f.put(21,'e 使能       d 失能       m 机械零            v 清错并重新使能')
    f.put(22,'n 改ID：B暂缓；当前对象为 B / ID2','muted')
    f.put(24,'该模式无原生限速参数；反馈实速见上表。','muted')
    f.put(25,'上下选择所有电机  |  Tab 跳至另一型号  |  g 同型号组控制','muted')
    f.footer('目标已受理  |  B / ID2；尚未确认到位。','p/r 目标  |  i 完整诊断  |  ? 帮助  |  空格 全停  x 本台停  q 退出')
    return f

def input_frame():
    f=main(); f.name='02-input-120x32'; f.caption='输入态 / 背景与当前电机持续可见'
    f.put(10, f.lines[10].replace('执行中', '保持').replace('20.50 度', '20.00 度'))
    f.overlay=(27,15,68,[
        'B / ID2  /  原生位置目标',
        '',
        '当前反馈 20.00 度',
        '绝对目标 [ 20.50_              ] 度',
        '相对当前位置 +0.50 度',
        '',
        'Enter 提交执行    Esc 取消',
        '本次只提交最终位置目标，不承诺恒速或用时。',
    ])
    f.footer('输入锁定 B / ID2；上下与 Tab 不切换对象。','Enter 执行  |  Esc 取消  |  空格 全停  x 本台停  q 退出')
    return f

def group():
    f=Frame('03-group-120x32',120,32,'同型号组控制 / 同一表中逐台编辑，一次 R 启动')
    f.put(0,'机身抬降  /  A同型号组                                      已选 3 / 4台','accent')
    f.put(1,'A PMP4010   B P65MAX-S                                      设计示例 / 非实测','muted')
    wide_table(f,selected=1,group=True)
    f.put(14,'当前 A / ID2    * 已选入A组','accent')
    f.put(16,'p 组目标 125.00 mm     r 相对目标     Enter 仅保存本台草稿')
    f.put(18,'s 速度 2.0 mm/s         t 加速度 50.0 / 减速度 50.0 mm/s^2')
    f.put(19,'l 软件范围 [-20.0, 300.0] mm          a 步长 0.1 mm')
    f.put(20,'c 比例 10.0 mm/转  [设计示例；采用本台有效参数]')
    f.put(22,'j 选入/移出当前台       上下 逐台编辑       R 启动A组','accent')
    f.put(24,'本次启动：A / ID1、ID2、ID3；B不参与。','muted')
    f.put(25,'各台目标与结果独立；一键组启动不代表机械同步。','muted')
    f.footer('草稿已保存  |  A组3台目标完整，尚未启动。','r/p 编辑目标  |  R 启动  g 返回单台  |  ? 帮助  |  空格 全停  x 本台停  q 退出')
    return f

def compact(cols):
    f=Frame(f'0{4 if cols==80 else 5}-main-{cols}x24',cols,24,f'{cols} × 24 / 单列，不隐藏全部电机')
    f.put(0,'机身抬降 / 单台   A 4台 B 4台','accent')
    f.put(1,'设计示例 / 非实测','muted')
    if cols ==80:
        f.put(3,'   型号/ID       反馈位置        反馈实速         状态','muted')
        sizes=(13,18,20)
    else:
        f.put(3,'   电机       位置           实速          状态','muted')
        sizes=(10,15,16)
    for i,(ident,pos,speed,status,goal) in enumerate(DATA):
        selected=i==(1 if cols==80 else 5)
        f.put(4+i,('>  ' if selected else '   ')+fit(ident,sizes[0])+fit(pos,sizes[1],True)+fit(speed,sizes[2],True)+'  '+status,'selected' if selected else None)
    if cols==80:
        f.put(13,'当前 A / ID2    位置目标 125.00 mm','accent')
        f.put(14,'s 速度 2.0 mm/s   t 加/减速 50/50 mm/s^2')
        f.put(15,'l 范围 [-20,300] mm   c 比例 10.0 mm/转')
        f.put(16,'a 步长 0.1 mm   f/b 相对移动')
        f.put(18,'r/p 目标  e 使能  d 失能  m 机械零  n 改ID')
        f.put(19,'上下选台  Tab切型号  g组控  i诊断  ?帮助','muted')
        f.footer('运动中 | A / ID2；反馈实速 2.00 mm/s。','空格 全停  |  x 本台停  |  q 退出  |  ? 帮助')
    else:
        f.put(13,'当前 B / ID2  原生位置','accent')
        f.put(14,'p 目标 20.50 度  r 相对目标')
        f.put(15,'增益 Kp3.0 Kd1.0 [设计示例]')
        f.put(16,'l 范围 [-180,180] 度  a 步长0.2度')
        f.put(17,'f/b 相对移动  e 使能  d 失能  m 机械零')
        f.put(18,'上下选台 Tab切型号 g组控 i诊断 ?帮助','muted')
        f.put(19,'该模式无原生限速参数。','muted')
        f.footer('执行中 | B / ID2；尚未确认到位。','空格 全停 | x 本台停 | q 退出 | ? 帮助')
    return f

def error():
    f=main(); f.name='06-error-120x32'; f.caption='错误态 / 原因与下一步留在当前对象下'
    wide_table(f,error=True)
    f.put(16,'p 位置目标   30.00 度 / 被拒绝，未执行      当前反馈 20.00 度')
    f.put(18,'增益         Kp 500.0   Kd 1.0  [错误态设计示例]')
    f.put(24,'目标被拒绝：预测扭矩超过主机约束 2.1 N*m；请调整目标或Kp。','error')
    f.put(25,'未发送该目标，不自动重试；i 查看完整预测值与原始错误。','muted')
    f.footer('B / ID2 目标被拒绝  |  输入内容保留，需手动修改后重新提交。','p 修改目标  |  i 诊断  ? 帮助  |  空格 全停  x 本台停  q 退出')
    return f

def draw_cells(draw, xy, s, fill=FG):
    x,y=xy
    for ch in s:
        w=width(ch)
        font=MONO if ord(ch)<128 else FONT
        draw.text((x,y),ch,font=font,fill=fill)
        x+=w*CELL

def render(f):
    image=Image.new('RGB',(f.cols*CELL+PAD*2,f.rows*LINE+PAD*2+CAP),'#f0f3f5')
    d=ImageDraw.Draw(image)
    d.text((PAD,12),f.caption,font=TITLE,fill='#223546')
    ox,oy=PAD,CAP+PAD
    d.rectangle((ox-8,oy-8,ox+f.cols*CELL+8,oy+f.rows*LINE+8),fill=BG)
    for row,s in enumerate(f.lines):
        style=f.styles.get(row)
        color={'muted':MUTED,'accent':ACCENT,'error':ERROR,'status':FG}.get(style,FG)
        if style in ('selected','status'):
            d.rectangle((ox,oy+row*LINE,ox+f.cols*CELL-1,oy+(row+1)*LINE-1),fill=SELECT if style=='selected' else '#1c2732')
        draw_cells(d,(ox,oy+row*LINE),s,color)
    if f.overlay:
        col,row,cols,lines=f.overlay
        x,y=ox+col*CELL,oy+row*LINE
        d.rectangle((x,y,x+cols*CELL,y+(len(lines)+2)*LINE),fill='#1b2a37',outline=ACCENT,width=2)
        for k,s in enumerate(lines):
            assert width(s)<=cols-4
            draw_cells(d,(x+2*CELL,y+(k+1)*LINE),s,ACCENT if k==0 else FG)
    image.save(ROOT/(f.name+'.png'))
    (ROOT/(f.name+'.txt')).write_text('\n'.join(f.lines)+'\n',encoding='utf-8')
    return image

if __name__=='__main__':
    frames=[main(),input_frame(),group(),compact(80),compact(60),error()]
    images={f.name:render(f) for f in frames}
    # Contact sheet is for navigation; individual PNGs preserve the full cell grid.
    contact=Image.new('RGB',(2100,1460),'#f0f3f5')
    d=ImageDraw.Draw(contact)
    d.text((28,16),'M29 推荐稿 / 全表常驻 → 选一台 → 按键输入 → Enter',font=TITLE,fill='#223546')
    for name,x,y in [('01-main-120x32',20,70),('02-input-120x32',1060,70),('03-group-120x32',20,760),('06-error-120x32',1060,760)]:
        im=images[name].copy(); im.thumbnail((1020,670),Image.LANCZOS); contact.paste(im,(x,y))
    contact.save(ROOT/'00-overview.png')
    a,b=images['04-main-80x24'],images['05-main-60x24']
    responsive=Image.new('RGB',(a.width+b.width+36,max(a.height,b.height)+70),'#f0f3f5')
    d=ImageDraw.Draw(responsive)
    d.text((24,12),'响应式 / 80列与60列均保留8台实时表；底部固定两行',font=TITLE,fill='#223546')
    responsive.paste(a,(0,70)); responsive.paste(b,(a.width+36,70)); responsive.save(ROOT/'07-responsive.png')
    report=[]
    for f in frames:
        assert len(f.lines)==f.rows
        assert all(width(s)==f.cols for s in f.lines)
        nonblank=sum(c!=' ' for line in f.lines for c in line)
        # Conservative surface occupation: entire static title/header/help/footer rows,
        # including their internal spaces; selected-object values excluded.
        chrome_rows={0,1,3,f.rows-1}
        if f.cols == 120:  # Only wide_table has a separator at row 4.
            chrome_rows.add(4)
        chrome=sum(width(f.lines[r].rstrip()) for r in chrome_rows)
        report.append({'frame':f.name,'columns':f.cols,'rows':f.rows,'max_cell_width':max(map(width,f.lines)),
            'line_count':len(f.lines),'full_width_lines':True,'static_chrome_cells':chrome,
            'screen_cells':f.cols*f.rows,'static_chrome_pct':round(chrome/(f.cols*f.rows)*100,1),
            'border_depth':1 if f.overlay else 0})
    (ROOT/'grid-validation.json').write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n')
    print(json.dumps(report,ensure_ascii=False,indent=2))
