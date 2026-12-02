#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
实验七 上位机：串口 <-> 网页网关（重写版）
=====================================================================
整条链路：开发板 --USART1(115200-8-N-1)--> USB 串口桥 --> 本程序 --> 浏览器/手机

做法上和旧版有几处不同：
  * 用「环形行缓冲」按字节喂、遇 \\n 切包，字符逐个验证（只收可打印
    ASCII），坏包记数而不抛异常；
  * 校时不再靠"猜 ACK 条数"，改为每发一字节等一条 ACK，两者一一对应，
    7 字节全部确认后再等 TIME 结果。上一轮若没对齐，先发 7 个 0xFF 把
    包边界冲齐（全是非法字段，设备必定回 TIME,INVALID，不会写坏时钟）；
  * 串口只开一次，读写共用同一个句柄并加锁；校时任务单线程排队执行，
    不会有两个线程同时抢 COM 口；
  * 依赖更少：HTTP 只用标准库，串口只依赖 pyserial。

用法：
    py server.py --list                 列出串口
    py server.py --port COM4            正常启动（网页 8765 端口）
    py server.py --port COM4 --demo     无实板时用模拟数据，JSON 里 simulated=true

网页：http://127.0.0.1:8765/    手机：http://<电脑局域网IP>:8765/
"""

from __future__ import annotations

import argparse
import json
import math
import queue
import sys
import threading
import time
from collections import deque
from datetime import datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

try:
    import serial
    from serial.tools import list_ports
except ImportError:                       # 演示模式允许没有 pyserial
    serial = None
    list_ports = None

ROOT = Path(__file__).resolve().parent
WEB_DIR = ROOT / "static"

HISTORY_LEN = 180          # 曲线保留的点数（每 2 s 一个点，约 6 分钟）
STALE_SEC = 7.0            # 超过这么久没新样本就标记 stale
SYNC_BUDGET = 3.0          # 一次校时的总时限（秒）
FRAME_BYTES = 7            # 日期包长度：yy mon day week hh mm ss

WEEKDAY_NAME = ("Monday", "Tuesday", "Wednesday", "Thursday",
                "Friday", "Saturday", "Sunday")


# ===========================================================================
# 状态容器
# ===========================================================================
class Board:
    """开发板侧的一切状态。串口线程写，HTTP 线程读，统一用一把锁。"""

    def __init__(self, port: str, baud: int, demo: bool = False):
        self.lock = threading.RLock()
        self.cv = threading.Condition(self.lock)

        self.port = port
        self.baud = baud
        self.demo = demo

        self.online = False
        self.sensor = "unknown"           # unknown / ok / error
        self.raw_line = ""

        self.temp = None
        self.humi = None
        self.seq = None
        self.sample_at = None
        self.error_at = None
        self.trend = deque(maxlen=HISTORY_LEN)

        self.sync_state = "idle"          # idle / queued / running / success / failed
        self.sync_text = ""
        self.sync_at = None

        # 设备回给校时流程的事件：("ack", None) 或 ("time", "OK"/"INVALID")
        self.inbox: queue.Queue = queue.Queue()

        self.handle = None
        self.io_lock = threading.Lock()

    # -- 事件 --------------------------------------------------------------
    def flush_inbox(self):
        while True:
            try:
                self.inbox.get_nowait()
            except queue.Empty:
                return

    def notify_reboot(self):
        with self.lock:
            self.sync_state = "idle"
            self.sync_text = ""
            self.sync_at = None

    # -- 快照 --------------------------------------------------------------
    def snapshot(self) -> dict:
        with self.lock:
            now = datetime.now()
            age = None if self.sample_at is None else (now - self.sample_at).total_seconds()

            return {
                "ok": True,
                "server_time": now.strftime("%Y-%m-%d %H:%M:%S"),
                "simulated": self.demo,
                "connected": self.online,
                "stale": age is None or age > STALE_SEC,
                "age_seconds": None if age is None else round(max(age, 0.0), 1),
                "sensor_status": self.sensor,
                "temp": self.temp,
                "humi": self.humi,
                "seq": self.seq,
                "recv_time": None if self.sample_at is None else self.sample_at.strftime("%H:%M:%S"),
                "history": [{"t": p["t"].strftime("%H:%M:%S"),
                             "temp": p["temp"], "humi": p["humi"]} for p in self.trend],
                "history_count": len(self.trend),
                "serial": {"port": self.port, "baud": self.baud},
                "sync": {"state": self.sync_state,
                         "message": self.sync_text,
                         "confirmed_at": self.sync_at},
                "last_msg": self.raw_line,
            }


# ===========================================================================
# 协议解析
# ===========================================================================
def put_sample(board: Board, seq: int, temp: float, humi: float):
    now = datetime.now()
    with board.lock:
        board.temp = temp
        board.humi = humi
        board.seq = seq
        board.sample_at = now
        board.sensor = "ok"
        board.trend.append({"t": now, "temp": temp, "humi": humi})


def plausible(temp: float, humi: float) -> bool:
    return (math.isfinite(temp) and math.isfinite(humi)
            and -40.0 <= temp <= 125.0 and 0.0 <= humi <= 100.0)


def handle_line(board: Board, line: str):
    """一行文本 -> 状态更新。格式见固件 Line_Send()。"""
    line = line.strip()
    if not line:
        return

    with board.lock:
        board.raw_line = line

    tag, _, rest = line.partition(",")

    if tag == "ENV":
        # ENV,<seq>,<temp>,<humi>,OK
        field = rest.split(",")
        if len(field) != 4 or field[3] != "OK":
            return
        try:
            seq, temp, humi = int(field[0]), float(field[1]), float(field[2])
        except ValueError:
            return
        if plausible(temp, humi):
            put_sample(board, seq, temp, humi)
        return

    if tag == "ERR":
        with board.lock:
            board.sensor = "error"
            board.error_at = datetime.now()
        return

    if tag == "HELLO":
        board.notify_reboot()
        return

    if tag == "ACK":
        board.inbox.put(("ack", rest.strip()))
        return

    if tag == "TIME":
        board.inbox.put(("time", rest.strip() or "INVALID"))
        return

    # 未知标签：忽略，raw_line 里留着便于排查


# ===========================================================================
# 串口读取线程
# ===========================================================================
def printable_ascii(byte: int) -> bool:
    return 0x20 <= byte <= 0x7E or byte in (0x09, 0x0D)


def serial_loop(board: Board, stop: threading.Event):
    if serial is None:
        return

    while not stop.is_set():
        try:
            with serial.Serial(board.port, board.baud, timeout=0.2) as handle:
                with board.lock:
                    board.online = True
                    board.handle = handle
                print(f"[serial] {board.port} 已打开 @ {board.baud}", flush=True)

                pending = bytearray()
                while not stop.is_set():
                    try:
                        chunk = handle.read(256)
                    except serial.SerialException:
                        break
                    for byte in chunk:
                        if byte == 0x0A:                 # 遇到 '\n' 切一行
                            if pending:
                                handle_line(board, pending.decode("ascii", "ignore"))
                                pending.clear()
                        elif printable_ascii(byte):
                            if len(pending) < 128:       # 防止坏数据撑爆缓冲
                                pending.append(byte)
                            else:
                                pending.clear()          # 太长：判定为垃圾，丢弃
                        # 其余字节（高位、控制符）直接跳过
        except (serial.SerialException, OSError) as exc:
            print(f"[serial] {board.port} 打不开：{exc}；1 秒后重试", flush=True)
            stop.wait(1.0)
        finally:
            with board.lock:
                board.online = False
                board.handle = None
                board.sensor = "unknown"


def demo_loop(board: Board, stop: threading.Event):
    """没有实板时的假数据：正弦变化，JSON 里 simulated=true。"""
    with board.lock:
        board.online = True
        board.demo = True
    seq = 0
    while not stop.wait(2.0):
        t = time.monotonic()
        seq += 1
        put_sample(board,
                   seq,
                   round(22.0 + 2.0 * math.sin(t / 30.0), 1),
                   round(55.0 + 6.0 * math.sin(t / 45.0 + 1.0), 1))
    with board.lock:
        board.online = False


# ===========================================================================
# 校时事务
# ===========================================================================
class Link:
    """串口写入的薄封装。所有写操作走同一把锁。"""

    def __init__(self, board: Board):
        self.board = board

    def ready(self) -> bool:
        with self.board.lock:
            return self.board.handle is not None and self.board.online

    def write(self, data: bytes) -> bool:
        with self.board.lock:
            handle = self.board.handle
        if handle is None:
            return False
        try:
            with self.board.io_lock:
                handle.write(data)
            return True
        except Exception as exc:
            print(f"[sync] 写入失败：{exc}", flush=True)
            return False

    def expect(self, want: str, deadline: float):
        """等一条指定类型的事件；超时或类型不对都返回 None/值。"""
        while True:
            remain = deadline - time.monotonic()
            if remain <= 0:
                return None
            try:
                kind, value = self.board.inbox.get(timeout=remain)
            except queue.Empty:
                return None
            if kind == want:
                return value


def send_frame(link: Link, data: bytes, deadline: float):
    """
    逐字节发送，每发一个字节等一条 ACK。
    只有 7 个字节都拿到 ACK 才算发完；返回 (ok, 收到的 TIME 值或 None)。
    """
    for i in range(len(data)):
        if not link.write(bytes([data[i]])):
            return False, None
        ack = link.expect("ack", min(deadline, time.monotonic() + 0.6))
        if ack is None:
            print(f"[sync] 第 {i + 1} 字节没有 ACK", flush=True)
            return False, None
    return True, None


def do_sync(board: Board, deadline: float):
    """返回 (是否成功, 说明文字)。只在校时线程里调用。"""
    link = Link(board)

    if serial is None:
        return False, "未安装 pyserial"
    if not link.ready():
        return False, "串口未连接，无法校时"

    board.flush_inbox()

    # 阶段 1：7 个 0xFF 把包边界冲齐。0xFF 在每位都非法，
    #         设备必定拒绝，只会回 TIME,INVALID，不会改时钟。
    ok, _ = send_frame(link, b"\xff" * FRAME_BYTES, deadline)
    if not ok:
        return False, "校正包边界失败（设备没有回全 ACK）"
    result = link.expect("time", min(deadline, time.monotonic() + 0.8))
    if result is None:
        return False, "校正包边界后没有收到 TIME"
    if result != "INVALID":
        return False, f"边界校正异常：期望 INVALID，收到 {result}"

    # 阶段 2：发真实日期时间
    now = datetime.now()
    frame = bytes([
        now.year % 100, now.month, now.day,
        now.isoweekday(),                 # 1=周一 … 7=周日，与固件一致
        now.hour, now.minute, now.second,
    ])
    ok, _ = send_frame(link, frame, deadline)
    if not ok:
        return False, "日期包发送失败（设备没有回全 ACK）"

    result = link.expect("time", deadline)
    if result is None:
        return False, "等待开发板确认超时"
    if result != "OK":
        return False, f"开发板拒绝了该日期（TIME,{result}）"
    return True, now.strftime("%Y-%m-%d %H:%M:%S")


def sync_loop(board: Board, stop: threading.Event):
    """单线程处理排队的校时请求，同一时间只有一个事务。"""
    while not stop.is_set():
        with board.lock:
            if board.sync_state != "queued":
                board.cv.wait(0.2)
                continue
            board.sync_state = "running"

        ok, text = do_sync(board, time.monotonic() + SYNC_BUDGET)

        with board.lock:
            board.sync_state = "success" if ok else "failed"
            board.sync_text = text
            board.sync_at = datetime.now().strftime("%H:%M:%S") if ok else None
        print(f"[sync] {'成功' if ok else '失败'}：{text}", flush=True)


# ===========================================================================
# HTTP 服务
# ===========================================================================
CONTENT_TYPES = {
    ".html": "text/html; charset=utf-8",
    ".js": "application/javascript; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".png": "image/png",
    ".svg": "image/svg+xml",
    ".ico": "image/x-icon",
}


def read_static(name: str):
    """只允许读 WEB_DIR 下的常规文件，防止路径穿越。"""
    target = (WEB_DIR / name).resolve()
    try:
        target.relative_to(WEB_DIR)
    except ValueError:
        return None
    if not target.is_file():
        return None
    return target.read_bytes()


def make_handler(board: Board):
    class Handler(BaseHTTPRequestHandler):
        server_version = "Lab7Host/2.0"

        # -- 工具 ---------------------------------------------------------
        def reply(self, payload: dict, code: int = 200):
            body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def reply_file(self, name: str):
            data = read_static(name)
            if data is None:
                self.send_error(404, "not found")
                return
            ctype = CONTENT_TYPES.get(Path(name).suffix.lower(), "application/octet-stream")
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, fmt, *args):
            pass                                   # 免得刷屏

        # -- 路由 ---------------------------------------------------------
        def do_GET(self):
            path = self.path.split("?", 1)[0]

            if path in ("/", "/index.html"):
                self.reply_file("index.html")
                return

            if path == "/api/data":
                self.reply(board.snapshot())
                return

            self.send_error(404, "not found")

        def do_POST(self):
            path = self.path.split("?", 1)[0]

            if path != "/api/sync":
                self.send_error(404, "not found")
                return

            with board.lock:
                if board.sync_state in ("queued", "running"):
                    self.reply({"ok": True, "queued": False,
                                "message": "已有校时任务在进行"}, 202)
                    return
                if not board.online:
                    self.reply({"ok": False, "queued": False,
                                "message": "串口未连接，校时未排队"}, 503)
                    return
                board.sync_state = "queued"
                board.sync_text = "已排队"
                board.cv.notify_all()

            # 202 只代表"已受理"，结果请看 /api/data 里的 sync 字段
            self.reply({"ok": True, "queued": True,
                        "message": "已排队，稍后查看确认结果"}, 202)

    return Handler


# ===========================================================================
# 命令行
# ===========================================================================
def show_ports():
    if list_ports is None:
        print("未安装 pyserial：py -m pip install pyserial")
        return
    found = list(list_ports.comports())
    if not found:
        print("没找到串口，检查 USB 线是否插好、CH340 驱动是否装好")
        return
    for port in found:
        print(f"  {port.device:<8} {port.description}  [{port.vid:04X}:{port.pid:04X}]")


def main():
    parser = argparse.ArgumentParser(description="实验七：串口转网页上位机")
    parser.add_argument("--list", action="store_true", help="列出可用串口后退出")
    parser.add_argument("--port", default="COM4", help="串口名，默认 COM4")
    parser.add_argument("--baud", type=int, default=115200, help="波特率，默认 115200")
    parser.add_argument("--http", type=int, default=8765, help="网页端口，默认 8765")
    parser.add_argument("--host", default="0.0.0.0", help="监听地址，默认 0.0.0.0")
    parser.add_argument("--demo", action="store_true", help="模拟数据（不能用于验收）")
    args = parser.parse_args()

    if args.list:
        show_ports()
        return

    if serial is None and not args.demo:
        print("缺少 pyserial：py -m pip install pyserial", file=sys.stderr)
        sys.exit(2)

    board = Board(args.port, args.baud, demo=args.demo)
    stop = threading.Event()

    worker = demo_loop if args.demo else serial_loop
    threading.Thread(target=worker, args=(board, stop), daemon=True).start()
    threading.Thread(target=sync_loop, args=(board, stop), daemon=True).start()

    if args.demo:
        print("[demo] 模拟数据模式，JSON 里 simulated=true")

    httpd = ThreadingHTTPServer((args.host, args.http), make_handler(board))
    print(f"网页：http://127.0.0.1:{args.http}/")
    print(f"串口：{args.port} @ {args.baud}")
    print("Ctrl+C 结束")
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\n停止中…")
    finally:
        stop.set()
        httpd.shutdown()
        httpd.server_close()


if __name__ == "__main__":
    main()