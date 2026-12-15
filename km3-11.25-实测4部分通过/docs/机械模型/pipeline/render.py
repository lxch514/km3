#!/usr/bin/env python3
"""Render the deliverable itself, with the declared views. No external input or service."""
import argparse
import json
from pathlib import Path
import struct
import subprocess
from PIL import Image


def vertices(doc, binary, index):
    a = doc['accessors'][index]
    view = doc['bufferViews'][a['bufferView']]
    assert not a.get('sparse')
    width = {'SCALAR': 1, 'VEC3': 3}[a['type']]
    form = {5120: 'b', 5123: 'H', 5125: 'I', 5126: 'f'}[a['componentType']]
    start = view.get('byteOffset', 0) + a.get('byteOffset', 0)
    stride = view.get('byteStride')
    if stride:
        assert (stride, width, form) == (4, 3, 'b')
        out = tuple(x for t in struct.iter_unpack('<3bx', binary[start:start + a['count']*stride]) for x in t)
    else:
        out = struct.unpack_from('<' + str(width * a['count']) + form, binary, start)
    if a.get('normalized'):
        assert form == 'b'
        out = tuple(max(-1, x / 127) for x in out)
    return out


def unpack_glb(file):
    data = file.read_bytes()
    magic, version, length, n, tag = struct.unpack_from('<4sIII4s', data)
    assert (magic, version, length, tag) == (b'glTF', 2, len(data), b'JSON')
    doc = json.loads(data[20:20+n])
    total, tag = struct.unpack_from('<I4s', data, 20+n)
    assert tag == b'BIN\x00' and total == len(data)-28-n
    return doc, data[28+n:]


def render(assets, scratch, raster):
    scene = json.loads((assets / 'scene.json').read_text(encoding='utf8'))
    doc, payload = unpack_glb(assets / scene['model'])
    parts = {m['id']: m['color'] for m in scene['modules']}
    stream = scratch / 'triangles.bin'
    with stream.open('wb') as fp:
        fp.write(struct.pack('<I', scene['stats']['triangles']))
        count = 0
        for i in doc['scenes'][doc['scene']]['nodes']:
            node = doc['nodes'][i]
            assert set(node) == {'name', 'mesh'}
            color = bytes.fromhex(parts[node['name']][1:])
            for prim in doc['meshes'][node['mesh']]['primitives']:
                xyz = vertices(doc, payload, prim['attributes']['POSITION'])
                normals = vertices(doc, payload, prim['attributes']['NORMAL'])
                indices = vertices(doc, payload, prim['indices'])
                for i in range(0, len(indices), 3):
                    a, b, c = (3*q for q in indices[i:i+3])
                    fp.write(struct.pack('<21f', *xyz[a:a+3], *normals[a:a+3], *xyz[b:b+3], *normals[b:b+3], *xyz[c:c+3], *normals[c:c+3], *color))
                    count += 1
        assert count == scene['stats']['triangles']
    resampling = getattr(Image, 'Resampling', Image)
    for view in scene['views']:
        assert Path(view['image']).name == view['image']
        w, h = 1280, 880
        raw = scratch / (view['id'] + '.rgba')
        subprocess.run([raster, stream, raw, *map(str, (*view['direction'], *view['up'], 2*w, 2*h, .91))], check=True)
        image = Image.frombytes('RGBA', (2*w, 2*h), raw.read_bytes()).resize((w, h), resampling.LANCZOS)
        image.save(assets / view['image'], 'WEBP', lossless=True, method=6)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('assets', type=Path)
    parser.add_argument('scratch', type=Path)
    parser.add_argument('raster', type=Path)
    args = parser.parse_args()
    render(args.assets, args.scratch, args.raster)
