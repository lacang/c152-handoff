#!/usr/bin/env python3
"""C152 一期 · 固件 PTT 改动静态校验脚本（本地可跑，不接设备、不刷机）

校验目标（对应《实施清单》改动 1）：
  m5stack_stopwatch.cc 的 InitializeButtons() 里，button1_ 的按键回调
  必须已从「OnClick → ToggleChatState」改为「OnPressDown → StartListening
  + OnPressUp → StopListening」，且不得残留 OnClick 绑定。

用法：
  python3 verify_firmware_ptt.py <m5stack_stopwatch.cc 路径>

退出码：
  0 = 改动已应用（通过）
  1 = 改动未应用（button1_ 仍为 OnClick / 缺 OnPressDown/OnPressUp）
  2 = 文件读取或解析失败

只读分析，不写任何文件。
"""
import re
import sys


def analyze(path: str) -> dict:
    with open(path, "r", encoding="utf-8") as f:
        src = f.read()

    result = {
        "path": path,
        "has_on_press_down": "OnPressDown" in src,
        "has_on_press_up": "OnPressUp" in src,
        "button1_onclick": False,
        "button1_start_listening": False,
        "button1_stop_listening": False,
    }

    # 定位 button1_ 到 button2_ 之间的回调注册片段
    m = re.search(r"button1_\.(.*?)\n\s*// Button2", src, re.DOTALL)
    if m:
        block = m.group(1)
        result["button1_block"] = block
        result["button1_onclick"] = bool(re.search(r"OnClick\s*\(\s*\[", block))
        result["button1_start_listening"] = "StartListening" in block
        result["button1_stop_listening"] = "StopListening" in block
        result["button1_onpressdown"] = "OnPressDown" in block
        result["button1_onpressup"] = "OnPressUp" in block
    else:
        result["button1_block"] = None

    return result


def main() -> int:
    if len(sys.argv) != 2:
        print("用法: python3 verify_firmware_ptt.py <m5stack_stopwatch.cc 路径>")
        return 2

    path = sys.argv[1]
    try:
        r = analyze(path)
    except OSError as e:
        print(f"[ERROR] 无法读取 {path}: {e}")
        return 2

    print("=" * 70)
    print(f"文件: {r['path']}")
    print("-" * 70)
    print(f"  全文件含 OnPressDown : {'是' if r['has_on_press_down'] else '否'}")
    print(f"  全文件含 OnPressUp   : {'是' if r['has_on_press_up'] else '否'}")
    print(f"  button1_ 回调块:")
    if r["button1_block"] is None:
        print("    （未定位到 button1_ 到 // Button2 之间的片段）")
        return 2
    for line in r["button1_block"].splitlines():
        print(f"    {line}")
    print("-" * 70)
    print(f"  button1_ 用 OnClick            : {'是(未改)' if r['button1_onclick'] else '否(已改)'}")
    print(f"  button1_ 用 OnPressDown        : {'是' if r['button1_onpressdown'] else '否'}")
    print(f"  button1_ 用 OnPressUp          : {'是' if r['button1_onpressup'] else '否'}")
    print(f"  button1_ 调 StartListening     : {'是' if r['button1_start_listening'] else '否'}")
    print(f"  button1_ 调 StopListening      : {'是' if r['button1_stop_listening'] else '否'}")

    # 判据：必须 OnPressDown+OnPressUp 且无 OnClick，且调用 Start/StopListening
    ok = (
        not r["button1_onclick"]
        and r["button1_onpressdown"]
        and r["button1_onpressup"]
        and r["button1_start_listening"]
        and r["button1_stop_listening"]
    )

    print("=" * 70)
    if ok:
        print("结论: 通过 —— button1_ 已改为 OnPressDown/OnPressUp 且无残留 OnClick")
        return 0
    print("结论: 未通过 —— button1_ 仍为 OnClick，或缺少 OnPressDown/OnPressUp")
    print("      （本任务只写清单不落地改动；若对真实源码跑出此结论，属预期）")
    return 1


if __name__ == "__main__":
    sys.exit(main())
