#!/usr/bin/env python3
"""C152 只读启动日志抓取（不合规处已修）

关键点（踩过的坑）：
- dtr=None / rts=None：完全不驱动引脚。设成 False 会把 EN/IO0 拉低，
  芯片被按回复位甚至 ROM bootloader，抓到的是重启日志或 0 字节。
- open 之后先 sleep(2) 让设备自己跑完启动，再 reset_input_buffer 清掉
  复位瞬间的垃圾，才拿得到干净的 boot:0x / app_init 段。
- 结束时 os._exit(0) 跳过 close，避免 close 时引脚电平变化再把设备复位。
- 本脚本只读：不写 flash、不擦除、不改分区。

用法：python3 probe_boot.py [秒数]
"""
import glob
import os
import re
import sys
import time

import serial

SECONDS = int(sys.argv[1]) if len(sys.argv) > 1 else 25
OUT = os.path.expanduser("~/soround_flash/probe_boot.log")


def find_port():
    cands = sorted(glob.glob("/dev/cu.usbmodem*"))
    return cands[0] if cands else None


PORT = find_port()
if not PORT:
    print("没有找到 /dev/cu.usbmodem* —— 表没插上，或没被枚举")
    sys.exit(2)
print("PORT:", PORT)

s = serial.Serial()
s.port = PORT
s.baudrate = 115200
s.timeout = 0.3
# pyserial 的类型标注把 dtr/rts 写成 bool，但运行时 None 才是「不驱动引脚」
# 的正确语义（False 会真的把 EN/IO0 拉低）。这里标记忽略，别改回 False。
s.dtr = None  # type: ignore[assignment]  # 不驱动，关键
s.rts = None  # type: ignore[assignment]  # 不驱动，关键
s.open()

time.sleep(2)                     # 等设备自己启动完
s.dtr = None  # type: ignore[assignment]
s.rts = None  # type: ignore[assignment]
s.reset_input_buffer()            # 此时清缓冲才是安全的

t0 = time.time()
lines = []
total = 0
while time.time() - t0 < SECONDS:
    d = s.readline()
    if d:
        total += len(d)
        lines.append(d.decode("utf-8", "replace").rstrip())

with open(OUT, "w") as f:
    f.write("\n".join(lines))

print("总字节:", total, "行数:", len(lines))

# ---- 判定区 ----
boot = [l for l in lines if re.search(r"boot:0x", l)]
ver = [l for l in lines if re.search(r"App version|Project name|ELF file SHA256|ESP-IDF:", l)]
ap = [l for l in lines if re.search(r"WifiConfigurationAp|Xiaozhi-|StateMachine: State", l)]
crash = [l for l in lines if re.search(r"abort\(\)|Backtrace|Guru Meditation|LoadProhibited|StoreProhibited|rst:0x(3|4|5|7|8|9)", l)]
dl = [l for l in lines if re.search(r"DOWNLOAD|waiting for download", l)]

print("\n[启动模式]", boot[0].strip() if boot else "未抓到")
if dl:
    print("!! 处于 DOWNLOAD 模式 —— 这不是砖，需用户短按一次实体电源键")
print("\n[版本标识]")
for l in ver[:6]:
    print("  ", l.strip())
print("\n[配网状态]")
for l in ap[:4]:
    print("  ", l.strip())
print("\n[崩溃]", len(crash), "条")
for l in crash[:3]:
    print("  ", l.strip())

print("\n日志已存:", OUT)
sys.stdout.flush()
os._exit(0)          # 跳过 close，避免复位
