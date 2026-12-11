#!/usr/bin/env python3
# 赛博鱼缸（Cyber Aquarium）—— 谷仓次元屏移植版
# https://github.com/SDGOODS/CyberAquarium
#
# Copyright (c) 2026 深圳希德创新网络有限公司 (SDGOODS)
# 美术素材与打包格式来自 clocteck/holocubic-apps/CyberAquarium（GPL-3.0）
# SPDX-License-Identifier: GPL-3.0-or-later
"""同一串口会话里「先发命令、再截屏」。

screenshot_recv.py 的 --pre 会在两次独立进程间切换串口，瞬时动作（投喂、
长按）等不到；验证这类状态需要一条命令和一个会话跑到底。

用法：
    python3 tools/aqua_shot.py -p /dev/cu.usbmodem21201 -c f -w 0.7 -o feed.jpg
    python3 tools/aqua_shot.py -p /dev/cu.usbmodem21201 -c n -w 2.0 -o line.jpg
    python3 tools/aqua_shot.py -p /dev/cu.usbmodem21201 -o idle.jpg
"""
import argparse
import re
import sys
import time

import serial


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("-p", "--port", required=True)
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("-c", "--cmd", default="", help="截屏前发送的字符")
    ap.add_argument("-w", "--wait", type=float, default=0.6)
    a = ap.parse_args()

    ser = serial.Serial(a.port, 115200, timeout=0.3)
    ser.dtr = True
    ser.rts = True          # 不复位芯片：本次要观察的是正在跑的状态
    time.sleep(0.3)
    ser.reset_input_buffer()

    if a.cmd:
        ser.write(a.cmd.encode())
        time.sleep(a.wait)

    ser.write(b"s")
    buf = bytearray()
    t0 = time.time()
    while time.time() - t0 < 25:
        buf += ser.read(65536)
        if b"===SHOT-END===" in buf:
            break
    ser.close()

    m = re.search(rb"===SHOT-BEGIN ([^\r\n]*)===", buf)
    if not m:
        sys.stderr.write("没有 SHOT-BEGIN；尾部日志：%s\n" % bytes(buf[-400:]).decode("utf-8", "replace"))
        return 1
    attrs = dict(kv.split(b"=") for kv in m.group(1).split())
    n = int(attrs[b"bytes"])
    # BEGIN 行尾的换行不属于像素数据，跳掉它再定位起点
    start = m.end()
    while start < len(buf) and buf[start] in (0x0D, 0x0A):
        start += 1
    data = bytes(buf[start:start + n])
    if len(data) != n:
        sys.stderr.write("数据不完整：%d / %d\n" % (len(data), n))
        return 1
    with open(a.out, "wb") as f:
        f.write(data)
    print("saved %s  %sx%s  %d bytes" % (a.out, attrs.get(b"w", b"?").decode(),
                                         attrs.get(b"h", b"?").decode(), n))
    return 0


if __name__ == "__main__":
    sys.exit(main())
