import QtQuick
import QtQuick3D

Node {
    id: root
    objectName: "Root"

    // 开门角度参数（度）：左门取负（外摆）、右门取正。验证/演示时可在运行期修改。
    property real doorOpenAngle: 35

    // Resources
    property url textureData: "maps/textureData.jpg"
    Texture {
        id: _0_texture
        generateMipmaps: true
        mipFilter: Texture.Linear
        source: root.textureData
    }
    PrincipledMaterial {
        id: black_gloss_material
        objectName: "black_gloss"
        baseColor: "#ff3d3d3d"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: black_matt_material
        objectName: "black_matt"
        baseColor: "#ff535353"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: body_color_material
        objectName: "body_color"
        baseColor: "#fff2f4f7"
        metalness: 0.35
        roughness: 0.3
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: chrome_material
        objectName: "chrome"
        baseColor: "#ffe0e0e0"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: glass_lamp_material
        objectName: "glass_lamp"
        baseColor: "#33e0e0e0"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: 0.20000000298023224
    }
    PrincipledMaterial {
        id: tail_RL_material
        objectName: "tail_RL"
        baseColor: (bridge.blinkOn && (bridge.snapshot.lights[0] || bridge.snapshot.lights[2])) ? "#ff4000" : "#bfde0000"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: (bridge.blinkOn && (bridge.snapshot.lights[0] || bridge.snapshot.lights[2])) ? 0.95 : 0.75
        emissiveFactor: (bridge.blinkOn && (bridge.snapshot.lights[0] || bridge.snapshot.lights[2])) ? Qt.vector3d(3.0, 0.2, 0.2) : Qt.vector3d(0, 0, 0)
    }
    PrincipledMaterial {
        id: headlamp_FL_material
        objectName: "headlamp_FL"
        baseColor: (bridge.blinkOn && (bridge.snapshot.lights[0] || bridge.snapshot.lights[2])) ? "#ffaa00" : "#33e0e0e0"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: (bridge.blinkOn && (bridge.snapshot.lights[0] || bridge.snapshot.lights[2])) ? 0.95 : 0.2
        emissiveFactor: (bridge.blinkOn && (bridge.snapshot.lights[0] || bridge.snapshot.lights[2])) ? Qt.vector3d(3.2, 2.0, 0.2) : Qt.vector3d(0, 0, 0)
    }
    PrincipledMaterial {
        id: glass_window_material
        objectName: "glass_window"
        baseColor: "#33838383"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: 0.20000000298023224
    }
    PrincipledMaterial {
        id: grill_material
        objectName: "grill"
        baseColorMap: _0_texture
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: interior_1_material
        objectName: "interior_1"
        baseColor: "#ff262626"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: interior_2_material
        objectName: "interior_2"
        baseColor: "#ffd3cfc0"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: interior_carpet_material
        objectName: "interior_carpet"
        baseColor: "#ffd2cfc0"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: interior_plastic_1_material
        objectName: "interior_plastic_1"
        baseColor: "#ff262626"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: interior_screen_material
        objectName: "interior_screen"
        baseColor: "#ff6e6e7b"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: interior_wood_trim_material
        objectName: "interior_wood_trim"
        baseColor: "#ff7f510c"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: internal_material
        objectName: "internal"
        baseColor: "#ff262626"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: light_material
        objectName: "light"
        baseColor: "#ffd4d4d0"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: logo_material
        objectName: "logo"
        baseColor: "#ffbdc8cf"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: metal_1_material
        objectName: "metal_1"
        baseColor: "#ffcbcbcb"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: metal_2_material
        objectName: "metal_2"
        baseColor: "#ffa5a5a5"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: rims_material
        objectName: "rims"
        baseColor: "#ffdbdbdb"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: tires_material
        objectName: "tires"
        baseColor: "#ff000000"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Opaque
    }
    PrincipledMaterial {
        id: headlamp_FR_material
        objectName: "headlamp_FR"
        baseColor: (bridge.blinkOn && (bridge.snapshot.lights[1] || bridge.snapshot.lights[2])) ? "#ffaa00" : "#33e0e0e0"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: (bridge.blinkOn && (bridge.snapshot.lights[1] || bridge.snapshot.lights[2])) ? 0.95 : 0.2
        emissiveFactor: (bridge.blinkOn && (bridge.snapshot.lights[1] || bridge.snapshot.lights[2])) ? Qt.vector3d(3.2, 2.0, 0.2) : Qt.vector3d(0, 0, 0)
    }
    PrincipledMaterial {
        id: tail_RR_material
        objectName: "tail_RR"
        baseColor: (bridge.blinkOn && (bridge.snapshot.lights[1] || bridge.snapshot.lights[2])) ? "#ff4000" : "#bfde0000"
        roughness: 1
        cullMode: PrincipledMaterial.NoCulling
        alphaMode: PrincipledMaterial.Blend
        opacity: (bridge.blinkOn && (bridge.snapshot.lights[1] || bridge.snapshot.lights[2])) ? 0.95 : 0.75
        emissiveFactor: (bridge.blinkOn && (bridge.snapshot.lights[1] || bridge.snapshot.lights[2])) ? Qt.vector3d(3.0, 0.2, 0.2) : Qt.vector3d(0, 0, 0)
    }

    // Nodes:
    Node {
        id: sketchfab_model
        objectName: "Sketchfab_model"
        rotation: Qt.quaternion(0.707107, -0.707107, 0, 0)
        Node {
            id: node1c0f474d_0492_4dc0_8499_40601a6fc363_obj_cleaner_materialmerger_gles
            objectName: "1c0f474d-0492-4dc0-8499-40601a6fc363.obj.cleaner.materialmerger.gles"
            Model {
                id: object_2
                objectName: "Object_2"
                source: "meshes/object_0_mesh.mesh"
                materials: [
                    black_gloss_material
                ]
            }
            Model {
                id: object_3
                objectName: "Object_3"
                source: "meshes/object_1_mesh.mesh"
                materials: [
                    black_matt_material
                ]
            }
            Model {
                id: object_4
                objectName: "Object_4"
                source: "meshes/object_2_mesh.mesh"
                materials: [
                    black_matt_material
                ]
            }
            Model {
                id: object_5
                objectName: "Object_5"
                source: "meshes/object_3_mesh.mesh"
                materials: [
                    body_color_material
                ]
            }
            Model {
                id: object_6
                objectName: "Object_6"
                source: "meshes/object_4_mesh.mesh"
                materials: [
                    body_color_material
                ]
            }
            Model {
                id: object_7
                objectName: "Object_7"
                source: "meshes/object_5_mesh.mesh"
                materials: [
                    body_color_material
                ]
            }
            Model {
                id: object_8
                objectName: "Object_8"
                source: "meshes/object_6_mesh.mesh"
                materials: [
                    body_color_material
                ]
            }
            Model {
                id: object_9
                objectName: "Object_9"
                source: "meshes/object_7_mesh.mesh"
                materials: [
                    body_color_material
                ]
            }
            Model {
                id: object_10
                objectName: "Object_10"
                source: "meshes/object_8_mesh.mesh"
                materials: [
                    body_color_material
                ]
            }
            Model {
                id: object_11
                objectName: "Object_11"
                source: "meshes/object_9_mesh.mesh"
                materials: [
                    chrome_material
                ]
            }
            Model {
                id: object_12
                objectName: "Object_12"
                source: "meshes/object_10_mesh.mesh"
                materials: [
                    chrome_material
                ]
            }
            Model {
                id: object_13
                objectName: "Object_13"
                source: "meshes/object_11_mesh.mesh"
                materials: [
                    chrome_material
                ]
            }
            Model {
                id: object_14
                objectName: "Object_14"
                source: "meshes/object_12_mesh.mesh"
                materials: [
                    glass_lamp_material
                ]
            }
            Model {
                id: object_15
                objectName: "Object_15"
                source: "meshes/object_13_mesh.mesh"
                materials: [
                    tail_RL_material
                ]
            }
            Model {
                id: object_16
                objectName: "Object_16"
                source: "meshes/object_14_mesh.mesh"
                materials: [
                    headlamp_FL_material
                ]
            }
            Model {
                id: object_17
                objectName: "Object_17"
                source: "meshes/object_15_mesh.mesh"
                materials: [
                    glass_window_material
                ]
            }
            Model {
                id: object_18
                objectName: "Object_18"
                source: "meshes/object_16_mesh.mesh"
                materials: [
                    grill_material
                ]
            }
            Model {
                id: object_19
                objectName: "Object_19"
                source: "meshes/object_17_mesh.mesh"
                materials: [
                    interior_1_material
                ]
            }
            Model {
                id: object_20
                objectName: "Object_20"
                source: "meshes/object_18_mesh.mesh"
                materials: [
                    interior_2_material
                ]
            }
            Model {
                id: object_21
                objectName: "Object_21"
                source: "meshes/object_19_mesh.mesh"
                materials: [
                    interior_2_material
                ]
            }
            Model {
                id: object_22
                objectName: "Object_22"
                source: "meshes/object_20_mesh.mesh"
                materials: [
                    interior_2_material
                ]
            }
            Model {
                id: object_23
                objectName: "Object_23"
                source: "meshes/object_21_mesh.mesh"
                materials: [
                    interior_2_material
                ]
            }
            Model {
                id: object_24
                objectName: "Object_24"
                source: "meshes/object_22_mesh.mesh"
                materials: [
                    interior_2_material
                ]
            }
            Model {
                id: object_25
                objectName: "Object_25"
                source: "meshes/object_23_mesh.mesh"
                materials: [
                    interior_carpet_material
                ]
            }
            Model {
                id: object_26
                objectName: "Object_26"
                source: "meshes/object_24_mesh.mesh"
                materials: [
                    interior_plastic_1_material
                ]
            }
            Model {
                id: object_27
                objectName: "Object_27"
                source: "meshes/object_25_mesh.mesh"
                materials: [
                    interior_screen_material
                ]
            }
            Model {
                id: object_28
                objectName: "Object_28"
                source: "meshes/object_26_mesh.mesh"
                materials: [
                    interior_wood_trim_material
                ]
            }
            Model {
                id: object_29
                objectName: "Object_29"
                source: "meshes/object_27_mesh.mesh"
                materials: [
                    internal_material
                ]
            }
            Model {
                id: object_30
                objectName: "Object_30"
                source: "meshes/object_28_mesh.mesh"
                materials: [
                    light_material
                ]
            }
            Node {
                id: object_31
                objectName: "Object_31"
            }
            Model {
                id: object_32
                objectName: "Object_32"
                source: "meshes/object_30_mesh.mesh"
                materials: [
                    logo_material
                ]
            }
            Model {
                id: object_33
                objectName: "Object_33"
                source: "meshes/object_31_mesh.mesh"
                materials: [
                    metal_1_material
                ]
            }
            Model {
                id: object_34
                objectName: "Object_34"
                source: "meshes/object_32_mesh.mesh"
                materials: [
                    metal_1_material
                ]
            }
            Model {
                id: object_35
                objectName: "Object_35"
                source: "meshes/object_33_mesh.mesh"
                materials: [
                    metal_1_material
                ]
            }
            Model {
                id: object_36
                objectName: "Object_36"
                source: "meshes/object_34_mesh.mesh"
                materials: [
                    metal_1_material
                ]
            }
            Model {
                id: object_37
                objectName: "Object_37"
                source: "meshes/object_35_mesh.mesh"
                materials: [
                    metal_1_material
                ]
            }
            Model {
                id: object_38
                objectName: "Object_38"
                source: "meshes/object_36_mesh.mesh"
                materials: [
                    metal_2_material
                ]
            }
            Model {
                id: object_39
                objectName: "Object_39"
                source: "meshes/object_37_mesh.mesh"
                materials: [
                    metal_2_material
                ]
            }
            Model {
                id: object_40
                objectName: "Object_40"
                source: "meshes/object_38_mesh.mesh"
                materials: [
                    rims_material
                ]
            }
            Model {
                id: object_41
                objectName: "Object_41"
                source: "meshes/object_39_mesh.mesh"
                materials: [
                    rims_material
                ]
            }
            Model {
                id: object_42
                objectName: "Object_42"
                source: "meshes/object_40_mesh.mesh"
                materials: [
                    rims_material
                ]
            }
            Model {
                id: object_43
                objectName: "Object_43"
                source: "meshes/object_41_mesh.mesh"
                materials: [
                    rims_material
                ]
            }
            Model {
                id: object_44
                objectName: "Object_44"
                source: "meshes/object_42_mesh.mesh"
                materials: [
                    tires_material
                ]
            }
            Model {
                id: object_45
                objectName: "Object_45"
                source: "meshes/object_43_mesh.mesh"
                materials: [
                    tires_material
                ]
            }
            Model {
                id: object_46
                objectName: "Object_46"
                source: "meshes/object_44_mesh.mesh"
                materials: [
                    tires_material
                ]
            }
            Model {
                id: object_47
                objectName: "Object_47"
                source: "meshes/object_45_mesh.mesh"
                materials: [
                    tires_material
                ]
            }
            Model {
                id: object_48
                objectName: "Object_48"
                source: "meshes/object_46_mesh.mesh"
                materials: [
                    tires_material
                ]
            }
            Node {
                id: door_FL_hinge
                // glb mm 前外角铰链（实测门 bbox 前缘 x=1253.2，左外缘 y=-2003.3），绕局部 z（竖直轴）
                position: Qt.vector3d(1253.2, -2003.3, 543.9)
                eulerRotation.z: bridge.snapshot.doors[0] ? -root.doorOpenAngle : 0
                Behavior on eulerRotation.z {
                    NumberAnimation { duration: 450; easing.type: Easing.OutCubic }
                }
                Model {
                    id: door_FL
                    objectName: "Door_FL"
                    source: "meshes/door_FL_mesh.mesh"
                    position: Qt.vector3d(-1253.2, 2003.3, -543.9)
                    materials: [
                        body_color_material
                    ]
                }
            }
            Node {
                id: door_FR_hinge
                // glb mm 前外角铰链（门 bbox 前缘 x=1253.2，右外缘 y=-117.8）
                position: Qt.vector3d(1253.2, -117.8, 585.1)
                eulerRotation.z: bridge.snapshot.doors[1] ? root.doorOpenAngle : 0
                Behavior on eulerRotation.z {
                    NumberAnimation { duration: 450; easing.type: Easing.OutCubic }
                }
                Model {
                    id: door_FR
                    objectName: "Door_FR"
                    source: "meshes/door_FR_mesh.mesh"
                    position: Qt.vector3d(-1253.2, 117.8, -585.1)
                    materials: [
                        body_color_material
                    ]
                }
            }
            Node {
                id: door_RL_hinge
                // glb mm 前外角铰链（门 bbox 前缘 x=2279.6，左外缘 y=-2018.0）
                position: Qt.vector3d(2279.6, -2018.0, 600.3)
                eulerRotation.z: bridge.snapshot.doors[2] ? -root.doorOpenAngle : 0
                Behavior on eulerRotation.z {
                    NumberAnimation { duration: 450; easing.type: Easing.OutCubic }
                }
                Model {
                    id: door_RL
                    objectName: "Door_RL"
                    source: "meshes/door_RL_mesh.mesh"
                    position: Qt.vector3d(-2279.6, 2018.0, -600.3)
                    materials: [
                        body_color_material
                    ]
                }
            }
            Node {
                id: door_RR_hinge
                // glb mm 前外角铰链（门 bbox 前缘 x=2279.6，右外缘 y=-117.8）
                position: Qt.vector3d(2279.6, -117.8, 600.3)
                eulerRotation.z: bridge.snapshot.doors[3] ? root.doorOpenAngle : 0
                Behavior on eulerRotation.z {
                    NumberAnimation { duration: 450; easing.type: Easing.OutCubic }
                }
                Model {
                    id: door_RR
                    objectName: "Door_RR"
                    source: "meshes/door_RR_mesh.mesh"
                    position: Qt.vector3d(-2279.6, 117.8, -600.3)
                    materials: [
                        body_color_material
                    ]
                }
            }
            Model {
                id: projector_FL
                objectName: "Projector_FL"
                source: "meshes/projector_FL_mesh.mesh"
                materials: [
                    headlamp_FL_material
                ]
            }
            Model {
                id: projector_FR
                objectName: "Projector_FR"
                source: "meshes/projector_FR_mesh.mesh"
                materials: [
                    headlamp_FR_material
                ]
            }
            Model {
                id: headGlass_FL
                objectName: "HeadGlass_FL"
                source: "meshes/headGlass_FL_mesh.mesh"
                materials: [
                    headlamp_FL_material
                ]
            }
            Model {
                id: headGlass_FR
                objectName: "HeadGlass_FR"
                source: "meshes/headGlass_FR_mesh.mesh"
                materials: [
                    headlamp_FR_material
                ]
            }
            Model {
                id: tailGlass_RL
                objectName: "TailGlass_RL"
                source: "meshes/tailGlass_RL_mesh.mesh"
                materials: [
                    tail_RL_material
                ]
            }
            Model {
                id: tailGlass_RR
                objectName: "TailGlass_RR"
                source: "meshes/tailGlass_RR_mesh.mesh"
                materials: [
                    tail_RR_material
                ]
            }
            Model {
                id: headLight_FL
                objectName: "HeadLight_FL"
                source: "meshes/headLight_FL_mesh.mesh"
                materials: [
                    headlamp_FL_material
                ]
            }
            Model {
                id: headLight_FR
                objectName: "HeadLight_FR"
                source: "meshes/headLight_FR_mesh.mesh"
                materials: [
                    headlamp_FR_material
                ]
            }
            Model {
                id: tailLight_RL
                objectName: "TailLight_RL"
                source: "meshes/tailLight_RL_mesh.mesh"
                materials: [
                    tail_RL_material
                ]
            }
            Model {
                id: tailLight_RR
                objectName: "TailLight_RR"
                source: "meshes/tailLight_RR_mesh.mesh"
                materials: [
                    tail_RR_material
                ]
            }
            Model {
                id: tailGlass2_RL
                objectName: "TailGlass2_RL"
                source: "meshes/tailGlass2_RL_mesh.mesh"
                materials: [
                    tail_RL_material
                ]
            }
            Model {
                id: tailGlass2_RR
                objectName: "TailGlass2_RR"
                source: "meshes/tailGlass2_RR_mesh.mesh"
                materials: [
                    tail_RR_material
                ]
            }
            Model {
                id: tailLED_RL
                objectName: "TailLED_RL"
                source: "meshes/tailLED_RL_mesh.mesh"
                materials: [
                    tail_RL_material
                ]
            }
            Model {
                id: tailLED_RR
                objectName: "TailLED_RR"
                source: "meshes/tailLED_RR_mesh.mesh"
                materials: [
                    tail_RR_material
                ]
            }
        }
    }

    // Animations:
}
