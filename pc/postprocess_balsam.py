"""后处理 balsam 生成的车模 QML：
1. body_color 材质 → 白色金属漆
2. 车门铰链注入（复用 apply_hinges.inject_hinges：glb mm 前外角铰链 + eulerRotation.z）
3. headlamp_FL/FR、tail_RL/RR 材质注入转向/双闪发光绑定（bridge.blinkOn + bridge.snapshot.lights）

注意：对 balsam 重新生成的原始 QML 运行（本脚本非幂等，重复运行会重复替换灯材质块结构）。
"""
import re

from apply_hinges import inject_hinges

QML = 'meshes/Node2011_bmw_730_li_split.qml'

src = open(QML, encoding='utf-8').read()

# ---- 1. 车身白色金属漆 ----
src = src.replace(
    '''        objectName: "body_color"
        baseColor: "#ff9ea5a3"
        roughness: 1
''',
    '''        objectName: "body_color"
        baseColor: "#fff2f4f7"
        metalness: 0.35
        roughness: 0.3
''')

# ---- 2. 车门铰链（唯一实现见 apply_hinges.py）----
src = inject_hinges(src)

# ---- 3. 灯组材质发光绑定 ----
LIGHT_L = '(bridge.blinkOn && (bridge.snapshot.lights[0] || bridge.snapshot.lights[2]))'
LIGHT_R = '(bridge.blinkOn && (bridge.snapshot.lights[1] || bridge.snapshot.lights[2]))'

# headlamp：熄灭=透明玻璃，点亮=琥珀发光
src = src.replace(
    '''        objectName: "headlamp_FL"
        baseColor: "#33e0e0e0"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: 0.20000000298023224
''',
    '''        objectName: "headlamp_FL"
        baseColor: ''' + LIGHT_L + ''' ? "#ffaa00" : "#33e0e0e0"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: ''' + LIGHT_L + ''' ? 0.95 : 0.2
        emissiveFactor: ''' + LIGHT_L + ''' ? Qt.vector3d(3.2, 2.0, 0.2) : Qt.vector3d(0, 0, 0)
''')
src = src.replace(
    '''        objectName: "headlamp_FR"
        baseColor: "#33e0e0e0"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: 0.20000000298023224
''',
    '''        objectName: "headlamp_FR"
        baseColor: ''' + LIGHT_R + ''' ? "#ffaa00" : "#33e0e0e0"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: ''' + LIGHT_R + ''' ? 0.95 : 0.2
        emissiveFactor: ''' + LIGHT_R + ''' ? Qt.vector3d(3.2, 2.0, 0.2) : Qt.vector3d(0, 0, 0)
''')

# tail：熄灭=暗红玻璃，点亮=红色发光
src = src.replace(
    '''        objectName: "tail_RL"
        baseColor: "#bfde0000"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: 0.75
''',
    '''        objectName: "tail_RL"
        baseColor: ''' + LIGHT_L + ''' ? "#ff4000" : "#bfde0000"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: ''' + LIGHT_L + ''' ? 0.95 : 0.75
        emissiveFactor: ''' + LIGHT_L + ''' ? Qt.vector3d(3.0, 0.2, 0.2) : Qt.vector3d(0, 0, 0)
''')
src = src.replace(
    '''        objectName: "tail_RR"
        baseColor: "#bfde0000"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: 0.75
''',
    '''        objectName: "tail_RR"
        baseColor: ''' + LIGHT_R + ''' ? "#ff4000" : "#bfde0000"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: ''' + LIGHT_R + ''' ? 0.95 : 0.75
        emissiveFactor: ''' + LIGHT_R + ''' ? Qt.vector3d(3.0, 0.2, 0.2) : Qt.vector3d(0, 0, 0)
''')

open(QML, 'w', encoding='utf-8').write(src)
print('postprocess done')
for key in ('body_color', 'headlamp_FL', 'headlamp_FR', 'tail_RL', 'tail_RR', 'Door_FL', 'Door_FR', 'Door_RL', 'Door_RR'):
    ok = ('objectName: "%s"' % key) in src
    extra = ('eulerRotation.z' in src) if key.startswith('Door') else ('emissiveFactor' in src)
    print(f'{key}: present={ok} bound={extra}')
