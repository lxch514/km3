#!/usr/bin/env python3
"""Static TUI design pictures; no product imports, SDK, IO or device control."""
from pathlib import Path
import json
import unicodedata
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent
CELL, LINE, PAD, CAP = 12, 28, 24, 68
BG, FG, MUTED, ACCENT = '#111820', '#e5eaf0', '#8393a2', '#75c9e8'
FONT = ImageFont.truetype('/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc',20)
MONO = ImageFont.truetype('/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf',20)
TITLE = ImageFont.truetype('/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc',25)

def width(s):
    return sum(0 if unicodedata.combining(c) else 2 if unicodedata.east_asian_width(c) in 'WF' else 1 for c in s)

def fit(s,n,right=False):
    assert width(s)<=n,(s,width(s),n)
    return ' '*(n-width(s))+s if right else s+' '*(n-width(s))

class Frame:
    def __init__(self,name,cols,rows,caption):
        self.name,self.cols,self.rows,self.caption=name,cols,rows,caption
        self.lines=[' '*cols for _ in range(rows)]
        self.styles={}
    def put(self,row,s,style=None):
        self.lines[row]=fit(s,self.cols)
        if style:self.styles[row]=style

def param(label,value,key=''):
    return fit(label,10)+fit(value,25)+fit(key,8)

def control(model='B'):
    f=Frame('08-control-detail' if model=='B' else '09-control-A-detail',120,13,
            f'{model} 当前台控制区 / 120列 / 设计示例，非实测')
    f.put(0,f'{model} / ID2  '+('原生位置' if model=='B' else '位置控制')+'                              执行中  |  尚未确认到位','accent')
    unit='度' if model=='B' else 'mm'
    labels=('当前角度','目标角度') if model=='B' else ('当前位置','目标位置')
    values=('20.00','20.50') if model=='B' else ('118.50','125.00')
    left={2:'位置',4:fit(labels[0],12)+values[0]+' '+unit,
          5:fit(labels[1],12)+values[1]+' '+unit,
          8:'[p] 绝对目标  [r] 相对目标',10:'[f] 正向      [b] 反向'}
    middle={2:'参数'}
    if model=='B':
        for row,vals in enumerate([('范围','[-180.0,180.0] 度','[l]'),('步长','0.2 度','[a]'),('Kp','3.0',''),('Kd','1.0','')],4):
            middle[row]=param(*vals)
    else:
        for row,vals in enumerate([('速度','2.0 mm/s','[s]'),('加速度','50.0 mm/s^2','[t]'),('减速度','50.0 mm/s^2','[t]'),
                                  ('比例','10.0 mm/转','[c]'),('范围','[-20.0,300.0] mm','[l]'),('步长','0.1 mm','[a]')],4):
            middle[row]=param(*vals)
    right={2:'设备操作',4:'[e] 使能',5:'[d] 失能',7:'[v] '+('清错并重新使能' if model=='B' else '手动清错'),9:'[m] 机械零'}
    if model=='A':right[10]='[n] 改ID'
    for row in range(2,12):
        f.put(row,fit(left.get(row,''),37)+' | '+fit(middle.get(row,''),43)+' | '+fit(right.get(row,''),34),'heading' if row==2 else None)
    return f

DATA=[('A / ID1','120.00 mm','0.00 mm/s','失能','无'),('A / ID2','118.50 mm','2.00 mm/s','运动中','125.00 mm'),
      ('A / ID3','121.20 mm','0.00 mm/s','保持','121.20 mm'),('A / ID4','-- mm','-- mm/s','未连接','无'),
      ('B / ID1','20.00 度','0.00 度/s','保持','20.00 度'),('B / ID2','20.00 度','0.00 度/s','执行中','20.50 度'),
      ('B / ID3','18.20 度','0.00 度/s','失能','无'),('B / ID4','-- 度','-- 度/s','等待反馈','无')]

def main():
    f=Frame('01-main-120x32',120,32,'M29 v2 / 主屏120 × 32 / 设计示例，非实测')
    f.put(0,'机身抬降 / 单台                                            A 4台 | B 4台','accent')
    f.put(1,'A PMP4010   B P65MAX-S','muted')
    f.put(3,'   '+fit('型号 / ID',16)+fit('反馈位置',22)+fit('反馈实速',22)+fit('状态',20)+'位置目标','muted')
    f.put(4,'-'*116,'muted')
    for i,(identity,pos,speed,state,target) in enumerate(DATA):
        f.put(5+i,('>  ' if i==5 else '   ')+fit(identity,16)+fit(pos,22,True)+fit(speed,22,True)+'  '+fit(state,18)+target,'selected' if i==5 else None)
    local=control()
    for i,s in enumerate(local.lines):f.put(15+i,s,local.styles.get(i))
    f.put(30,'B / ID2 目标已受理；尚未确认到位。','status')
    f.put(31,'上下选台  Tab切型号  g组控  i诊断  ?帮助  |  空格全停  x本台停  q退出','muted')
    return f

def narrow(cols):
    f=Frame(f'control-{cols}',cols,18,f'{cols}列控制区 / 上下分组 / 设计示例')
    f.put(0,'B / ID2  原生位置  |  执行中','accent')
    f.put(2,'位置','heading')
    f.put(3,'当前角度    20.00 度      目标角度    20.50 度')
    f.put(4,'[p] 绝对目标  [r] 相对目标  [f] 正向  [b] 反向')
    f.put(6,'参数','heading')
    for i,vals in enumerate([('范围','[-180.0,180.0] 度','[l]'),('步长','0.2 度','[a]'),('Kp','3.0',''),('Kd','1.0','')],7):
        f.put(i,param(*vals))
    f.put(12,'设备操作','heading')
    f.put(13,'[e] 使能          [d] 失能')
    f.put(14,'[v] 清错并重新使能')
    f.put(15,'[m] 机械零')
    return f

def draw_cells(draw,x,y,text,color):
    for c in text:
        draw.text((x,y),c,font=MONO if ord(c)<128 else FONT,fill=color)
        x+=width(c)*CELL

def render(f):
    image=Image.new('RGB',(f.cols*CELL+2*PAD,f.rows*LINE+2*PAD+CAP),'#f0f3f5')
    d=ImageDraw.Draw(image)
    d.text((PAD,12),f.caption,font=TITLE,fill='#223546')
    ox,oy=PAD,PAD+CAP
    d.rectangle((ox-8,oy-8,ox+f.cols*CELL+8,oy+f.rows*LINE+8),fill=BG)
    for row,text in enumerate(f.lines):
        style=f.styles.get(row)
        if style in ('selected','status'):d.rectangle((ox,oy+row*LINE,ox+f.cols*CELL-1,oy+(row+1)*LINE-1),fill='#213f50' if style=='selected' else '#1c2732')
        draw_cells(d,ox,oy+row*LINE,text,ACCENT if style in ('accent','heading') else MUTED if style=='muted' else FG)
    image.save(ROOT/(f.name+'.png'))
    (ROOT/(f.name+'.txt')).write_text('\n'.join(f.lines)+'\n')
    return image

if __name__=='__main__':
    frames=[control(),control('A'),main(),narrow(80),narrow(60)]
    images={f.name:render(f) for f in frames}
    a,b=images['control-80'],images['control-60']
    sheet=Image.new('RGB',(a.width+b.width+36,max(a.height,b.height)+68),'#f0f3f5')
    d=ImageDraw.Draw(sheet);d.text((24,12),'窄屏控制区 / 先位置，再参数，再设备操作',font=TITLE,fill='#223546')
    sheet.paste(a,(0,68));sheet.paste(b,(a.width+36,68));sheet.save(ROOT/'07-responsive-control.png')
    checks=[]
    for f in frames:
        assert len(f.lines)==f.rows
        assert all(width(s)==f.cols for s in f.lines)
        checks.append({'frame':f.name,'columns':f.cols,'rows':f.rows,'all_lines_exact_cell_width':True})
    (ROOT/'grid-validation.json').write_text(json.dumps(checks,ensure_ascii=False,indent=2)+'\n')
    print(json.dumps(checks,ensure_ascii=False))
