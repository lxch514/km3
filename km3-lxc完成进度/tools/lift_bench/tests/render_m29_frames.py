#!/usr/bin/env python3
"""Rasterize real application Grid output, explicitly labelled Fake state."""
import argparse
import json
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
from test_multi_ui import fixture, key
from tui import _display_width


def main():
    parser=argparse.ArgumentParser();parser.add_argument('--output',required=True,type=Path)
    args=parser.parse_args();args.output.mkdir(parents=True,exist_ok=True)
    font=ImageFont.truetype('/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc',20)
    mono=ImageFont.truetype('/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf',20)
    reports=[]
    for cols,rows in ((120,32),(80,24),(60,24),(60,20)):
        app,fake=fixture(ids={0:[1,2,3,4],1:[1,2,3,4]},size=(cols,rows))
        for k,m in fake.snapshots.items():
            m.state.position=120+k[1] if k[0]==0 else 18+k[1]
        key(app,'tab');key(app,'down');app.poll()
        app.motion_targets[(1,2)]=dict(absolute=20.5,value=20.5,relative=False,state='执行已提交')
        app.message='B / ID2 目标已受理；尚未确认到位。'
        frames=[('main',app.build().to_lines())]
        key(app,'p');app.editor='20.5';frames.append(('input',app.build().to_lines()))
        key(app,'esc');key(app,'tab');frames.append(('A',app.build().to_lines()))
        for name,lines in frames:
            assert len(lines)==rows and all(_display_width(line)==cols for line in lines)
            stem='%s-%dx%d' % (name,cols,rows)
            (args.output/(stem+'.txt')).write_text('\n'.join(lines)+'\n')
            image=Image.new('RGB',(cols*12+48,rows*28+104),'#edf1f5');d=ImageDraw.Draw(image)
            d.text((24,10),'实际应用Grid / Fake状态 / 非实机  %dx%d' % (cols,rows),font=font,fill='#203444')
            d.rectangle((16,66,cols*12+32,rows*28+92),fill='#111820')
            for row,line in enumerate(lines):
                x,y=24,72+row*28
                for ch in line:
                    d.text((x,y),ch,font=mono if ord(ch)<128 else font,fill='#e5eaf0')
                    x+=_display_width(ch)*12
            image.save(args.output/(stem+'.png'))
            reports.append(dict(file=stem,columns=cols,rows=rows,source='actual app.build Grid; FakeMulti cache',cell_widths_exact=True))
    (args.output/'grid-validation.json').write_text(json.dumps(reports,ensure_ascii=False,indent=2)+'\n')
    print(json.dumps(reports,ensure_ascii=False))


if __name__=='__main__':main()
