#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
串口监视小工具：确认开发板到底有没有往外发数据。

    py check_serial.py          默认 COM4
    py check_serial.py COM5     指定其它端口

注意串口是独占的，跑之前先把上位机服务关掉。
看到连续不断的 HELLO / ENV,..,OK / ACK / TIME 就说明固件在正常上报。
"""

import sys
import time

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    print("缺 pyserial：py -m pip install pyserial")
    sys.exit(2)

DEFAULT_PORT = "COM4"
BAUD = 115200


def show_ports():
    print("当前可用串口：")
    for info in list_ports.comports():
        print(f"  {info.device:<8} {info.description}")


def main() -> int:
    port = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_PORT

    try:
        link = serial.Serial(port, BAUD, timeout=0.2)
    except Exception as exc:
        print(f"打不开 {port}：{exc}")
        print("可能原因：端口号不对 / 别的程序占着 / USB 线没插好")
        show_ports()
        return 1

    print(f"监听 {port} @ {BAUD} …… Ctrl+C 退出")
    print("正常时应看到 HELLO,STM32F407ZET6,LAB7 与 ENV,<seq>,<temp>,<humi>,OK")
    print("-" * 56)

    lines = 0
    try:
        while True:
            data = link.readline()
            if data:
                text = data.decode("ascii", "replace").strip()
                if text:
                    print(text, flush=True)
                    lines += 1
            else:
                time.sleep(0.02)
    except KeyboardInterrupt:
        print("-" * 56)
        print(f"共 {lines} 行")
    finally:
        link.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
