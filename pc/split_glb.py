"""BMW 730Li glb 网格拆分：
- Object_4（车门带网格）按空间区域切成 4 扇门（FL/FR/RL/RR）
- 灯组玻璃网格（Object_12/13/14/28/29）按左右侧切分，映射到 4 角灯具材质
- 其余三角形保留为原网格 remainder
输出: assets/2011_bmw_730_li_split.glb + assets/split_info.json（门铰链 pivot, mm）
坐标系：模型空间 mm，x=车长(0..5210)，y=车宽(-2137..0，左侧为更负)，z=高度(0..1470)
"""
import base64
import json
import struct

SRC = 'assets/2011_bmw_730_li.glb'
DST = 'assets/2011_bmw_730_li_split.glb'

data = open(SRC, 'rb').read()
json_len, = struct.unpack_from('<I', data, 12)
j = json.loads(data[20:20 + json_len])
bin_off = 20 + json_len
bin_len, = struct.unpack_from('<I', data, bin_off)
bin_data = data[bin_off + 8:bin_off + 8 + bin_len]

Y_LEFT = -1068.0     # 车宽中心线（左右分界）
X_BPIllAR = 2500.0   # 前/后门分界（B 柱）
Z_DOOR_LO = 230.0    # 门板下沿
Z_DOOR_HI = 970.0    # 门板上沿（腰线）
X_FRONT_GLASS = 1000.0   # 前灯玻璃 x 上界
X_REAR_GLASS = 4000.0    # 尾灯玻璃 x 下界


def read_accessor(acc_idx):
    acc = j['accessors'][acc_idx]
    bv = j['bufferViews'][acc['bufferView']]
    off = bv.get('byteOffset', 0) + acc.get('byteOffset', 0)
    count = acc['count']
    ctype = acc['componentType']
    ncomp = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4}[acc['type']]
    fmt = {5126: 'f', 5125: 'I', 5123: 'H', 5121: 'B'}[ctype]
    size = struct.calcsize(fmt)
    stride = bv.get('byteStride', size * ncomp) or size * ncomp
    out = []
    for i in range(count):
        base = off + i * stride
        out.append(struct.unpack_from('<' + fmt * ncomp, bin_data, base))
    if ncomp == 1:
        out = [v[0] for v in out]
    return out


def tag_door(cx, cy, cz):
    if not (1250 <= cx < 3950 and Z_DOOR_LO <= cz < Z_DOOR_HI):
        return None
    if cy < -1500:
        return 'Door_FL' if cx < X_BPIllAR else 'Door_RL'
    if cy > -650:
        return 'Door_FR' if cx < X_BPIllAR else 'Door_RR'
    return None


def tag_lamp(cx, cy):
    side = 'L' if cy < Y_LEFT else 'R'
    if cx < X_FRONT_GLASS:
        return 'H' + side       # 前灯玻璃/投影灯
    if cx > X_REAR_GLASS:
        return 'T' + side       # 尾灯玻璃
    return None                 # 中段 → remainder


DOOR_ORDER = ['Door_FL', 'Door_FR', 'Door_RL', 'Door_RR']

# 新 mesh/材质/节点 收集器
new_meshes = []       # (name, src_mesh_idx, indices(list), material_idx)
new_materials = []    # (name, base_json)
new_nodes = []        # (name, mesh_idx_in_final)
mesh_remapped = {}    # mesh_idx -> new indices list（remainder 或单侧子集）
mesh_material = {}    # mesh_idx -> new material name（None=保持原材质）


def mat_index_by_name(name):
    for i, m in enumerate(j['materials']):
        if m.get('name') == name:
            return i
    return None


def ensure_material(name, base_name):
    idx = mat_index_by_name(name)
    if idx is not None:
        return idx
    base = dict(j['materials'][mat_index_by_name(base_name)])
    base['name'] = name
    j['materials'].append(base)
    return len(j['materials']) - 1


# ---- 车门（mesh 4 = Object_4）----
tri_of = {}
parts = {n: [] for n in DOOR_ORDER}
body_idx = []
m = j['meshes'][4]
prim = m['primitives'][0]
indices = read_accessor(prim['indices'])
pos = read_accessor(prim['attributes']['POSITION'])
for t in range(0, len(indices), 3):
    a, b, c = indices[t], indices[t + 1], indices[t + 2]
    cx = (pos[a][0] + pos[b][0] + pos[c][0]) / 3
    cy = (pos[a][1] + pos[b][1] + pos[c][1]) / 3
    cz = (pos[a][2] + pos[b][2] + pos[c][2]) / 3
    tag = tag_door(cx, cy, cz)
    if tag:
        parts[tag] += [a, b, c]
    else:
        body_idx += [a, b, c]
mesh_remapped[4] = body_idx
for name in DOOR_ORDER:
    mi_ = ensure_material(name, 'body_color') if False else mat_index_by_name('body_color')
    new_meshes.append((name, 4, parts[name], mi_))

# ---- 灯组 ----
# Object_14 (mesh 12): 投影灯，左右分
def split_lr(mesh_idx, l_mat_name, r_mat_name, center_tag=False):
    prim = j['meshes'][mesh_idx]['primitives'][0]
    idxs = read_accessor(prim['indices'])
    pos_ = read_accessor(prim['attributes']['POSITION'])
    left, right, center = [], [], []
    for t in range(0, len(idxs), 3):
        a, b, c = idxs[t], idxs[t + 1], idxs[t + 2]
        cy = (pos_[a][1] + pos_[b][1] + pos_[c][1]) / 3
        if center_tag and abs(cy + Y_LEFT) < 150:
            center += [a, b, c]
        elif cy < Y_LEFT:
            left += [a, b, c]
        else:
            right += [a, b, c]
    if center_tag:
        mesh_remapped[mesh_idx] = center
    else:
        mesh_remapped[mesh_idx] = left
    ml = ensure_material(l_mat_name, 'glass_lamp')
    mr = ensure_material(r_mat_name, 'glass_lamp')
    mesh_material[mesh_idx] = l_mat_name
    return (left, ml), (right, mr)


# Object_14 (mesh 14) 投影灯 → Projector_FL / Projector_FR
(l14, ml14), (r14, mr14) = split_lr(14, 'headlamp_FL', 'headlamp_FR')
new_meshes.append(('Projector_FL', 14, l14, ml14))
new_meshes.append(('Projector_FR', 14, r14, mr14))

# Object_12 (mesh 12) 玻璃灯：前段 FL/FR，后段 RL/RR，中段 remainder
m = j['meshes'][12]
prim = m['primitives'][0]
idxs = read_accessor(prim['indices'])
pos_ = read_accessor(prim['attributes']['POSITION'])
buckets = {'HFL': [], 'HFR': [], 'TRL': [], 'TRR': [], 'mid': []}
for t in range(0, len(idxs), 3):
    a, b, c = idxs[t], idxs[t + 1], idxs[t + 2]
    cx = (pos_[a][0] + pos_[b][0] + pos_[c][0]) / 3
    cy = (pos_[a][1] + pos_[b][1] + pos_[c][1]) / 3
    if cx < X_FRONT_GLASS:
        buckets['HFL' if cy < Y_LEFT else 'HFR'] += [a, b, c]
    elif cx > X_REAR_GLASS:
        buckets['TRL' if cy < Y_LEFT else 'TRR'] += [a, b, c]
    else:
        buckets['mid'] += [a, b, c]
mesh_remapped[12] = buckets['mid']
mh_fl = ensure_material('headlamp_FL', 'glass_lamp')
mh_fr = ensure_material('headlamp_FR', 'glass_lamp')
mt_rl = ensure_material('tail_RL', 'glass_lamp_red')
mt_rr = ensure_material('tail_RR', 'glass_lamp_red')
new_meshes.append(('HeadGlass_FL', 12, buckets['HFL'], mh_fl))
new_meshes.append(('HeadGlass_FR', 12, buckets['HFR'], mh_fr))
new_meshes.append(('TailGlass_RL', 12, buckets['TRL'], mt_rl))
new_meshes.append(('TailGlass_RR', 12, buckets['TRR'], mt_rr))

# Object_28 (mesh 28) light：同上
m = j['meshes'][28]
prim = m['primitives'][0]
idxs = read_accessor(prim['indices'])
pos_ = read_accessor(prim['attributes']['POSITION'])
buckets = {'HFL': [], 'HFR': [], 'TRL': [], 'TRR': [], 'mid': []}
for t in range(0, len(idxs), 3):
    a, b, c = idxs[t], idxs[t + 1], idxs[t + 2]
    cx = (pos_[a][0] + pos_[b][0] + pos_[c][0]) / 3
    cy = (pos_[a][1] + pos_[b][1] + pos_[c][1]) / 3
    if cx < X_FRONT_GLASS:
        buckets['HFL' if cy < Y_LEFT else 'HFR'] += [a, b, c]
    elif cx > X_REAR_GLASS:
        buckets['TRL' if cy < Y_LEFT else 'TRR'] += [a, b, c]
    else:
        buckets['mid'] += [a, b, c]
mesh_remapped[28] = buckets['mid']
new_meshes.append(('HeadLight_FL', 28, buckets['HFL'], mh_fl))
new_meshes.append(('HeadLight_FR', 28, buckets['HFR'], mh_fr))
new_meshes.append(('TailLight_RL', 28, buckets['TRL'], mt_rl))
new_meshes.append(('TailLight_RR', 28, buckets['TRR'], mt_rr))

# Object_13 (mesh 13) 尾灯玻璃：左右
(l13, ml13), (r13, mr13) = split_lr(13, 'tail_RL', 'tail_RR')
mesh_material[13] = 'tail_RL'
new_meshes.append(('TailGlass2_RL', 13, l13, ml13))
new_meshes.append(('TailGlass2_RR', 13, r13, mr13))

# Object_29 (mesh 29) 尾灯 LED：左右 + 中央高位刹车灯 remainder
(l29, ml29), (r29, mr29) = split_lr(29, 'tail_RL', 'tail_RR', center_tag=True)
mesh_material[29] = 'tail_RL'
new_meshes.append(('TailLED_RL', 29, l29, ml29))
new_meshes.append(('TailLED_RR', 29, r29, mr29))

# ---- 写回 JSON 结构 ----
# 1) remainder 索引 → 新 accessor
base_off = len(bin_data)
newbin = bytearray()
new_bvs = []
new_accs = []
new_buffer_views_start = len(j['bufferViews'])
new_acc_start = len(j['accessors'])


def add_u32_indices(vals):
    if not vals:
        vals = [0, 0, 0]   # 空子集 → 退化三角形（零面积，不可见）
    while len(newbin) % 4:
        newbin.append(0)
    bstart = base_off + len(newbin)
    payload = struct.pack('<' + 'I' * len(vals), *vals)
    newbin.extend(payload)
    j['bufferViews'].append({
        'buffer': 0, 'byteOffset': bstart,
        'byteLength': len(payload), 'target': 34963,
    })
    j['accessors'].append({
        'bufferView': len(j['bufferViews']) - 1,
        'componentType': 5125, 'count': len(vals), 'type': 'SCALAR',
    })
    return len(j['accessors']) - 1


for midx, idx_vals in mesh_remapped.items():
    new_acc = add_u32_indices(idx_vals)
    j['meshes'][midx]['primitives'][0]['indices'] = new_acc
    if midx in mesh_material:
        j['meshes'][midx]['primitives'][0]['material'] = mat_index_by_name(mesh_material[midx])

# 2) 新 mesh（复用源 attributes accessor，新 indices accessor）
mesh_count = len(j['meshes'])
name_to_mesh = {}
for name, src, idx_vals, mat_i in new_meshes:
    prim_src = j['meshes'][src]['primitives'][0]
    acc_i = add_u32_indices(idx_vals)
    j['meshes'].append({
        'name': name,
        'primitives': [{
            'attributes': dict(prim_src['attributes']),
            'indices': acc_i, 'material': mat_i, 'mode': 4,
        }],
    })
    name_to_mesh[name] = len(j['meshes']) - 1

# 3) 新节点（挂在 gles 父节点下）
gles_node = j['nodes'][1]
for name, src, idx_vals, mat_i in new_meshes:
    j['nodes'].append({'name': name, 'mesh': name_to_mesh[name]})
    gles_node.setdefault('children', []).append(len(j['nodes']) - 1)

# 4) buffer byteLength 更新 + 写 glb
j['buffers'][0]['byteLength'] = base_off + len(newbin)
combined = bin_data + bytes(newbin)   # 供新 accessor 读取
json_bytes = json.dumps(j, separators=(',', ':')).encode()
while len(json_bytes) % 4:
    json_bytes += b' '
while len(newbin) % 4:
    newbin.append(0)

out = bytearray()
out += struct.pack('<I', 0x46546C67)
out += struct.pack('<I', 2)
out += struct.pack('<I', 12 + 8 + len(json_bytes) + 8 + len(newbin))
out += struct.pack('<I', len(json_bytes))
out += struct.pack('<I', 0x4E4F534A)
out += json_bytes
out += struct.pack('<I', len(bin_data) + len(newbin))
out += struct.pack('<I', 0x004E4942)
out += bytes(bin_data)
out += bytes(newbin)
open(DST, 'wb').write(bytes(out))
print('split glb written:', DST, len(out))

# 5) 门铰链 pivot 信息（模型空间 mm）——从拼接后 buffer 读取
def read_accessor2(acc_idx):
    acc = j['accessors'][acc_idx]
    bv = j['bufferViews'][acc['bufferView']]
    off = bv.get('byteOffset', 0) + acc.get('byteOffset', 0)
    count = acc['count']
    ctype = acc['componentType']
    ncomp = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4}[acc['type']]
    fmt = {5126: 'f', 5125: 'I', 5123: 'H', 5121: 'B'}[ctype]
    size = struct.calcsize(fmt)
    stride = bv.get('byteStride', size * ncomp) or size * ncomp
    res = [struct.unpack_from('<' + fmt * ncomp, combined, off + i * stride) for i in range(count)]
    if ncomp == 1:
        res = [v[0] for v in res]
    return res

info = {}
for name in DOOR_ORDER:
    prim = j['meshes'][name_to_mesh[name]]['primitives'][0]
    pos_ = read_accessor2(prim['attributes']['POSITION'])
    idxs = read_accessor2(prim['indices'])
    xs = [pos_[i][0] for i in idxs]
    ys = [pos_[i][1] for i in idxs]
    zs = [pos_[i][2] for i in idxs]
    info[name] = {
        'pivot': [min(xs), (min(ys) + max(ys)) / 2, (min(zs) + max(zs)) / 2],
        'bbox_mm': [min(xs), max(xs), min(ys), max(ys), min(zs), max(zs)],
        'tris': len(idxs) // 3,
    }
json.dump(info, open('assets/split_info.json', 'w'), indent=1)
print(json.dumps(info, indent=1))
