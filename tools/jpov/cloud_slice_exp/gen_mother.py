#!/usr/bin/env python3
"""生成一张 2048x2048 双周期 AI 顶视积云母图：4 张 1024 AI 图拼 2x2 + 交叉淡化接缝。

用法：
  cd /james_pm/ai_infra_1
  python3 tools/jpov/cloud_slice_exp/gen_mother.py
"""
import base64
import json
import os
import sys
import time
import urllib.request
import urllib.error

import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../.."))
OUT = os.path.join(ROOT, "output/cloud_slice_exp")

PROMPT = (
    "top-down orthographic satellite view of a stratocumulus cloud layer, "
    "bright white cumulus cloud masses on a pure black background, "
    "grayscale cloud coverage mask, no ground, no terrain, no ocean, no shadows, "
    "no horizon, no vignette, evenly distributed across the whole frame, "
    "random organic arrangement, no directional bands, no streaks, "
    "high detail, no text, no watermark"
)

N_TILE = 1024
N_OUT = 2048
BLEND = 64


def generate_one(prompt, path, key):
    payload = {
        "model": "qwen-image-2.0-pro",
        "input": {"messages": [{"role": "user", "content": [{"text": prompt}]}]},
        "parameters": {"n": 1, "watermark": False, "prompt_extend": False,
                       "size": "1024*1024"},
    }
    for attempt in range(5):
        req = urllib.request.Request(
            "https://dashscope.aliyuncs.com/api/v1/services/aigc/multimodal-generation/generation",
            data=json.dumps(payload).encode(),
            headers={"Authorization": f"Bearer {key}", "Content-Type": "application/json"},
        )
        try:
            with urllib.request.urlopen(req, timeout=300) as r:
                data = json.load(r)
            url = [c["image"] for c in data["output"]["choices"][0]["message"]["content"] if "image" in c][0]
            raw = (base64.b64decode(url.split(",", 1)[1]) if url.startswith("data:")
                   else urllib.request.urlopen(url, timeout=300).read())
            with open(path, "wb") as f:
                f.write(raw)
            print("saved", path, len(raw))
            return
        except urllib.error.HTTPError as e:
            print("HTTP", e.code, e.read().decode()[:200])
            if e.code == 429:
                time.sleep(15)
                continue
            return
        except Exception as e:  # noqa: BLE001
            print("ERR", repr(e))
            return


def blend_axis(arr, axis, n_out, blend):
    """在 axis 方向把两条 1024 段的接缝交叉淡化（首段尾与二段头各取 blend 宽度）。"""
    # arr 形状 (1024, 2048) 或 (2048, 1024)
    if axis == 1:
        left = arr[:, :N_TILE].copy()
        right = arr[:, N_TILE:].copy()
        # 接缝在 x=1024；左边最后 blend 列、右边最前 blend 列交叉淡化
        w = np.linspace(0.0, 1.0, blend, dtype=np.float32)[None, :]
        left[:, N_TILE - blend:] = left[:, N_TILE - blend:] * (1.0 - w) + right[:, :blend] * w
        return left
    top = arr[:N_TILE, :].copy()
    bot = arr[N_TILE:, :].copy()
    w = np.linspace(0.0, 1.0, blend, dtype=np.float32)[:, None]
    top[N_TILE - blend:, :] = top[N_TILE - blend:, :] * (1.0 - w) + bot[:blend, :] * w
    return top


def crossfade_internal(composite, blend):
    """composite (2048, 2048)：先水平两条带再竖直两条带，各做内部交叉淡化。"""
    h = composite.shape[0]
    # 上半与下半先各自水平拼好（每半是 (1024, 2048)）
    top_h = blend_axis(composite[:N_TILE, :], 1, N_OUT, blend)
    bot_h = blend_axis(composite[N_TILE:, :], 1, N_OUT, blend)
    combined = np.concatenate([top_h, bot_h], axis=0)  # (2048, 2048)
    # 竖直方向对 combined 做上下交叉淡化
    return blend_axis(combined, 0, N_OUT, blend)


def make_periodic(img, blend_w):
    h, w = img.shape
    cw = w - blend_w
    ch = h - blend_w
    t_x = np.linspace(1.0, 0.0, blend_w, endpoint=False, dtype=np.float32)[None, :]
    out_h = img[:, :cw].copy()
    out_h[:, :blend_w] = (1.0 - t_x) * img[:, :blend_w] + t_x * img[:, cw:cw + blend_w]
    t_y = np.linspace(1.0, 0.0, blend_w, endpoint=False, dtype=np.float32)[:, None]
    out = out_h[:ch, :].copy()
    out[:blend_w, :] = (1.0 - t_y) * out_h[:blend_w, :] + t_y * out_h[ch:ch + blend_w, :]
    return out


def main():
    key = os.environ.get("BAILIAN_API_KEY")
    if not key:
        sys.exit("no BAILIAN_API_KEY")
    raw_dir = os.path.join(OUT, "ai_raw")
    os.makedirs(raw_dir, exist_ok=True)

    # tile00 复用已有的 test.png（第一张好的积云图），再生成 3 张。
    src00 = os.path.join(raw_dir, "test.png")
    tiles = []
    if os.path.exists(src00):
        tiles.append(np.asarray(Image.open(src00).convert("L"), np.float32) / 255.0)
    for idx in range(1, 4):
        path = os.path.join(raw_dir, f"mother_tile{idx}.png")
        generate_one(PROMPT + f" (variant {idx})", path, key)
        tiles.append(np.asarray(Image.open(path).convert("L"), np.float32) / 255.0)

    # 拼 2x2（顺序：左上 tile0、右上 tile1、左下 tile2、右下 tile3）
    composite = np.zeros((N_OUT, N_OUT), np.float32)
    composite[:N_TILE, :N_TILE] = tiles[0]
    composite[:N_TILE, N_TILE:] = tiles[1]
    composite[N_TILE:, :N_TILE] = tiles[2]
    composite[N_TILE:, N_TILE:] = tiles[3]

    internal = crossfade_internal(composite, BLEND)
    periodic = make_periodic(internal, BLEND)  # 1984 x 1984
    img = Image.fromarray(periodic.astype(np.float32), mode="F").resize((N_OUT, N_OUT), Image.LANCZOS)
    final = np.asarray(img, np.float32)
    out_path = os.path.join(raw_dir, "mother_stitch2048.png")
    Image.fromarray((np.clip(final, 0, 1) * 255 + 0.5).astype(np.uint8), mode="L").save(out_path)
    print("saved", out_path)


if __name__ == "__main__":
    main()
