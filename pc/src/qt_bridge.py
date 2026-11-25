"""Qt 桥（任务书 §14）：快照 → Qt 属性/信号，控制按钮 → 0x182 编码路径。

规则：
    - GUI 不解析原始 CAN 字节：QML 只读 snapshot（QVariantMap）
    - 控制操作只调用 backend.send_ctrl_req（内部经 can_protocol 编码），
      界面不本地伪造结果；ack 原样透出
    - 定时器 100ms 拉取模拟帧 + 在线超时检测，单线程（GUI 线程）内闭环，
      离线阶段无工作线程；接入硬件后帧收发移入后端线程，快照经信号投递
    - 诊断面板（DiagPanel）：0x700/0x708 请求在 worker 线程执行（任务书
      红线：诊断不得阻塞 Qt 主线程），总线访问经 _bus_lock 与 GUI 轮询
      串行化，诊断轮询剥离出的周期帧回投状态模型
"""

from __future__ import annotations

import os
import threading
import time
from typing import List, Optional

from PySide6.QtCore import QObject, Property, QTimer, Signal, Slot

from can_protocol import (
    CAN_ID_DIAG_RSP,
    DIAG_SF_MAX_PAYLOAD,
    encode_read_did,
)
from diagnostic_service import DiagTimeoutError, DiagnosticService, describe_nrc
from dtc_service import DtcService
from can_manager import (
    CTRL_TYPE_DTC_CLEAR,
    CTRL_TYPE_DOOR,
    CTRL_TYPE_FAULT_INJECT,
    CTRL_TYPE_HAZARD,
    CTRL_TYPE_TURN,
    DTC_CLEAR_ALL,
    CanBackend,
    SimEcuBackend,
)
from ecu_state import EcuStateModel
from firmware import load_hex
from logger import log_event
from ota_service import OtaService
from simulator import ACK_OK, SimEcu

POLL_INTERVAL_MS = 100

_PROJECT_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
_DEFAULT_HEX = os.path.join(
    _PROJECT_ROOT, "STM32", "BodyCtrl", "MDK-ARM", "BodyCtrl", "BodyCtrl.hex"
)


def _resolve_hex_path(path: str) -> str:
    """GUI 相对路径按项目根解析（bat 启动时进程 CWD 在 pc\\，相对 hex 会找不到）。"""
    if os.path.isfile(path):
        return path
    cand = os.path.join(_PROJECT_ROOT, path)
    if os.path.isfile(cand):
        return cand
    return path          # 都不存在：保留原路径，让 load_hex 报原始错误

_MODE_NAMES = {0x01: "LOCAL_SIM", 0x02: "CAN_CTRL"}
_DTC_STATE_TEXT = {
    "NONE": "未触发",
    "ACTIVE": "活动",
    "RECOVERED": "已恢复",
    "CLEARED": "已清除",
}

_DIAG_LOG_MAX = 12  # 面板结果日志保留条数（最新在上）


class _DiagBusAdapter:
    """DiagnosticService 在诊断 worker 线程使用的后端适配。

    与 GUI 轮询共用 QtBridge._bus_lock 串行化总线访问（PCAN 通道为单例，
    不允许两个线程并发收发）；poll 只保留 0x708 诊断响应帧，其余帧
    （0x180/0x181 周期帧）回投 QtBridge._orphan_frames 待 GUI 轮询消费，
    避免诊断轮询吞掉状态帧导致在线误判。
    """

    def __init__(self, bridge: "QtBridge") -> None:
        self._bridge = bridge

    def send_diag_req(self, payload: bytes) -> bool:
        with self._bridge._bus_lock:
            return self._bridge._backend.send_diag_req(payload)

    def poll_frames(self, now_ms: int) -> List:
        with self._bridge._bus_lock:
            frames = self._bridge._backend.poll_frames(now_ms)
        diag, other = [], []
        for frame in frames:
            (diag if frame.can_id == CAN_ID_DIAG_RSP else other).append(frame)
        if other:
            self._bridge._orphan_frames.extend(other)  # list.extend 原子（GIL）
        return diag


class DiagPanel(QObject):
    """诊断面板桥（QML 上下文：bridge.diagPanel）。

    诊断请求在 worker 线程执行（request() 为阻塞接口，禁止 Qt 主线程
    调用）；结果经 Qt 信号排队回 GUI 线程更新属性，QML 只读属性/调槽，
    不接触原始 CAN 字节。至多一个未决面板请求（busy 互斥）；OTA 运行
    期间拒绝诊断、诊断期间拒绝发起 OTA（共用同一 backend，禁止并发）。
    """

    changed = Signal()
    # worker 线程 -> GUI 线程（Qt 排队投递，属性只在主线程改）
    _doneSig = Signal(bool, str, str)

    def __init__(self, bridge: "QtBridge", diag: DiagnosticService, dtc: DtcService,
                 parent: Optional[QObject] = None) -> None:
        super().__init__(parent)
        self._bridge = bridge
        self._diag = diag
        self._dtc = dtc
        self._busy = False
        self._status = "空闲（0x700/0x708 诊断通道）"
        self._log: list = []
        self._doneSig.connect(self._on_done)

    # ---- QML 只读属性 ----

    def _get_busy(self) -> bool:
        return self._busy

    busy = Property("bool", fget=_get_busy, notify=changed)

    def _get_status(self) -> str:
        return self._status

    status = Property("QString", fget=_get_status, notify=changed)

    def _get_log(self) -> list:
        return self._log

    log = Property("QVariantList", fget=_get_log, notify=changed)

    # ---- 槽（GUI 线程调用，只做互斥检查 + 起 worker 线程）----

    @Slot(int)
    def readDid(self, did: int) -> None:
        self._run(f"DID 0x{did:04X}", self._job_read_did, did)

    @Slot()
    def readDtcAll(self) -> None:
        self._run("DTC 查询", self._job_read_dtc_all, None)

    @Slot()
    def readDtcCount(self) -> None:
        self._run("DTC 计数", self._job_read_dtc_count, None)

    @Slot(int)
    def clearDtc(self, dtc_id: int) -> None:
        target = "DTC 全部" if dtc_id == DTC_CLEAR_ALL else f"DTC D{dtc_id}"
        self._run(f"{target} 清除", self._job_clear_dtc, dtc_id)

    @Slot(str)
    def rawRequest(self, text: str) -> None:
        self._run("原始请求", self._job_raw, (text or "").strip())

    @Slot()
    def clearLog(self) -> None:
        self._log = []
        self.changed.emit()

    # ---- 调度 ----

    def _run(self, kind: str, job, arg) -> None:
        if self._busy:
            self._status = "上一诊断请求未完成，请稍候"
            self.changed.emit()
            return
        if self._bridge._ota_running:
            self._status = "OTA 升级进行中，诊断通道暂不可用"
            self.changed.emit()
            return
        self._busy = True
        self._status = f"{kind} 执行中…"
        self.changed.emit()
        log_event(module="qt_bridge", action="diag_req", result="start", text=kind)
        threading.Thread(target=self._worker, args=(kind, job, arg), daemon=True).start()

    def _worker(self, kind: str, job, arg) -> None:
        """worker 线程体：阻塞收发，结果经信号排队回 GUI 线程。"""
        try:
            ok, text = job(arg)
        except DiagTimeoutError as exc:
            ok, text = False, f"超时：{exc}"
        except Exception as exc:      # 失败原因如实回显，不吞异常
            ok, text = False, f"异常：{exc}"
        self._doneSig.emit(ok, kind, text)

    @Slot(bool, str, str)
    def _on_done(self, ok: bool, kind: str, text: str) -> None:
        self._busy = False
        self._status = ("✔ " if ok else "✘ ") + f"{kind}：{text}"
        self._log.insert(0, {"time": time.strftime("%H:%M:%S"), "kind": kind, "ok": ok, "text": text})
        del self._log[_DIAG_LOG_MAX:]
        self.changed.emit()
        log_event(module="qt_bridge", action="diag_done", result="ok" if ok else "fail",
                  text=f"{kind} {text}")

    # ---- 作业（均运行在 worker 线程）----

    def _job_read_did(self, did: int):
        rsp = self._diag.request(encode_read_did(did))
        if not rsp.positive:
            return False, f"否定响应 NRC 0x{rsp.nrc:02X}（{describe_nrc(rsp.nrc)}）"
        items = [f"{k}={v}" for k, v in rsp.data.items()]
        return True, "  ".join(items) if items else "肯定响应"

    def _job_read_dtc_all(self, _arg=None):
        lines = [
            f"D{r.dtc_id} {r.name} {r.state} 次数={r.occurrence_count}"
            for r in self._dtc.read_all()
        ]
        return True, "；".join(lines)

    def _job_read_dtc_count(self, _arg=None):
        return True, f"有记录 DTC 数量（含已清除）= {self._dtc.read_count()}"

    def _job_clear_dtc(self, dtc_id: int):
        target = "全部" if dtc_id == DTC_CLEAR_ALL else f"D{dtc_id}"
        result = self._dtc.clear(dtc_id)
        text = (f"ECU {'受理' if result.ok else '拒绝'}，"
                f"复读验证{'通过' if result.verified else '未通过/未执行'}")
        if result.detail:
            text += f"（{result.detail}）"
        after = [f"复读 D{r.dtc_id} {r.state} 次数={r.occurrence_count}"
                 for r in result.after or []]
        if after:
            text += "；" + "；".join(after)
        return result.ok and result.verified, text

    def _job_raw(self, text: str):
        try:
            payload = bytes.fromhex(text.replace(" ", "").replace(",", ""))
        except ValueError:
            return False, "非法载荷：请输入十六进制字节序列，如 22 F1 00"
        if not 1 <= len(payload) <= DIAG_SF_MAX_PAYLOAD:
            return False, f"载荷长度须 1..{DIAG_SF_MAX_PAYLOAD} 字节（单帧限制）"
        rsp = self._diag.request(payload)
        if not rsp.positive:
            return False, f"否定响应 NRC 0x{rsp.nrc:02X}（{describe_nrc(rsp.nrc)}）"
        items = [f"{k}={v}" for k, v in (rsp.data or {}).items()]
        return True, ("  ".join(items) if items else f"肯定响应 SID 0x{rsp.sid:02X}")


class QtBridge(QObject):
    """QML 唯一上下文对象。"""

    snapshotChanged = Signal()
    blinkOnChanged = Signal()
    otaChanged = Signal()
    # OTA 后台线程 -> GUI 线程（Qt 自动排队投递，保证属性只在主线程改）
    _otaProgressSig = Signal(float, str)
    _otaFinishedSig = Signal(bool, str)

    def __init__(self, backend: CanBackend, source: str = "SIM",
                 parent: Optional[QObject] = None) -> None:
        super().__init__(parent)
        self._backend = backend
        self._source = source
        self._model = EcuStateModel()
        # 总线访问互斥锁：GUI 轮询 / 诊断 worker / 控制发送共用（PCAN 通道单例）
        self._bus_lock = threading.Lock()
        self._orphan_frames: List = []   # 诊断轮询剥离出的周期帧，回投状态模型
        self._last_ack = "—"
        self._timer = QTimer(self)
        self._timer.setInterval(POLL_INTERVAL_MS)
        self._timer.timeout.connect(self._poll)
        self._timer.start()
        self._poll()
        # 灯光闪烁相位（500ms 半周期）：车模灯组与 HUD 共用同一相位源
        self._blink_on = True
        self._blink_timer = QTimer(self)
        self._blink_timer.setInterval(500)
        self._blink_timer.timeout.connect(self._toggle_blink)
        self._blink_timer.start()
        # OTA 面板状态（升级在后台线程跑，GUI 线程只更新属性）
        self._ota_running = False
        self._ota_progress = 0.0
        self._ota_status = "空闲（物理总线模式）" if source == "HW" else "空闲（SIM 回环模式）"
        self._ota_ok = False
        self._ota_abort = False
        self._otaProgressSig.connect(self._on_ota_progress)
        self._otaFinishedSig.connect(self._on_ota_finished)
        # 诊断面板：请求经 worker 线程 + _bus_lock 串行化，与 OTA 互斥
        self._diag_svc = DiagnosticService(_DiagBusAdapter(self), timeout_ms=1000)
        self._dtc_svc = DtcService(self._diag_svc)
        self._diag_panel = DiagPanel(self, self._diag_svc, self._dtc_svc, parent=self)

    def _toggle_blink(self) -> None:
        self._blink_on = not self._blink_on
        self.blinkOnChanged.emit()

    def blink_on(self) -> bool:
        return self._blink_on

    blinkOn = Property("bool", fget=blink_on, notify=blinkOnChanged)

    # ---- QML 只读快照 ----

    def snapshot(self) -> dict:
        snap = self._model.snapshot
        return {
            "ecu_online": snap.ecu_online,
            "fw_version": snap.firmware_version,
            "mode": _MODE_NAMES.get(snap.mode, f"0x{snap.mode:02X}"),
            "fault": snap.fault,
            "health": snap.health,
            "doors": [snap.doors[k] for k in ("front_left", "front_right", "rear_left", "rear_right")],
            "lights": [
                snap.lights["left_indicator"],
                snap.lights["right_indicator"],
                snap.lights["hazard"],
            ],
            "dtcs": [
                {
                    "index": d.index,
                    "name": d.name,
                    "state": d.state,
                    "stateText": _DTC_STATE_TEXT.get(d.state, d.state),
                    "count": d.occurrence_count,
                }
                for d in snap.dtcs
            ],
            "can_stats": dict(snap.can_stats.__dict__),
            "last_ack": self._last_ack,
            "source": self._source,  # SIM=离线回环 / HW=物理总线（PCAN）
        }

    snapshot = Property("QVariantMap", fget=snapshot, notify=snapshotChanged)

    # ---- 控制槽（编码路径唯一入口）----

    @Slot(int, int)
    def requestDoor(self, index: int, value: int) -> None:
        self._send(CTRL_TYPE_DOOR, index, value)

    @Slot(int, int)
    def requestTurn(self, index: int, value: int) -> None:
        self._send(CTRL_TYPE_TURN, index, value)

    @Slot(int)
    def requestHazard(self, value: int) -> None:
        self._send(CTRL_TYPE_HAZARD, 0, value)

    @Slot(int)
    def requestFaultInject(self, value: int) -> None:
        self._send(CTRL_TYPE_FAULT_INJECT, 0, value)

    @Slot()
    def requestDtcClearAll(self) -> None:
        self._send(CTRL_TYPE_DTC_CLEAR, DTC_CLEAR_ALL, 0)

    def _send(self, req_type: int, index: int, value: int) -> None:
        if self._ota_running:
            # OTA 与车身控制共用 backend，升级期间冻结控制（避免并发访问模拟 ECU）
            self._last_ack = "OTA 升级中，控制请求已暂停"
            self.snapshotChanged.emit()
            return
        with self._bus_lock:
            ack = self._backend.send_ctrl_req(req_type, index, value)
        self._last_ack = f"type{req_type} idx{index} val{value} -> ack{ack}"
        log_event(
            module="qt_bridge",
            action="ctrl_req",
            result=f"ack{ack}",
            can_id=0x182,
            direction="TX",
            text=self._last_ack,
        )
        if ack != ACK_OK and ack != 0:
            self._poll()  # 拒绝也刷新一次界面（ack 显示）
        self.snapshotChanged.emit()

    # ---- OTA 升级（后台线程执行，GUI 线程只读写属性，满足"OTA 不阻塞主线程"红线）----

    def _get_ota_running(self) -> bool:
        return self._ota_running

    otaRunning = Property("bool", fget=_get_ota_running, notify=otaChanged)

    def _get_ota_progress(self) -> float:
        return self._ota_progress

    otaProgress = Property("float", fget=_get_ota_progress, notify=otaChanged)

    def _get_ota_status(self) -> str:
        return self._ota_status

    otaStatus = Property("QString", fget=_get_ota_status, notify=otaChanged)

    def _get_ota_ok(self) -> bool:
        return self._ota_ok

    otaOk = Property("bool", fget=_get_ota_ok, notify=otaChanged)

    def _get_ota_default_path(self) -> str:
        return _DEFAULT_HEX

    otaDefaultPath = Property("QString", fget=_get_ota_default_path, constant=True)

    def _get_diag_panel(self) -> "DiagPanel":
        return self._diag_panel

    diagPanel = Property("QObject*", fget=_get_diag_panel, constant=True)

    @Slot(str)
    def startOta(self, path: str) -> None:
        """开始升级。镜像解析与全部收发都在后台线程，GUI 不卡顿。"""
        if self._ota_running:
            return
        if self._diag_panel.busy:
            # 诊断 worker 正占用 backend：拒绝并发（与 DiagPanel._run 的 OTA 检查对偶）
            self._ota_status = "诊断请求进行中，请稍后再试"
            self.otaChanged.emit()
            return
        self._ota_running = True
        self._ota_abort = False
        self._ota_ok = False
        self._ota_progress = 0.0
        self._ota_status = "准备中…"
        self.otaChanged.emit()
        self._timer.stop()          # OTA 独占 backend：停周期轮询，避免并发访问
        threading.Thread(target=self._ota_job, args=((path or "").strip(),), daemon=True).start()

    @Slot()
    def abortOta(self) -> None:
        if self._ota_running:
            self._ota_abort = True
            self._ota_status = "中止中…"
            self.otaChanged.emit()

    def _ota_job(self, path: str) -> None:
        """后台线程体：只 emit 信号，QML 可见属性一律回主线程改。"""
        try:
            if not path:
                raise ValueError("请填写 hex 路径")
            image = load_hex(_resolve_hex_path(path))
            self._otaProgressSig.emit(0.0, f"镜像 {image.aligned_length} B，发送中…")
            svc = OtaService(self._backend, progress_cb=self._ota_progress_worker)
            ack = svc.program(image)
            self._otaFinishedSig.emit(
                True, f"完成：{ack.result_name}，{ack.rx_bytes} B"
            )
        except Exception as exc:      # 失败原因如实回显，不吞异常
            self._otaFinishedSig.emit(False, f"失败：{exc}")

    def _ota_progress_worker(self, progress) -> None:
        """OtaService 进度回调（运行在后台线程）。"""
        if self._ota_abort:
            raise RuntimeError("用户中止升级")
        self._otaProgressSig.emit(
            progress.percent, f"{progress.stage}  {progress.sent}/{progress.total} B"
        )

    @Slot(float, str)
    def _on_ota_progress(self, percent: float, text: str) -> None:
        self._ota_progress = percent
        self._ota_status = text
        self.otaChanged.emit()

    @Slot(bool, str)
    def _on_ota_finished(self, ok: bool, text: str) -> None:
        self._ota_running = False
        self._ota_ok = ok
        self._ota_status = text
        if ok:
            self._ota_progress = 100.0
        self._timer.start()          # 恢复周期轮询
        self.otaChanged.emit()

    # ---- 生命周期 ----

    def close(self) -> None:
        """退出时反初始化硬件后端（SIM 后端无 close，跳过）。"""
        close = getattr(self._backend, "close", None)
        if callable(close):
            close()

    # ---- 周期轮询 ----

    def _poll(self) -> None:
        now = time.monotonic_ns() // 1_000_000
        # 诊断 worker 轮询剥离出的周期帧回投状态模型（交换式取出，防覆盖丢失）
        if self._orphan_frames:
            orphan, self._orphan_frames = self._orphan_frames, []
            for frame in orphan:
                self._model.on_frame(frame)
        with self._bus_lock:
            frames = self._backend.poll_frames(now)
        for frame in frames:
            self._model.on_frame(frame)
        was_online = self._model.snapshot.ecu_online
        self._model.poll_online(now)
        self.snapshotChanged.emit()


def create_default_bridge(use_pcan: bool = False) -> QtBridge:
    """装配 QtBridge：默认 SIM 离线回环；use_pcan=True 走 PCAN-USB 物理总线。

    硬件初始化失败抛 PcanBackendError（由入口提示用户后自行决定回退 SIM，不静默）。
    """
    if use_pcan:
        from pcan_backend import PcanBackend, PcanBackendError  # 局部导入，SIM 启动不碰 DLL

        backend: CanBackend = PcanBackend()  # 失败抛 PcanBackendError
        return QtBridge(backend, source="HW")
    # 受控模式静默计时依赖时钟域一致：SimEcu 以单调时钟初始化（与 _poll 的 now 同域）
    sim = SimEcu(now_ms=time.monotonic_ns() // 1_000_000)
    return QtBridge(SimEcuBackend(sim))
