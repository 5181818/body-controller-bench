// BCM COCKPIT 整车状态总览 —— Qt Quick 3D 座舱风格（参考用户提供的 HUD 设计图）
// 车模：Qt Quick 3D 几何体拼装（车身/舱盖/四门独立铰接/车轮/灯光件）
// 数据：只读 bridge.snapshot（QVariantMap），控制经 0x182 编码路径，不接触原始 CAN 字节
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick3D

ApplicationWindow {
    id: root
    width: 1160
    height: 700
    visible: true
    title: "BCM COCKPIT — 车身控制器台架 (SIM 离线)"
    color: "#070b14"

    // 快照快捷引用
    readonly property var snap: bridge.snapshot
    // 灯光闪烁相位（500ms 半周期）：统一由 bridge（QTimer）提供，HUD 与车模灯组共用
    readonly property bool blinkOn: bridge.blinkOn
    // U7：车模 Loader3D 状态（Null=0 Ready=1 Loading=2 Error=3），int 暴露给验证脚本
    //（PySide6 无 QQuick3DLoader::Status 转换器，直接 property("status") 会抛异常）
    readonly property int carLoaderStatus: carLoader.status
    // 诊断面板浮层开关（顶栏按钮切换；请求经 Qt worker 线程，不阻塞主线程）
    property bool diagOpen: false

    // ===================== 轨道相机状态（单一状态源：yaw/pitch/distance） =====================
    // 交互入口：View3D 内 orbitArea（左键拖拽旋转 / 滚轮缩放）+ 右下角预设视角按钮
    // 只影响渲染层，不改业务数据流
    QtObject {
        id: orbit
        objectName: "orbitState"   // 供验证脚本（--verify-doors）驱动预设视角
        property real yaw: 0        // 绕车模竖轴旋转（度），0=车头正对相机（-Z 方向看 +Z）
        property real pitch: 48.7   // 俯仰角（度），0=水平平视，88≈正俯视
        property real distance: 606 // 视距（相机到轨道中心），限 [220, 1200]
    }

    ParallelAnimation {
        id: camAnim   // 预设视角平滑过渡（450ms OutCubic），拖拽即 stop() 接管
        property real tYaw: 0
        property real tPitch: 48.7
        property real tDist: 606
        NumberAnimation { target: orbit; property: "yaw"; to: camAnim.tYaw; duration: 450; easing.type: Easing.OutCubic }
        NumberAnimation { target: orbit; property: "pitch"; to: camAnim.tPitch; duration: 450; easing.type: Easing.OutCubic }
        NumberAnimation { target: orbit; property: "distance"; to: camAnim.tDist; duration: 450; easing.type: Easing.OutCubic }
    }

    Timer {
        id: inertiaTimer   // 松手惯性：速度指数衰减，平滑停止（spec §2.1 damping）
        interval: 16
        repeat: true
        running: false
        onTriggered: {
            orbit.yaw += orbitArea.vYaw
            orbit.pitch = Math.max(-5, Math.min(88, orbit.pitch + orbitArea.vPitch))
            orbitArea.vYaw *= 0.92
            orbitArea.vPitch *= 0.92
            if (Math.abs(orbitArea.vYaw) < 0.05 && Math.abs(orbitArea.vPitch) < 0.05)
                inertiaTimer.stop()
        }
    }

    function goPreset(yaw, pitch, dist) {
        camAnim.tYaw = yaw
        camAnim.tPitch = pitch
        camAnim.tDist = dist
        inertiaTimer.stop()
        camAnim.restart()
    }

    // ===================== 背景：暗色 + 网格 =====================
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0; color: "#0b1122" }
            GradientStop { position: 0.55; color: "#070b14" }
            GradientStop { position: 1; color: "#0a1626" }
        }
        Canvas {
            anchors.fill: parent
            onPaint: {
                var ctx = getContext("2d");
                ctx.strokeStyle = Qt.rgba(0.1, 0.55, 0.6, 0.10);
                ctx.lineWidth = 1;
                for (var x = 0; x < width; x += 44) {
                    ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, height); ctx.stroke();
                }
                for (var y = 0; y < height; y += 44) {
                    ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(width, y); ctx.stroke();
                }
            }
        }
    }

    // ===================== 主布局 =====================
    Item {
        anchors.fill: parent

        // ---- 顶栏 ----
        RowLayout {
            id: topBar
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.margins: 14
            spacing: 14
            Label {
                text: "整车状态总览"
                color: "#e8f6ff"; font.pixelSize: 20; font.bold: true
            }
            ColumnLayout {
                spacing: 0
                Label { text: "BCM COCKPIT"; color: "#18e0d0"; font.pixelSize: 13; font.bold: true; font.letterSpacing: 3 }
                Label { text: "STM32F407 · FREERTOS · LVGL / LIVE 3D"; color: "#5a7a8a"; font.pixelSize: 9; font.letterSpacing: 1 }
            }
            Item { Layout.fillWidth: true }
            Rectangle {
                implicitWidth: onlineRow.width + 20; implicitHeight: 30; radius: 15
                color: snap.ecu_online ? "#0e2a22" : "#2a1214"; border.color: snap.ecu_online ? "#18e0d0" : "#ff3b30"
                Row {
                    id: onlineRow
                    anchors.centerIn: parent; spacing: 8
                    Rectangle { width: 8; height: 8; radius: 4; anchors.verticalCenter: parent.verticalCenter
                                color: snap.ecu_online ? "#18e0d0" : "#ff3b30" }
                    Label { text: snap.ecu_online ? "ONLINE" : "OFFLINE"; color: snap.ecu_online ? "#18e0d0" : "#ff3b30"
                            font.pixelSize: 12; font.bold: true; font.letterSpacing: 2; anchors.verticalCenter: parent.verticalCenter }
                }
            }
            Label { text: "FW " + snap.fw_version + " · " + snap.mode
                    + (snap.fault ? "  ⚠ 故障" : ""); color: snap.fault ? "#ff9f43" : "#7a95a5"; font.pixelSize: 12 }
            Button {
                id: diagToggle
                checkable: true
                checked: root.diagOpen
                Layout.preferredHeight: 30
                text: ""
                background: Rectangle {
                    radius: 15
                    color: diagToggle.checked ? "#0e2a22" : "#0d1626"
                    border.color: diagToggle.checked ? "#18e0d0" : "#28414f"
                }
                contentItem: Label {
                    text: "诊断 DIAG"; anchors.centerIn: parent
                    color: diagToggle.checked ? "#18e0d0" : "#9ab4c0"
                    font.pixelSize: 12; font.bold: true
                }
                onClicked: root.diagOpen = !root.diagOpen
            }
            Rectangle {
                color: "#3a2f10"; border.color: "#ffb300"; radius: 4
                implicitWidth: simLabel.width + 14; implicitHeight: 26
                Label { id: simLabel; text: "SIM 模拟数据"; color: "#ffb300"; anchors.centerIn: parent; padding: 3; font.pixelSize: 11 }
            }
        }

        // ---- 左列：门控制 ----
        ColumnLayout {
            id: leftPanel
            anchors.left: parent.left; anchors.leftMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            spacing: 10
            Label { text: "车门 / DOORS"; color: "#5a7a8a"; font.pixelSize: 10; font.letterSpacing: 2 }
            Repeater {
                model: ["左前门", "右前门", "左后门", "右后门"]
                Button {
                    id: doorBtn
                    property bool isOpen: snap.doors[index]
                    Layout.preferredWidth: 118
                    Layout.preferredHeight: 46
                    text: ""
                    background: Rectangle {
                        radius: 8
                        color: doorBtn.isOpen ? "#123a3a" : "#0d1626"
                        border.color: doorBtn.isOpen ? "#18e0d0" : "#28414f"
                        border.width: doorBtn.isOpen ? 2 : 1
                    }
                    contentItem: ColumnLayout {
                        anchors.centerIn: parent
                        spacing: 0
                        Label { text: modelData; color: doorBtn.isOpen ? "#18e0d0" : "#9ab4c0"; font.pixelSize: 13; Layout.alignment: Qt.AlignHCenter }
                        Label { text: doorBtn.isOpen ? "OPEN" : "CLOSE"; color: doorBtn.isOpen ? "#18e0d0" : "#5a7a8a"
                                font.pixelSize: 9; font.letterSpacing: 2; Layout.alignment: Qt.AlignHCenter }
                    }
                    onClicked: bridge.requestDoor(index, snap.doors[index] ? 0 : 1)
                }
            }
        }

        // ---- 右列：灯光/故障 ----
        ColumnLayout {
            id: rightPanel
            anchors.right: parent.right; anchors.rightMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            spacing: 10
            Label { text: "灯光 / LIGHTS"; color: "#5a7a8a"; font.pixelSize: 10; font.letterSpacing: 2; Layout.alignment: Qt.AlignRight }
            Repeater {
                // 静态模型：不依赖 snap，避免 100ms 快照刷新导致 delegate 重建吃掉点击；
                // 激活状态在 delegate 内绑定快照
                model: [
                    { label: "左转向", sub: "TURN L", kind: "turn", idx: 0 },
                    { label: "右转向", sub: "TURN R", kind: "turn", idx: 1 },
                    { label: "双闪",   sub: "HAZARD", kind: "hazard", idx: 0 },
                    { label: "故障注入", sub: "FAULT", kind: "fault", idx: 0 }
                ]
                Button {
                    id: lightBtn
                    required property var modelData
                    property bool isActive: modelData.kind === "turn" ? snap.lights[modelData.idx]
                                          : modelData.kind === "hazard" ? snap.lights[2]
                                          : (!!snap.fault || snap.dtcs[0].state === "ACTIVE")
                    Layout.preferredWidth: 118
                    Layout.preferredHeight: 46
                    text: ""
                    background: Rectangle {
                        radius: 8
                        color: lightBtn.isActive ? "#3a2210" : "#0d1626"
                        border.color: lightBtn.isActive ? "#ffb300" : "#28414f"
                        border.width: lightBtn.isActive ? 2 : 1
                    }
                    contentItem: ColumnLayout {
                        anchors.centerIn: parent
                        spacing: 0
                        Label { text: modelData.label; color: lightBtn.isActive ? "#ffb300" : "#9ab4c0"; font.pixelSize: 13; Layout.alignment: Qt.AlignHCenter }
                        Label { text: modelData.sub + (lightBtn.isActive ? " ON" : " OFF"); color: lightBtn.isActive ? "#ffb300" : "#5a7a8a"
                                font.pixelSize: 9; font.letterSpacing: 2; Layout.alignment: Qt.AlignHCenter }
                    }
                    onClicked: {
                        var v = lightBtn.isActive ? 0 : 1
                        if (modelData.kind === "turn")
                            bridge.requestTurn(modelData.idx, v)
                        else if (modelData.kind === "hazard")
                            bridge.requestHazard(v)
                        else
                            bridge.requestFaultInject(v)
                    }
                }
            }
        }

        // ---- 中央 3D 车模 ----
        View3D {
            id: carView
            anchors.fill: parent
            anchors.leftMargin: 150
            anchors.rightMargin: 150
            anchors.topMargin: 60
            anchors.bottomMargin: 130

            environment: SceneEnvironment {
                backgroundMode: SceneEnvironment.Transparent
                antialiasingMode: SceneEnvironment.MSAA
                antialiasingQuality: SceneEnvironment.High
            }

            // 相机：轨道 rig——rig 绕轨道中心转 yaw，pitch 节点转俯仰，相机挂在 +Z 视距处
            // 轨道中心 (0,25,0) ≈ 车模中部
            Node {
                id: camRig
                position: Qt.vector3d(0, 25, 0)
                eulerRotation.y: orbit.yaw
                Node {
                    id: camPitch
                    eulerRotation.x: -orbit.pitch
                    PerspectiveCamera {
                        id: camera
                        position: Qt.vector3d(0, 0, orbit.distance)
                        fieldOfView: 36
                    }
                }
            }

            // 灯光
            DirectionalLight {
                eulerRotation.x: -55
                eulerRotation.y: 25
                brightness: 1.4
                ambientColor: Qt.rgba(0.25, 0.4, 0.5, 1)
            }
            PointLight {
                position: Qt.vector3d(0, 260, 120)
                color: "#1898c8"
                brightness: 220
                quadraticFade: 0.0006
            }

            // 地面光环（车底 glow 垫）
            Node {
                Model {
                    position: Qt.vector3d(0, -1, 0)
                    source: "#Cylinder"
                    scale: Qt.vector3d(1.35, 0.005, 1.35)
                    materials: PrincipledMaterial {
                        baseColor: "#0a2a3a"
                        metalness: 0
                        roughness: 1
                        opacity: 0.55
                    }
                }
                Model {
                    position: Qt.vector3d(0, 0.5, 0)
                    source: "#Cylinder"
                    scale: Qt.vector3d(1.1, 0.004, 1.1)
                    materials: PrincipledMaterial {
                        baseColor: "#0fb6c8"
                        emissiveFactor: Qt.vector3d(0.5, 2.2, 2.4)
                        opacity: 0.35
                    }
                }
            }

            // ================= 车模 =================
            Node {
                id: car

                // -- 真车模：BMW 730Li（split 版：车门/灯组网格已从车身拆分为独立网格） --
                // 门旋转/灯发光绑定在生成件内（postprocess_balsam.py 注入，读 bridge.snapshot/blinkOn）
                // 生成件单位 mm，已含 Y-up 四元数：长 5210(X) × 高 1470(Y) × 宽 2137(Z)
                // 缩放 0.03647 → 长度 190；绕 Y -90° 对齐场景 Z 轴后平移居中
                // 注意：必须用 Loader3D——普通 Loader 的父级是非 Node Item，会把 3D 节点断成独立场景根
                Loader3D {
                    id: carLoader
                    objectName: "carLoader"   // U7：供验证脚本检查 status / 运行时注入缺失资产
                    source: "../meshes/Node2011_bmw_730_li_split.qml"
                    scale: Qt.vector3d(0.03647, 0.03647, 0.03647)
                    eulerRotation.y: -90
                    position: Qt.vector3d(39, 0, -95)   // 旋转后补偿居中：x'=-z(0..78)→+39，z'=x(0..190)→-95
                }
            }

            // ---- 鼠标轨道交互（spec §2.1）：左键拖拽旋转 + 滚轮缩放 ----
            // 右键平移与触摸手势：本轮不实现（后续迭代），见交付说明
            MouseArea {
                id: orbitArea
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton
                property real lastX: 0
                property real lastY: 0
                property real vYaw: 0      // 拖拽速度（度/事件），松手后供惯性用
                property real vPitch: 0
                onPressed: function(mouse) {
                    camAnim.stop()          // 拖拽立即接管，打断预设动画（spec §2.2）
                    inertiaTimer.stop()
                    lastX = mouse.x; lastY = mouse.y
                    vYaw = 0; vPitch = 0
                }
                onPositionChanged: function(mouse) {
                    if (!pressed) return
                    var dx = mouse.x - lastX
                    var dy = mouse.y - lastY
                    lastX = mouse.x; lastY = mouse.y
                    vYaw = dx * 0.35
                    vPitch = dy * 0.35
                    orbit.yaw += vYaw
                    orbit.pitch = Math.max(-5, Math.min(88, orbit.pitch + vPitch))
                }
                onReleased: inertiaTimer.restart()
                onCanceled: inertiaTimer.restart()
                onWheel: function(wheel) {
                    camAnim.stop()
                    orbit.distance = Math.max(220, Math.min(1200,
                        orbit.distance * (wheel.angleDelta.y > 0 ? 0.9 : 1.1)))
                }
            }
        }

        // ---- U7 车模资产加载失败提示（Loader3D status==Error，替代静默空白画布） ----
        // 覆盖层与 View3D 同区域（margins 一致），仅加载失败时可见；正常态不拦截轨道交互
        Rectangle {
            id: modelErrorOverlay
            objectName: "modelErrorOverlay"   // 供 --verify-u7 断言可见性
            anchors.left: parent.left; anchors.leftMargin: 150
            anchors.right: parent.right; anchors.rightMargin: 150
            anchors.top: parent.top; anchors.topMargin: 60
            anchors.bottom: parent.bottom; anchors.bottomMargin: 130
            visible: carLoader.status === Loader.Error
            color: "#101b2ae0"
            radius: 10
            border.color: "#ff9f43"; border.width: 1
            ColumnLayout {
                anchors.centerIn: parent
                spacing: 10
                Label { text: "⚠ 3D 车模资产加载失败"; color: "#ffb300"; font.pixelSize: 18; font.bold: true; Layout.alignment: Qt.AlignHCenter }
                Label { text: "balsam 生成件缺失或损坏：meshes/Node2011_bmw_730_li_split.qml"; color: "#9ab4c0"; font.pixelSize: 12; Layout.alignment: Qt.AlignHCenter }
                Label { text: "重新生成：pyside6-balsam assets\\2011_bmw_730_li_split.glb -o meshes\\ → postprocess_balsam.py"; color: "#5a7a8a"; font.pixelSize: 10; Layout.alignment: Qt.AlignHCenter }
                Label { text: "车身控制 / 灯光 / 诊断 / OTA 功能不受影响，仍可正常操作"; color: "#5a7a8a"; font.pixelSize: 10; Layout.alignment: Qt.AlignHCenter }
            }
        }

        // ---- 预设视角按钮（spec §2.2/§2.3）：车模画布右下角，不遮挡车模 ----
        ColumnLayout {
            anchors.right: parent.right
            anchors.rightMargin: 162
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 128
            spacing: 6
            Repeater {
                model: [
                    { cn: "俯视",   en: "TOP VIEW",   y: 0,   p: 88,   d: 620 },
                    { cn: "左侧视", en: "LEFT VIEW",  y: -90, p: 0,    d: 560 },
                    { cn: "右侧视", en: "RIGHT VIEW", y: 90,  p: 0,    d: 560 },
                    { cn: "正视",   en: "FRONT VIEW", y: 0,   p: 0,    d: 560 },
                    { cn: "复位",   en: "RESET VIEW", y: 0,   p: 48.7, d: 606 }
                ]
                delegate: Button {
                    id: viewBtn
                    required property var modelData
                    Layout.preferredWidth: 104
                    Layout.preferredHeight: 40
                    text: ""
                    background: Rectangle {
                        radius: 7
                        color: viewBtn.pressed || viewBtn.hovered ? "#12273a" : "#0d1626cc"
                        border.color: "#2e5878"
                        border.width: 1
                    }
                    contentItem: ColumnLayout {
                        anchors.centerIn: parent
                        spacing: 0
                        Label { text: modelData.cn; color: "#9fd8e8"; font.pixelSize: 12; font.bold: true; Layout.alignment: Qt.AlignHCenter }
                        Label { text: modelData.en; color: "#54728a"; font.pixelSize: 7; font.letterSpacing: 1; Layout.alignment: Qt.AlignHCenter }
                    }
                    onClicked: root.goPreset(modelData.y, modelData.p, modelData.d)
                }
            }
        }

        // ---- 底栏：DTC + CAN 统计 ----
        RowLayout {
            id: bottomBar
            anchors.left: parent.left; anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.margins: 14
            spacing: 8

            Repeater {
                model: 5   // 静态数量，DTC 数据在 delegate 内绑定快照（防重建吃点击）
                delegate: Rectangle {
                    id: dtcCard
                    required property int index
                    readonly property var dtc: snap.dtcs[index]
                    Layout.preferredWidth: 128
                    Layout.preferredHeight: 52
                    radius: 8
                    color: dtcCard.dtc.state === "ACTIVE" ? "#2a1214" : "#0d1626"
                    border.color: dtcCard.dtc.state === "ACTIVE" ? "#ff3b30"
                               : dtcCard.dtc.state === "RECOVERED" ? "#18c860"
                               : dtcCard.dtc.state === "CLEARED" ? "#5a7a8a" : "#22323f"
                    ColumnLayout {
                        anchors.centerIn: parent
                        spacing: 0
                        Label { text: "D" + dtcCard.dtc.index + " " + dtcCard.dtc.name
                                color: "#7a95a5"; font.pixelSize: 9; Layout.alignment: Qt.AlignHCenter }
                        Label { text: dtcCard.dtc.stateText
                                color: dtcCard.dtc.state === "ACTIVE" ? "#ff3b30"
                                     : dtcCard.dtc.state === "RECOVERED" ? "#18c860"
                                     : dtcCard.dtc.state === "CLEARED" ? "#9ab4c0" : "#54626e"
                                font.pixelSize: 13; font.bold: true; Layout.alignment: Qt.AlignHCenter }
                        Label { text: "次数 " + dtcCard.dtc.count
                                color: "#54626e"; font.pixelSize: 9; Layout.alignment: Qt.AlignHCenter }
                    }
                }
            }

            Button {
                id: clrBtn
                Layout.preferredHeight: 52
                text: "CLR ALL"
                background: Rectangle { radius: 8; color: clrBtn.down ? "#301010" : "#1a0f10"; border.color: "#a03030" }
                contentItem: Label { text: "清除DTC\nCLR ALL"; color: "#ff7070"; horizontalAlignment: Text.AlignHCenter; font.pixelSize: 11 }
                onClicked: bridge.requestDtcClearAll()
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignBottom
                spacing: 2
                Label {
                    color: "#5a7a8a"; font.pixelSize: 10
                    text: {
                        var s = snap.can_stats;
                        return "通信计数 / COUNTERS   RX " + s.rx_frames
                            + "  (0x180:" + s.rx_status + " 0x181:" + s.rx_dtc
                            + " unk:" + s.rx_unknown + " inv:" + s.rx_invalid + ")"
                            + "   roll丢失 " + s.roll_lost + "  超时 " + s.ecu_timeouts;
                    }
                }
                Label {
                    color: snap.last_ack.indexOf("ack1") >= 0 ? "#18c860" : "#ffb300"
                    font.pixelSize: 10
                    text: "最新回执 / ACK   " + snap.last_ack
                }
            }
        }

        // ---- OTA 升级条（悬浮于底栏上方；收发在后台线程，GUI 不阻塞）----
        Rectangle {
            id: otaBar
            anchors.left: parent.left; anchors.right: parent.right
            anchors.bottom: bottomBar.top
            anchors.margins: 14
            height: 44
            radius: 8
            color: "#0d1626"
            border.color: bridge.otaRunning ? "#ffb300" : "#22323f"

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10; anchors.rightMargin: 10
                spacing: 8

                Label {
                    text: "OTA"
                    color: "#18e0d0"; font.pixelSize: 12; font.bold: true
                }

                TextField {
                    id: otaPathField
                    Layout.fillWidth: true
                    text: bridge.otaDefaultPath
                    enabled: !bridge.otaRunning
                    color: "#cfe8f5"; font.pixelSize: 10
                    selectByMouse: true
                    background: Rectangle {
                        radius: 5; color: "#0a1220"; border.color: "#22323f"
                    }
                }

                Button {
                    id: otaStartBtn
                    text: "开始升级"
                    enabled: !bridge.otaRunning
                    Layout.preferredWidth: 82
                    Layout.preferredHeight: 28
                    background: Rectangle {
                        radius: 6
                        color: otaStartBtn.enabled ? (otaStartBtn.down ? "#0e3a34" : "#123028") : "#141c28"
                        border.color: otaStartBtn.enabled ? "#18e0d0" : "#22323f"
                    }
                    contentItem: Label {
                        text: otaStartBtn.text
                        color: otaStartBtn.enabled ? "#18e0d0" : "#54626e"
                        font.pixelSize: 10
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    onClicked: bridge.startOta(otaPathField.text)
                }

                Button {
                    id: otaAbortBtn
                    text: "中止"
                    enabled: bridge.otaRunning
                    Layout.preferredWidth: 52
                    Layout.preferredHeight: 28
                    background: Rectangle {
                        radius: 6
                        color: otaAbortBtn.enabled ? "#1a0f10" : "#141c28"
                        border.color: otaAbortBtn.enabled ? "#a03030" : "#22323f"
                    }
                    contentItem: Label {
                        text: otaAbortBtn.text
                        color: otaAbortBtn.enabled ? "#ff7070" : "#54626e"
                        font.pixelSize: 10
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    onClicked: bridge.abortOta()
                }

                // 进度条（手绘，避免默认控件在深色主题下的样式差异）
                Rectangle {
                    Layout.preferredWidth: 130
                    Layout.preferredHeight: 8
                    radius: 4
                    color: "#0a1220"
                    border.color: "#22323f"
                    Rectangle {
                        width: parent.width * Math.min(1, bridge.otaProgress / 100)
                        height: parent.height
                        radius: 4
                        color: bridge.otaOk ? "#18c860" : "#18e0d0"
                    }
                }

                Label {
                    Layout.preferredWidth: 230
                    text: bridge.otaStatus
                    color: bridge.otaOk ? "#18c860"
                         : bridge.otaRunning ? "#ffb300" : "#7a95a5"
                    font.pixelSize: 10
                    elide: Text.ElideRight
                }
            }
        }

        // ---- 诊断面板（顶栏按钮开关）：UDS 0x700/0x708，请求经 Qt worker 线程执行，
        //      结果由 bridge.diagPanel（DiagPanel）信号回 GUI 线程更新属性，界面只读 ----
        Rectangle {
            id: diagOverlay
            visible: root.diagOpen
            anchors.centerIn: parent
            width: 780
            height: 500
            radius: 10
            color: "#0c1524f2"
            border.color: "#2e5878"

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 16
                spacing: 8

                // 标题行
                RowLayout {
                    Layout.fillWidth: true
                    Label { text: "诊断面板 / UDS DIAG"; color: "#18e0d0"; font.pixelSize: 16; font.bold: true }
                    Label { text: "0x700 REQ · 0x708 RSP · worker 线程收发"; color: "#54728a"; font.pixelSize: 9 }
                    Item { Layout.fillWidth: true }
                    Button {
                        id: diagCloseBtn
                        Layout.preferredWidth: 64
                        Layout.preferredHeight: 26
                        text: ""
                        background: Rectangle {
                            radius: 6
                            color: diagCloseBtn.down ? "#1a0f10" : "#141c28"
                            border.color: "#a03030"
                        }
                        contentItem: Label { text: "关闭 ✕"; color: "#ff7070"; horizontalAlignment: Text.AlignHCenter; font.pixelSize: 11 }
                        onClicked: root.diagOpen = false
                    }
                }

                // DID 快读（0x22）
                Label { text: "DID 读取 / READ DATA BY IDENTIFIER (0x22)"; color: "#5a7a8a"; font.pixelSize: 10; font.letterSpacing: 1 }
                RowLayout {
                    spacing: 6
                    Repeater {
                        model: [
                            { did: 0xF100, name: "固件版本" },
                            { did: 0x0100, name: "门态" },
                            { did: 0x0101, name: "灯态" },
                            { did: 0xF101, name: "ECU模式" },
                            { did: 0xF102, name: "CAN统计" },
                            { did: 0xF103, name: "OTA状态" },
                            { did: 0xF104, name: "健康" }
                        ]
                        delegate: Button {
                            id: didBtn
                            required property var modelData
                            Layout.preferredWidth: 92
                            Layout.preferredHeight: 40
                            enabled: !bridge.diagPanel.busy && !bridge.otaRunning
                            text: ""
                            background: Rectangle {
                                radius: 6
                                color: didBtn.enabled ? (didBtn.down ? "#0e3a34" : "#0d1626") : "#141c28"
                                border.color: didBtn.enabled ? "#2e5878" : "#22323f"
                            }
                            contentItem: ColumnLayout {
                                anchors.centerIn: parent
                                spacing: 0
                                Label { text: didBtn.modelData.name
                                        color: didBtn.enabled ? "#9fd8e8" : "#54626e"
                                        font.pixelSize: 11; Layout.alignment: Qt.AlignHCenter }
                                Label { text: "0x" + ("0000" + didBtn.modelData.did.toString(16).toUpperCase()).slice(-4)
                                        color: "#54728a"; font.pixelSize: 8; Layout.alignment: Qt.AlignHCenter }
                            }
                            onClicked: bridge.diagPanel.readDid(didBtn.modelData.did)
                        }
                    }
                }

                // DTC 查询/清除（0x19 / 0x14，清除含复读验证）
                Label { text: "DTC 查询与清除 / 0x19 0x14"; color: "#5a7a8a"; font.pixelSize: 10; font.letterSpacing: 1 }
                RowLayout {
                    spacing: 6
                    Repeater {
                        model: [
                            { label: "查询全部 DTC", act: "readAll" },
                            { label: "DTC 计数", act: "count" },
                            { label: "清除全部 (0x14)", act: "clearAll" }
                        ]
                        delegate: Button {
                            id: dtcOpBtn
                            required property var modelData
                            Layout.preferredWidth: 130
                            Layout.preferredHeight: 36
                            enabled: !bridge.diagPanel.busy && !bridge.otaRunning
                            text: ""
                            background: Rectangle {
                                radius: 6
                                color: dtcOpBtn.enabled ? (dtcOpBtn.down ? "#12273a" : "#0d1626") : "#141c28"
                                border.color: dtcOpBtn.enabled ? "#2e5878" : "#22323f"
                            }
                            contentItem: Label {
                                text: dtcOpBtn.modelData.label
                                color: dtcOpBtn.enabled ? "#9fd8e8" : "#54626e"
                                horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                                font.pixelSize: 11
                            }
                            onClicked: {
                                if (dtcOpBtn.modelData.act === "readAll")
                                    bridge.diagPanel.readDtcAll()
                                else if (dtcOpBtn.modelData.act === "count")
                                    bridge.diagPanel.readDtcCount()
                                else
                                    bridge.diagPanel.clearDtc(0xFF)
                            }
                        }
                    }
                }

                // 原始请求（SID 打头，不带 PCI，单帧 ≤7 字节）
                Label { text: "原始请求 / RAW（SID 打头，不带 PCI，单帧 ≤7 字节）"; color: "#5a7a8a"; font.pixelSize: 10; font.letterSpacing: 1 }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    TextField {
                        id: rawField
                        Layout.fillWidth: true
                        placeholderText: "如：22 F1 00 · 10 01（负向，回 NRC 0x11）"
                        enabled: !bridge.diagPanel.busy && !bridge.otaRunning
                        color: "#cfe8f5"; font.pixelSize: 11
                        selectByMouse: true
                        background: Rectangle { radius: 5; color: "#0a1220"; border.color: "#22323f" }
                        onAccepted: bridge.diagPanel.rawRequest(rawField.text)
                    }
                    Button {
                        id: rawSendBtn
                        Layout.preferredWidth: 86
                        Layout.preferredHeight: 32
                        enabled: !bridge.diagPanel.busy && !bridge.otaRunning
                        text: ""
                        background: Rectangle {
                            radius: 6
                            color: rawSendBtn.enabled ? (rawSendBtn.down ? "#0e3a34" : "#123028") : "#141c28"
                            border.color: rawSendBtn.enabled ? "#18e0d0" : "#22323f"
                        }
                        contentItem: Label {
                            text: "发送"
                            color: rawSendBtn.enabled ? "#18e0d0" : "#54626e"
                            horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                            font.pixelSize: 11
                        }
                        onClicked: bridge.diagPanel.rawRequest(rawField.text)
                    }
                }

                // 状态行
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Rectangle {
                        width: 10; height: 10; radius: 5
                        color: bridge.diagPanel.busy ? "#ffb300" : "#18c860"
                    }
                    Label {
                        Layout.fillWidth: true
                        text: bridge.diagPanel.status
                        color: bridge.diagPanel.busy ? "#ffb300" : "#9ab4c0"
                        font.pixelSize: 11
                        elide: Text.ElideRight
                    }
                    Button {
                        id: diagClrLogBtn
                        Layout.preferredWidth: 72
                        Layout.preferredHeight: 24
                        text: ""
                        background: Rectangle {
                            radius: 6
                            color: diagClrLogBtn.down ? "#12273a" : "#0d1626"
                            border.color: "#28414f"
                        }
                        contentItem: Label { text: "清空日志"; color: "#7a95a5"; horizontalAlignment: Text.AlignHCenter; font.pixelSize: 10 }
                        onClicked: bridge.diagPanel.clearLog()
                    }
                }

                // 结果日志（最新在上，保留 12 条）
                ListView {
                    id: diagLogView
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    spacing: 4
                    model: bridge.diagPanel.log
                    delegate: Rectangle {
                        required property var modelData
                        width: diagLogView.width
                        height: logText.implicitHeight + 12
                        radius: 6
                        color: modelData.ok ? "#0d1f18" : "#1f0d10"
                        border.color: modelData.ok ? "#1a5a40" : "#5a2020"
                        RowLayout {
                            anchors.fill: parent
                            anchors.margins: 6
                            spacing: 8
                            Label { text: modelData.time; color: "#54728a"; font.pixelSize: 9 }
                            Label { text: modelData.kind; color: modelData.ok ? "#18c860" : "#ff7070"; font.pixelSize: 10; font.bold: true }
                            Label {
                                id: logText
                                Layout.fillWidth: true
                                text: modelData.text
                                color: "#cfe8f5"; font.pixelSize: 10
                                wrapMode: Text.WrapAnywhere
                            }
                        }
                    }
                    Label {
                        anchors.centerIn: parent
                        visible: diagLogView.count === 0
                        text: "暂无诊断记录——点击上方按钮发起请求"
                        color: "#54626e"; font.pixelSize: 11
                    }
                }
            }
        }
    }
}
