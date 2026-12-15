#!/usr/bin/env python3
"""Verify the public semantic scene against the actual vertex/index payload and static views."""
import argparse
import json
from math import hypot, isfinite
from pathlib import Path
import re
from PIL import Image
from render import unpack_glb, vertices


def validate(assets):
    scene = json.loads((assets / 'scene.json').read_text(encoding='utf8'))
    assert scene['modelId'] == 'ZZ07-Z00-00' and scene['schemaVersion'] == 1
    assert re.fullmatch('[a-f0-9]{64}', scene['source']['sha256'])
    assert scene['coordinateSystem'] == {'unit': 'm', 'up': '+Y', 'wall': '+Z', 'width': '+X'}
    assert scene['model'] == 'model.glb' and scene['fallback'] == 'iso.webp'
    glb = assets / scene['model']
    doc, payload = unpack_glb(glb)
    assert set(doc) == {'asset', 'extensionsUsed', 'extensionsRequired', 'scene', 'scenes', 'nodes', 'meshes', 'materials', 'accessors', 'bufferViews', 'buffers'}
    assert doc['extensionsRequired'] == doc['extensionsUsed'] == ['KHR_mesh_quantization']
    assert doc['buffers'] == [{'byteLength': len(payload)}]
    assert doc['scenes'] == [{'nodes': list(range(len(scene['modules'])))}] and doc['scene'] == 0
    assert len(doc['nodes']) == len(doc['meshes']) == len(doc['materials']) == len(scene['modules'])
    assert len(doc['accessors']) == len(doc['bufferViews']) == 3 * len(scene['modules'])
    solids = {m['id']: m for m in scene['modules']}
    assert len(solids) == len(scene['modules'])
    assert set(solids) == {'hoist', 'brush', 'suction', 'obstacle', 'stain-removal', 'propulsion', 'frame', 'controls', 'other'}
    assert {m['code'] for m in solids.values()} == set('ABCDEFGH—')
    assert all(re.fullmatch('[a-z]+(?:-[a-z]+)*', x) for x in solids)
    mins, maxes, tri_total = [float('inf')]*3, [float('-inf')]*3, 0
    for i, (node, mesh, material) in enumerate(zip(doc['nodes'], doc['meshes'], doc['materials'])):
        assert set(node) == {'name', 'mesh'} and node['mesh'] == i
        module = scene['modules'][i]
        assert node['name'] == module['id'] and re.fullmatch('#[a-f0-9]{6}', module['color'])
        assert isinstance(module['name'], str) and isinstance(module['summary'], str)
        assert set(mesh) == {'primitives'} and len(mesh['primitives']) == 1
        assert set(material) == {'doubleSided', 'pbrMetallicRoughness'}
        prim = mesh['primitives'][0]
        assert set(prim) == {'attributes', 'indices', 'material'} and prim['material'] == i
        assert set(prim['attributes']) == {'POSITION', 'NORMAL'}
        ai, ni, ii = prim['attributes']['POSITION'], prim['attributes']['NORMAL'], prim['indices']
        assert sorted((ai, ni, ii)) == [3*i, 3*i+1, 3*i+2]
        xyz, normal, indices = (vertices(doc, payload, z) for z in (ai, ni, ii))
        assert len(xyz) == len(normal) and len(xyz) % 3 == 0 and all(map(isfinite, xyz))
        assert all(.985 < hypot(*normal[j:j+3]) < 1.015 for j in range(0, len(normal), 3))
        assert len(indices) > 0 and len(indices) % 3 == 0 and min(indices) == 0 and max(indices) < len(xyz)//3
        assert len(set(indices)) == len(xyz)//3
        assert len(indices)//3 == module['triangleCount']
        for j in range(0, len(indices), 3):
            assert len(set(indices[j:j+3])) == 3
        actual = {'min': [min(xyz[s::3]) for s in range(3)], 'max': [max(xyz[s::3]) for s in range(3)]}
        assert actual == module['bounds'] == {k: doc['accessors'][ai][k] for k in ('min', 'max')}
        mins = list(map(min, mins, actual['min']))
        maxes = list(map(max, maxes, actual['max']))
        tri_total += len(indices)//3
    assert scene['bounds'] == {'min': mins, 'max': maxes}
    for i,name in enumerate(('width','height','depth')):
        assert abs(scene['dimensionsMm'][name] - (maxes[i]-mins[i])*1000) <= .00051
    assert scene['stats']['triangles'] == tri_total < 150000
    assert scene['stats']['bytes'] == glb.stat().st_size < 5_000_000
    cameras = {'front':[0,0,1], 'back':[0,0,-1], 'left':[-1,0,0], 'right':[1,0,0], 'top':[0,1,0], 'bottom':[0,-1,0]}
    assert {v['id'] for v in scene['views']} == set(cameras) | {'iso'}
    assert len(scene['views']) == 7
    for view in scene['views']:
        vid, direction, up = (view[k] for k in ('id','direction','up'))
        assert len(direction)==len(up)==3 and all(map(isfinite, direction+up))
        assert abs(sum(x*y for x,y in zip(direction, up))) < hypot(*direction)*hypot(*up)*.999
        if vid in cameras:
            assert direction == cameras[vid]
            assert up == ([0,0,1] if vid in ('top','bottom') else [0,1,0])
        assert view['image'] == vid+'.webp'
        with Image.open(assets / view['image']) as im:
            assert im.format == 'WEBP' and im.mode == 'RGBA' and im.size == (1280, 880)
            alpha = im.getchannel('A')
            assert alpha.getextrema() == (0,255) and alpha.getbbox()
            assert alpha.getpixel((0,0)) == alpha.getpixel((1279,879)) == 0
    return scene


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('assets', type=Path)
    scene = validate(parser.parse_args().assets)
    print(f"Verified: {len(scene['modules'])} module roots, {scene['stats']['triangles']} triangles, {scene['stats']['bytes']} B and {len(scene['views'])} transparent fixed views.")
