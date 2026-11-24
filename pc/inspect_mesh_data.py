"""深度验证：解码 Door_* 节点真实 POSITION 顶点数据，确认四门是否真的拆分（而非共享 mesh 或 accessor min/max 失真）。
"""
import json
import struct

GLB = 'assets/2011_bmw_730_li_split.glb'

with open(GLB, 'rb') as f:
    data = f.read()

chunk_len, chunk_type = struct.unpack_from('<II', data, 12)
glb_json = json.loads(data[20:20 + chunk_len].decode('utf-8'))
offset = 20 + chunk_len
bin_len, bin_type = struct.unpack_from('<II', data, offset)
bin_data = data[offset + 8: offset + 8 + bin_len]

nodes = glb_json['nodes']
meshes = glb_json['meshes']
accessors = glb_json['accessors']
buffer_views = glb_json['bufferViews']

# 节点名 -> mesh index
print('=== 节点 -> mesh 引用 ===')
node_mesh = {}
for idx, n in enumerate(nodes):
    if 'mesh' in n:
        node_mesh[n.get('name', f'node{idx}')] = n['mesh']

for name in ('Object_6', 'Door_FL', 'Door_FR', 'Door_RL', 'Door_RR',
             'HeadLight_FL', 'TailLED_RL', 'Projector_FL', 'TailGlass2_RL'):
    mi = node_mesh.get(name)
    print(f'{name}: mesh index={mi}, mesh name={meshes[mi].get("name")!r}')

print('\n=== 真实顶点 bbox（解码 buffer） ===')


def real_bounds(mesh_idx):
    mins = [1e30] * 3
    maxs = [-1e30] * 3
    total_v = 0
    for prim in meshes[mesh_idx].get('primitives', []):
        acc = accessors[prim['attributes']['POSITION']]
        bv = buffer_views[acc['bufferView']]
        start = bv.get('byteOffset', 0) + acc.get('byteOffset', 0)
        stride = bv.get('byteStride', 12) or 12
        count = acc['count']
        total_v += count
        for i in range(count):
            x, y, z = struct.unpack_from('<fff', bin_data, start + i * stride)
            mins[0] = min(mins[0], x); maxs[0] = max(maxs[0], x)
            mins[1] = min(mins[1], y); maxs[1] = max(maxs[1], y)
            mins[2] = min(mins[2], z); maxs[2] = max(maxs[2], z)
    return mins, maxs, total_v


for name in ('Object_6', 'Door_FL', 'Door_FR', 'Door_RL', 'Door_RR'):
    mi = node_mesh[name]
    mins, maxs, nv = real_bounds(mi)
    tris = sum(p.get('count', 0) // 3 for p in meshes[mi].get('primitives', []) if p.get('indices') is not None) or sum(
        accessors[p['indices']]['count'] // 3 for p in meshes[mi]['primitives'])
    print(f'{name} (mesh {mi}): verts={nv} tris={tris}')
    print(f'  真实 bbox=({mins[0]:.1f},{mins[1]:.1f},{mins[2]:.1f})..({maxs[0]:.1f},{maxs[1]:.1f},{maxs[2]:.1f})')
    acc_min = accessors[meshes[mi]['primitives'][0]['attributes']['POSITION']]['min']
    acc_max = accessors[meshes[mi]['primitives'][0]['attributes']['POSITION']]['max']
    print(f'  accessor min/max=({acc_min})..({acc_max})')

print('\n=== 渲染 bbox（仅索引引用到的顶点）——这才是真实门板 ===')


def rendered_bounds(mesh_idx):
    mins = [1e30] * 3
    maxs = [-1e30] * 3
    used = 0
    for prim in meshes[mesh_idx].get('primitives', []):
        pos_acc = accessors[prim['attributes']['POSITION']]
        idx_acc = accessors[prim['indices']]
        bv = buffer_views[pos_acc['bufferView']]
        pstart = bv.get('byteOffset', 0) + pos_acc.get('byteOffset', 0)
        stride = bv.get('byteStride', 12) or 12
        ibv = buffer_views[idx_acc['bufferView']]
        istart = ibv.get('byteOffset', 0) + idx_acc.get('byteOffset', 0)
        icomp = idx_acc['componentType']  # componentType 在 accessor 上，不在 bufferView 上
        ifmt = '<H' if icomp == 5123 else ('<I' if icomp == 5125 else '<B')
        for i in range(idx_acc['count']):
            vi = struct.unpack_from(ifmt, bin_data, istart + i * struct.calcsize(ifmt))[0]
            x, y, z = struct.unpack_from('<fff', bin_data, pstart + vi * stride)
            mins[0] = min(mins[0], x); maxs[0] = max(maxs[0], x)
            mins[1] = min(mins[1], y); maxs[1] = max(maxs[1], y)
            mins[2] = min(mins[2], z); maxs[2] = max(maxs[2], z)
        used += idx_acc['count'] // 3
    return mins, maxs, used


HINGE_HINT = {}
for name in ('Door_FL', 'Door_FR', 'Door_RL', 'Door_RR'):
    mi = node_mesh[name]
    mins, maxs, tris = rendered_bounds(mi)
    print(f'{name}: tris={tris}')
    print(f'  渲染 bbox=({mins[0]:.1f},{mins[1]:.1f},{mins[2]:.1f})..({maxs[0]:.1f},{maxs[1]:.1f},{maxs[2]:.1f})')
    # 前外角铰链：x=min_x（门铰链在前缘），左门取 y_min、右门取 y_max，z 取门高中心
    if name.endswith('L'):
        hy = mins[1]
    else:
        hy = maxs[1]
    hinge = (mins[0], hy, (mins[2] + maxs[2]) / 2)
    HINGE_HINT[name] = hinge
    print(f'  => 推荐铰链(前外角, glb mm): ({hinge[0]:.1f}, {hinge[1]:.1f}, {hinge[2]:.1f})')

print('\n=== split_info.json 对比 ===')
info = json.load(open('assets/split_info.json'))
for name, hinge in HINGE_HINT.items():
    b = info[name]['bbox_mm']
    print(f'{name}: split_info bbox=({b[0]:.1f},{b[2]:.1f},{b[4]:.1f})..({b[1]:.1f},{b[3]:.1f},{b[5]:.1f})  pivot={info[name]["pivot"]}')

