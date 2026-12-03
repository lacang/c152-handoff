#!/usr/bin/env python3
"""Validate and pack the 466 px realistic speaking sequence for ESP32 flash."""

from __future__ import annotations

import io
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "assets/avatars/loops/realistic-speaking-24fps-5s.mjpeg"
PACKED = ROOT / "assets/realistic_speaking.bin"
HEADER = ROOT / "src/realistic_frames.h"
QUALITY = 85


def extract_frames(data: bytes) -> list[bytes]:
    frames = []
    cursor = 0
    while True:
        start = data.find(b"\xff\xd8", cursor)
        if start < 0:
            break
        end = data.find(b"\xff\xd9", start + 2)
        if end < 0:
            raise ValueError(f"truncated JPEG frame at byte {start}")
        frames.append(data[start : end + 2])
        cursor = end + 2
    if not frames:
        raise ValueError("no JPEG frames found")
    return frames


def main() -> None:
    frames = extract_frames(SOURCE.read_bytes())
    packed = bytearray()
    rows = []
    for number, frame in enumerate(frames):
        image = Image.open(io.BytesIO(frame)).convert("RGB")
        if image.size != (466, 466):
            raise ValueError(f"frame {number}: expected 466x466, got {image.size}")
        output = io.BytesIO()
        image.save(output, "JPEG", quality=QUALITY, optimize=True, progressive=False)
        encoded = output.getvalue()
        rows.append((len(packed), len(encoded)))
        packed.extend(encoded)

    packed_frames = extract_frames(bytes(packed))
    if len(packed_frames) != len(frames):
        raise ValueError(f"packed frame count changed: {len(frames)} -> {len(packed_frames)}")
    for number, frame in enumerate(packed_frames):
        image = Image.open(io.BytesIO(frame))
        if image.size != (466, 466):
            raise ValueError(f"packed frame {number}: invalid size {image.size}")
        image.verify()

    PACKED.write_bytes(packed)
    entries = ",\n".join(f"    {{{offset}, {size}}}" for offset, size in rows)
    HEADER.write_text(
        "#pragma once\n"
        "#include <cstdint>\n"
        "struct RealisticFrame { uint32_t offset; uint32_t size; };\n"
        f"constexpr uint16_t kRealisticFrameCount = {len(rows)};\n"
        "constexpr RealisticFrame kRealisticFrames[] = {\n"
        f"{entries}\n"
        "};\n",
        encoding="utf-8",
    )
    print(f"frames={len(rows)} source_bytes={SOURCE.stat().st_size} packed_bytes={len(packed)}")
    print(f"resolution=466x466 quality={QUALITY} fps=24 duration_s={len(rows)/24:.2f}")


if __name__ == "__main__":
    main()
