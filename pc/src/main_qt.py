"""PC 上位机入口。

运行（SIM 离线）：pc/.venv/Scripts/python.exe src/main_qt.py
运行（物理总线）：pc/.venv/Scripts/python.exe src/main_qt.py --pcan
    （PCAN-USB 适配器后端；初始化失败弹窗提示，不静默回 SIM）
车门可重复验证：pc/.venv/Scripts/python.exe src/main_qt.py --verify-doors
    自动执行 关闭→半开(17.5°)→全开(35°)→3 次开关循环 序列，
    每态在 正视/俯视/透视/左侧/右侧 视角截图到 verify_out/，
    并对循环前后的关闭态截图做像素漂移比对，PASS/FAIL 以退出码返回。
U7 资产缺失回归：pc/.venv/Scripts/python.exe src/main_qt.py --verify-u7
    运行时把 Loader3D source 指向不存在的文件（不改真实资产），
    断言 status 变 Error 且错误提示覆盖层可见，截图留证，PASS/FAIL 以退出码返回。
"""

from __future__ import annotations

import os
import sys

from PySide6.QtCore import QEventLoop, QObject, QTimer
from PySide6.QtGui import QGuiApplication
from PySide6.QtQml import QQmlApplicationEngine
from PySide6.QtQuick import QQuickItem, QQuickWindow  # noqa: F401  注册 QQuick* 类型转换器（contentItem/grabWindow 需要）

from logger import log_event, setup_logging

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from qt_bridge import create_default_bridge  # noqa: E402

WINDOW_W, WINDOW_H = 1160, 700
# View3D 画布区域（Main.qml margins: L150 R150 T60 B130），漂移比对只取车模画布
VIEW_RECT = (150, 60, 1010, 570)   # x1, y1, x2, y2（窗口逻辑坐标）
VERIFY_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "verify_out")

# 视角：orbit(yaw, pitch, distance) —— 与 Main.qml 预设按钮一致
VIEWS = {
    "front": (0, 0, 560),
    "top": (0, 88, 620),
    "persp": (0, 48.7, 606),
    "left": (-90, 0, 560),
    "right": (90, 0, 560),
}


def run_verify(app: QGuiApplication, engine: QQmlApplicationEngine, bridge) -> int:
    win = engine.rootObjects()[0]
    orbit = win.findChild(QObject, "orbitState")
    car_root = win.findChild(QObject, "Root")
    if orbit is None or car_root is None:
        print("VERIFY FAIL: orbit/Root node not found", flush=True)
        return 2

    os.makedirs(VERIFY_DIR, exist_ok=True)
    shots: dict[str, object] = {}
    result = {"pass": True, "reasons": []}

    # 窗口置前并挪到屏幕下方（避开前台 IDE / 悬浮词典遮挡，保证抓屏抓到本应用窗口）
    win.setPosition(240, 330)
    win.raise_()
    win.requestActivate()

    content_item = win.property("contentItem")   # QQuickWindow contentItem，用于离屏抓图
    if content_item is None:
        print("VERIFY FAIL: contentItem not found", flush=True)
        return 2

    def set_view(name: str) -> None:
        yaw, pitch, dist = VIEWS[name]
        orbit.setProperty("yaw", yaw)
        orbit.setProperty("pitch", pitch)
        orbit.setProperty("distance", dist)

    def set_angle(deg: float) -> None:
        car_root.setProperty("doorOpenAngle", deg)

    def doors(states) -> None:
        for i, s in enumerate(states):
            bridge.requestDoor(i, 1 if s else 0)

    def grab(name: str) -> None:
        # 离屏渲染抓取整窗内容（不受 IDE/悬浮窗遮挡影响）：grabToImage 异步渲染，ready 后取 QImage
        result = content_item.grabToImage()
        loop = QEventLoop()
        result.ready.connect(loop.quit)
        loop.exec()
        img = result.image()
        shots[name] = img
        path = os.path.join(VERIFY_DIR, name + ".png")
        img.save(path)
        print(f"  shot -> {path}", flush=True)

    # ---- 序列：(延时ms, 动作)。每个状态先设视角/角度/门，再等待（快照轮询 100ms + 门动画 450ms + 余量）----
    steps = [
        (600,  lambda: doors([0, 0, 0, 0])),
        (1000, lambda: set_view("front")),
        (900,  lambda: grab("01_closed_front")),
        (100,  lambda: set_view("top")),
        (700,  lambda: grab("02_closed_top")),
        (100,  lambda: set_view("left")),
        (700,  lambda: grab("03_closed_left")),
        (100,  lambda: set_view("right")),
        (700,  lambda: grab("04_closed_right")),
        (100,  lambda: set_view("persp")),
        (700,  lambda: grab("05_closed_persp")),
        # 半开 17.5°（角度参数化：从基准姿态计算，非累加）
        (100,  lambda: (set_angle(17.5), set_view("left"))),
        (300,  lambda: doors([1, 1, 1, 1])),
        (1300, lambda: grab("06_half_left")),
        (100,  lambda: set_view("right")),
        (700,  lambda: grab("07_half_right")),
        # 目标角度 35°
        (100,  lambda: (set_angle(35.0), set_view("left"))),
        (1200, lambda: grab("08_open35_left")),
        (100,  lambda: set_view("right")),
        (700,  lambda: grab("09_open35_right")),
        (100,  lambda: set_view("top")),
        (700,  lambda: grab("10_open35_top")),
        (100,  lambda: set_view("persp")),
        (700,  lambda: grab("11_open35_persp")),
        # 关闭 → 3 次开关循环 → 关闭（漂移检查：姿态每次由基准变换计算，不得累积）
        (100,  lambda: doors([0, 0, 0, 0])),
        (1300, lambda: doors([1, 1, 1, 1])),
        (1300, lambda: doors([0, 0, 0, 0])),
        (1300, lambda: doors([1, 1, 1, 1])),
        (1300, lambda: doors([0, 0, 0, 0])),
        (1300, lambda: doors([1, 1, 1, 1])),
        (1300, lambda: doors([0, 0, 0, 0])),
        (1400, lambda: grab("12_closed_persp_after")),
        (100,  lambda: set_view("left")),
        (700,  lambda: grab("13_closed_left_after")),
        (100,  lambda: set_view("right")),
        (700,  lambda: grab("14_closed_right_after")),
    ]

    idx = 0
    timer = QTimer()
    timer.setSingleShot(True)

    def finish() -> None:
        # ---- 漂移比对：循环前后关闭态，只比车模画布区域 ----
        pairs = [
            ("05_closed_persp", "12_closed_persp_after"),
            ("03_closed_left", "13_closed_left_after"),
            ("04_closed_right", "14_closed_right_after"),
        ]
        print("\n=== 漂移比对（车模画布区域像素） ===", flush=True)
        for a, b in pairs:
            ia, ib = shots.get(a), shots.get(b)
            if ia is None or ib is None:
                result["pass"] = False
                result["reasons"].append(f"missing shot {a}/{b}")
                continue
            # 按 grab 实际分辨率缩放裁剪区（DPR 缩放适配）
            sx = ia.width() / WINDOW_W
            x1, y1, x2, y2 = VIEW_RECT
            ca = ia.copy(int(x1 * sx), int(y1 * sx), int((x2 - x1) * sx), int((y2 - y1) * sx))
            cb = ib.copy(int(x1 * sx), int(y1 * sx), int((x2 - x1) * sx), int((y2 - y1) * sx))
            ba, bb = bytes(ca.constBits()), bytes(cb.constBits())
            if len(ba) != len(bb):
                result["pass"] = False
                result["reasons"].append(f"{a} vs {b}: size mismatch")
                continue
            diff = sum(1 for x, y in zip(ba, bb) if x != y)
            ratio = diff / len(ba)
            status = "PASS" if ratio < 0.001 else "FAIL"
            if ratio >= 0.001:
                result["pass"] = False
                result["reasons"].append(f"{a} vs {b}: drift {ratio:.4%}")
            print(f"  {a} vs {b}: diff {ratio:.4%} -> {status}", flush=True)

        print("\n=== VERIFY RESULT: %s ===" % ("PASS" if result["pass"] else "FAIL"), flush=True)
        for r in result["reasons"]:
            print("  reason:", r, flush=True)
        app.exit(0 if result["pass"] else 1)

    def next_step() -> None:
        nonlocal idx
        if idx >= len(steps):
            finish()
            return
        delay, action = steps[idx]
        idx += 1
        try:
            action()
        except Exception as exc:  # noqa: BLE001
            print("VERIFY FAIL: step", idx, "raised", exc, flush=True)
            app.exit(2)
            return
        timer.start(delay)

    timer.timeout.connect(next_step)
    next_step()
    return app.exec()


def run_verify_u7(app: QGuiApplication, engine: QQmlApplicationEngine, bridge) -> int:
    """U7 回归：车模资产加载失败时 GUI 必须显示错误提示（不静默空白）。"""
    win = engine.rootObjects()[0]
    car_loader = win.findChild(QObject, "carLoader")
    overlay = win.findChild(QObject, "modelErrorOverlay")
    if car_loader is None or overlay is None:
        print("U7 VERIFY FAIL: carLoader/modelErrorOverlay not found", flush=True)
        return 2

    os.makedirs(VERIFY_DIR, exist_ok=True)
    content_item = win.property("contentItem")
    if content_item is None:
        print("U7 VERIFY FAIL: contentItem not found", flush=True)
        return 2

    result = {"pass": True, "reasons": []}

    def read_status() -> int:
        # QQuick3DLoader::Status 无 Python 转换器，经 QML 根属性（int）中转读取
        return int(win.property("carLoaderStatus") or 0)

    # Loader status 枚举：Null=0 Ready=1 Loading=2 Error=3
    status = read_status()
    if status != 1:
        result["pass"] = False
        result["reasons"].append(f"initial loader status={status} (expect Ready=1)")
    if overlay.property("visible") is not False:
        result["pass"] = False
        result["reasons"].append("initial overlay visible (expect False)")
    print(f"  initial: status={status} overlay.visible={overlay.property('visible')}", flush=True)

    # 运行时注入缺失资产：source 指向不存在文件（不触碰真实 meshes/）
    from PySide6.QtCore import QUrl

    missing = QUrl.fromLocalFile(os.path.join(
        os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
        "meshes", "__missing_u7__.qml"))
    car_loader.setProperty("source", missing)

    # 轮询等待 status 变 Error（Error 态覆盖层同步可见；2s 超时兜底）
    deadline = 2.0
    while read_status() != 3 and deadline > 0:
        loop = QEventLoop()
        QTimer.singleShot(50, loop.quit)
        loop.exec()
        deadline -= 0.05

    status = read_status()
    overlay_visible = overlay.property("visible")
    print(f"  after missing asset: status={status} overlay.visible={overlay_visible}", flush=True)
    if status != 3:
        result["pass"] = False
        result["reasons"].append(f"loader status={status} after missing asset (expect Error=3)")
    if overlay_visible is not True:
        result["pass"] = False
        result["reasons"].append("error overlay not visible after load failure")

    # 截图留证（离屏抓取整窗）
    grab_result = content_item.grabToImage()
    loop2 = QEventLoop()
    grab_result.ready.connect(loop2.quit)
    loop2.exec()
    path = os.path.join(VERIFY_DIR, "u7_missing_asset.png")
    grab_result.image().save(path)
    print(f"  shot -> {path}", flush=True)

    print("\n=== U7 VERIFY RESULT: %s ===" % ("PASS" if result["pass"] else "FAIL"), flush=True)
    for r in result["reasons"]:
        print("  reason:", r, flush=True)
    return 0 if result["pass"] else 1


def main() -> int:
    setup_logging(console=True)
    verify = "--verify-doors" in sys.argv
    verify_u7 = "--verify-u7" in sys.argv
    use_pcan = "--pcan" in sys.argv
    log_event(module="main", action="startup",
              text="PySide6 backend " + ("PCAN hardware mode" if use_pcan else "offline mode (SIM)")
                   + (" verify-doors" if verify else "")
                   + (" verify-u7" if verify_u7 else ""))

    app = QGuiApplication(sys.argv)
    engine = QQmlApplicationEngine()

    if use_pcan:
        from pcan_backend import PcanBackendError  # 局部导入：SIM 模式不碰 DLL

        from qt_bridge import create_default_bridge  # noqa: E402

        try:
            bridge = create_default_bridge(use_pcan=True)
        except PcanBackendError as exc:
            log_event(module="main", action="init_pcan", result="FAIL", level="ERROR", text=str(exc))
            from PySide6.QtWidgets import QMessageBox

            mbox = QMessageBox(QMessageBox.Critical, "硬件后端初始化失败",
                               f"PCAN-USB 物理总线不可用：\n{exc}\n\n"
                               "请检查：适配器已插入、驱动已装（PeakOemDrv.exe）、"
                               "未占用通道、bus 开关不在 BOOT 档。\n"
                               "本程序将以 SIM 离线模式继续。", parent=None)
            mbox.exec()
            use_pcan = False

    if not use_pcan:
        from qt_bridge import create_default_bridge  # noqa: E402

        bridge = create_default_bridge()
    engine.rootContext().setContextProperty("bridge", bridge)
    app.aboutToQuit.connect(bridge.close)  # 退出时反初始化硬件通道

    qml_path = os.path.join(
        os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "qml", "Main.qml"
    )
    engine.load(qml_path)
    if not engine.rootObjects():
        log_event(module="main", action="load_qml", result="FAIL", level="ERROR", text=qml_path)
        return 1

    log_event(module="main", action="load_qml", result="OK")
    if verify:
        return run_verify(app, engine, bridge)
    if verify_u7:
        return run_verify_u7(app, engine, bridge)
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
