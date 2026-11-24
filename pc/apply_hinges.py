"""车门铰链注入（唯一实现，postprocess_balsam.py 复用本模块）。

坐标系依据（实证：inspect_hierarchy.py / inspect_mesh_data.py）：
- glb 模型空间 mm：x=车长(0..5210, +x 车尾)，y=车宽(-2137..0, 左侧更负)，z=高度(0..1471, 竖直轴)
- QtQuick3D 节点链：Root → Sketchfab_model(quaternion) → gles 节点；门 Model 挂在 gles 节点下，
  其局部空间即 glb mm 空间 → 绕竖直轴旋转用 eulerRotation.z，铰链 position 用 glb mm 坐标。
- 门渲染切片 bbox（索引引用顶点实测，与 split_info.json bbox_mm 一致）：
    FL (1253.2,-2003.3,198.4)..(2552.9,-1852.3,889.4)
    FR (1253.2,-284.8,198.4)..(2641.3,-117.8,971.8)
    RL (2279.6,-2018.0,220.6)..(3908.6,-1832.5,980.0)
    RR (2279.6,-304.6,220.6)..(3908.6,-117.8,980.0)
- 铰链 = 门前缘 x_min 与外侧 y 边的交点（前外角）：前缘扫描轨迹保持在门洞包络内，不穿入车身。
  左门 y 取 y_min，右门 y 取 y_max；z 取门高中心（绕竖直轴旋转时 z 无影响）。
- 旋转方向：绕 +z 右手系，左门 -35° 外摆、右门 +35° 外摆（已实测验证）。

结构：hinge Node(position=铰链 mm) → Model(position=-铰链, 门网格)。
关闭时净变换恒等（无漂移）；开门姿态每次由 snapshot.doors 从基准姿态计算，无逐帧累加。

用法：python apply_hinges.py  （对已由 balsam 重新生成、且未注入过铰链的 QML 运行；
      或在 postprocess_balsam.py 中 import inject_hinges 调用）
"""
import re

QML = 'meshes/Node2011_bmw_730_li_split.qml'

# snapshot doors 索引：0=FL 1=FR 2=RL 3=RR
DOOR_IDX = {'Door_FL': 0, 'Door_FR': 1, 'Door_RL': 2, 'Door_RR': 3}

# (glb mm 前外角铰链, 角度)
DOORS = {
    'Door_FL': ((1253.2, -2003.3, 543.9), '-35'),
    'Door_FR': ((1253.2, -117.8, 585.1), '35'),
    'Door_RL': ((2279.6, -2018.0, 600.3), '-35'),
    'Door_RR': ((2279.6, -117.8, 600.3), '35'),
}


def inject_hinges(src: str) -> str:
    """把四个门 Model 块替换为 hinge Node 结构。要求门 Model 块为 balsam 原始形式。
    同时在根节点注入 doorOpenAngle 参数（默认 35°），左门取负方向、右门取正方向。"""
    if 'property real doorOpenAngle' not in src:
        src = src.replace(
            '    objectName: "Root"\n',
            '    objectName: "Root"\n\n'
            '    // 开门角度参数（度）：左门取负（外摆）、右门取正。验证/演示时可在运行期修改。\n'
            '    property real doorOpenAngle: 35\n',
        )
    for name, (hinge, angle) in DOORS.items():
        hx, hy, hz = hinge
        pat = re.compile(
            r'            Model \{\n'
            r'                id: door_' + name[-2:] + r'\n'
            r'                objectName: "' + name + r'"\n'
            r'.*?\n'
            r'            \}\n',
            re.S,
        )
        m = pat.search(src)
        assert m, f'未找到 {name} 的 Model 块（请对 balsam 原始输出运行）'
        src_line = re.search(r'source: "(meshes/[^"]+)"', m.group(0)).group(1)
        block = f'''            Node {{
                id: door_{name[-2:]}_hinge
                // glb mm 前外角铰链（实测门 bbox），绕局部 z（竖直轴）旋转
                position: Qt.vector3d({hx}, {hy}, {hz})
                eulerRotation.z: bridge.snapshot.doors[{DOOR_IDX[name]}] ? {'-root.doorOpenAngle' if angle.startswith('-') else 'root.doorOpenAngle'} : 0
                Behavior on eulerRotation.z {{
                    NumberAnimation {{ duration: 450; easing.type: Easing.OutCubic }}
                }}
                Model {{
                    id: door_{name[-2:]}
                    objectName: "{name}"
                    source: "{src_line}"
                    position: Qt.vector3d({-hx}, {-hy}, {-hz})
                    materials: [
                        body_color_material
                    ]
                }}
            }}
'''
        src = src[:m.start()] + block + src[m.end():]
    return src


if __name__ == '__main__':
    src = open(QML, encoding='utf-8').read()
    open(QML, 'w', encoding='utf-8').write(inject_hinges(src))
    print('hinge injection done (glb mm 前外角铰链, eulerRotation.z)')
