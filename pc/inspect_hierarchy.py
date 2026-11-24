"""实证检查 glb：节点树（name/transform/mesh）、门网格 bbox、整体坐标范围。
用途：确认 Model 局部空间坐标轴定义（哪个轴是车宽/高度），为铰链注入提供依据。不猜轴，只打印事实。
"""
import json
import struct
import sys

GLB = 'assets/2011_bmw_730_li_split.glb'

with open(GLB, 'rb') as f:
    data = f.read()

magic, version, length = struct.unpack_from('<III', data, 0)
assert magic == 0x46546C67
chunk_len, chunk_type = struct.unpack_from('<II', data, 12)
glb_json = json.loads(data[20:20 + chunk_len].decode('utf-8'))

nodes = glb_json.get('nodes', [])
meshes = glb_json.get('meshes', [])
accessors = glb_json.get('accessors', [])

DOOR_NAMES = {'Door_FL', 'Door_FR', 'Door_RL', 'Door_RR'}
LIGHT_NAMES = {'headlamp_FL', 'headlamp_FR', 'tail_RL', 'tail_RR'}


def fmt_trs(n):
    parts = []
    if 'translation' in n:
        parts.append('T=' + str([round(v, 1) for v in n['translation']]))
    if 'rotation' in n:
        parts.append('R=' + str([round(v, 4) for v in n['rotation']]))
    if 'scale' in n:
        parts.append('S=' + str(n['scale']))
    if 'matrix' in n:
        parts.append('matrix=' + str(n['matrix']))
    return ' '.join(parts) if parts else 'identity'


def mesh_bounds(mesh_idx):
    """mesh 所有 POSITION accessor 的 min/max 合并"""
    mins = [1e30] * 3
    maxs = [-1e30] * 3
    for prim in meshes[mesh_idx].get('primitives', []):
        acc = accessors[prim['attributes']['POSITION']]
        for i in range(3):
            mins[i] = min(mins[i], acc['min'][i])
            maxs[i] = max(maxs[i], acc['max'][i])
    return mins, maxs


def walk(idx, depth, path):
    n = nodes[idx]
    name = n.get('name', f'node{idx}')
    line = '  ' * depth + f'[{idx}] {name}'
    trs = fmt_trs(n)
    if trs != 'identity':
        line += '  | ' + trs
    if 'mesh' in n:
        mins, maxs = mesh_bounds(n['mesh'])
        line += f'  MESH bbox=({mins[0]:.0f},{mins[1]:.0f},{mins[2]:.0f})..({maxs[0]:.0f},{maxs[1]:.0f},{maxs[2]:.0f})'
        if name in DOOR_NAMES or name in LIGHT_NAMES:
            line += '  <<< ' + ('DOOR' if name in DOOR_NAMES else 'LIGHT')
    print(line)
    for child in n.get('children', []):
        walk(child, depth + 1, path + [name])


# 场景根
scene = glb_json['scenes'][glb_json.get('scene', 0)]
print('=== glTF 节点树 ===')
for root in scene['nodes']:
    walk(root, 0, [])

# 全局 mesh bbox 范围（确认坐标轴含义：哪个轴 0..5210=车长，哪个 -2137..0=车宽，哪个 0..1470=高）
print('\n=== 全局 POSITION 范围（所有 mesh 合并） ===')
gmin = [1e30] * 3
gmax = [-1e30] * 3
for m in meshes:
    for prim in m.get('primitives', []):
        acc = accessors[prim['attributes']['POSITION']]
        for i in range(3):
            gmin[i] = min(gmin[i], acc['min'][i])
            gmax[i] = max(gmax[i], acc['max'][i])
axis_names = []
for i in range(3):
    span = gmax[i] - gmin[i]
    axis_names.append(f'axis{i}: {gmin[i]:.0f}..{gmax[i]:.0f} (span {span:.0f})')
print('; '.join(axis_names))
print('=> 最长 span 为车长方向，含负值且居中的为车宽方向，从 0 起的为高度方向')

# 灯组节点位置
print('\n=== 灯组节点 ===')
for idx, n in enumerate(nodes):
    if n.get('name') in LIGHT_NAMES:
        print(f'[{idx}] {n.get("name")}  {fmt_trs(n)}')
