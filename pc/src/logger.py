"""结构化日志（任务书 §14）：JSON Lines，文件大小上限滚动。

非阻塞设计：调用方只做内存 append 与 stdout 级 logging；
文件写入使用 RotatingFileHandler（logging 内部按大小滚动），
Qt 界面线程只写不刷盘（handler 自带缓冲），不在界面线程做大量同步 IO。

字段：ts / module / level / can_id / direction / action / result /
      error / text。密钥类内容一律不落日志（本项目无密钥，防御性约定）。
"""

from __future__ import annotations

import json
import logging
import logging.handlers
import os
import time
from typing import Any, Dict, Optional

LOG_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "logs")
LOG_FILE = "pc_backend.log"
MAX_BYTES = 512 * 1024  # 单文件上限 512KB
BACKUP_COUNT = 2  # 保留 2 个历史文件

_ROOT_LOGGER = logging.getLogger("pc_backend")
_ROOT_LOGGER.setLevel(logging.DEBUG)
_ROOT_LOGGER.propagate = False


def setup_logging(console: bool = True) -> None:
    """初始化根 logger（幂等）。"""
    if any(isinstance(h, logging.handlers.RotatingFileHandler) for h in _ROOT_LOGGER.handlers):
        return
    os.makedirs(LOG_DIR, exist_ok=True)
    fh = logging.handlers.RotatingFileHandler(
        os.path.join(LOG_DIR, LOG_FILE),
        maxBytes=MAX_BYTES,
        backupCount=BACKUP_COUNT,
        encoding="utf-8",
    )
    fh.setFormatter(logging.Formatter("%(message)s"))
    _ROOT_LOGGER.addHandler(fh)
    if console:
        ch = logging.StreamHandler()
        ch.setFormatter(logging.Formatter("[%(levelname).1s] %(message)s"))
        _ROOT_LOGGER.addHandler(ch)


def log_event(
    module: str,
    action: str,
    result: str = "",
    level: str = "INFO",
    can_id: Optional[int] = None,
    direction: str = "",
    error: str = "",
    text: str = "",
    **extra: Any,
) -> None:
    """写一条结构化 JSON 日志。extra 中出现 key/token/secret 会被丢弃。"""
    record: Dict[str, Any] = {
        "ts": round(time.time(), 3),
        "module": module,
        "level": level,
        "action": action,
    }
    if result:
        record["result"] = result
    if can_id is not None:
        record["can_id"] = f"0x{can_id:03X}"
    if direction:
        record["direction"] = direction
    if error:
        record["error"] = error
    if text:
        record["text"] = text
    for k, v in extra.items():
        if any(s in k.lower() for s in ("key", "token", "secret", "password")):
            continue  # 防御性：敏感字段不落日志
        record[k] = v
    _ROOT_LOGGER.log(
        getattr(logging, level.upper(), logging.INFO), json.dumps(record, ensure_ascii=False)
    )
