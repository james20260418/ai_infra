#!/usr/bin/env python3
"""把 JPOV 公共头按「布局 B」铺进 dist/include。

布局 B（2026-12-07 Danis 拍板）:
  dist/include/jpov/jpov.h
  dist/include/jpov/interface/<公共头（由 jpov.h 闭包决定）>
即**保留 interface 层级**，而不是把所有头拍平到 jpov/ 下。

同时把仓库内包含路径 `#include "tools/jpov/interface/x.h"` 改写成
发布态 `#include "jpov/interface/x.h"`；写入后做三项洁净度检查：
  · 不允许残留 "tools/jpov/" 包含
  · 不允许 include <glog/...>
  · 不允许 include "..." 指向 src/
"""

import os
import re
import sys


def fail(msg: str) -> None:
    print(f"stage_headers: {msg}", file=sys.stderr)
    sys.exit(1)


def main() -> None:
    if len(sys.argv) != 3:
        fail("usage: stage_headers.py <jpov-root> <out-include-dir>")
    root, out_inc = (os.path.abspath(p) for p in sys.argv[1:3])
    entry = os.path.join(root, "include", "jpov", "jpov.h")
    if not os.path.exists(entry):
        fail(f"找不到入口头: {entry}")

    include_re = re.compile(r'#include\s+"([^"]+)"')

    closure = []
    seen = set()

    def walk(rel: str) -> None:
        # 头文件里的 include 是仓库内相对路径；拒绝绝对路径与 .. 逃逸，
        # 避免恶意/误写的头把文件铺到 dist 之外。
        rel = os.path.normpath(rel)
        if os.path.isabs(rel) or rel == ".." or rel.startswith("../"):
            fail(f"非法头路径（逃逸出仓库）: {rel}")
        if rel in seen:
            return
        seen.add(rel)
        path = os.path.join(root, rel)
        if not os.path.exists(path):
            fail(f"包含的头不存在: {rel}")
        closure.append(rel)
        for inc in include_re.findall(open(path, encoding="utf-8").read()):
            if inc.startswith("tools/jpov/"):
                walk(inc[len("tools/jpov/"):])

    # 入口 1：框架门面。
    walk("include/jpov/jpov.h")
    # 入口 2：即时模式 UI（demo 面板要用；jpov.h 不 include 它，但它是公共接口）。
    walk("interface/ui.h")

    # 公共「能力」头必须可达 —— 否则头文件写着公共 API，dist 消费者却 include 不到。
    # 2026-12-08 的动画 API 就是这么漏的：animation_clip/sampler/retarget 三个头
    # 一直存在，但不在 jpov.h 的闭包里，打包时被静默跳过。
    required = [
        ("interface/animation_clip.h", "FBXClip / LoadFbxAnimation"),
        ("interface/animation_sampler.h", "SampleClipPose"),
        ("interface/skeleton_retarget.h", "BodyRetargetPose"),
        ("interface/water_config.h", "WaterConfig / BuildWater"),
        ("interface/cloud_server.h", "CloudServer / CloudServerConfig"),
    ]
    missing = [f"{rel}（{what}）" for rel, what in required if rel not in seen]
    if missing:
        fail("公共能力头没进 dist 闭包（jpov.h 少 include？）:\n  " + "\n  ".join(missing))

    for rel in closure:
        src = os.path.join(root, rel)
        # 仓库内入口是 include/jpov/jpov.h；dist 的 include 根目录就是它的父目录，
        # 因此铺出去时去掉开头的 include/（否则会变成 include/include/jpov/...）。
        rel_out = (rel[len("include/"):] if rel.startswith("include/")
                   else "jpov/" + rel)
        dst = os.path.join(out_inc, rel_out)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        text = open(src, encoding="utf-8").read()
        text = text.replace('#include "tools/jpov/', '#include "jpov/')
        open(dst, "w", encoding="utf-8").write(text)

    # 洁净度检查（发布头必须自洽）
    bad = []
    for rel in closure:
        rel_out = (rel[len("include/"):] if rel.startswith("include/")
                   else "jpov/" + rel)
        text = open(os.path.join(out_inc, rel_out), encoding="utf-8").read()
        if re.search(r'#include\s+"tools/jpov/', text):
            bad.append(f"{rel}: 残留 tools/jpov/ 包含路径")
        if re.search(r'#include\s+[<"]glog/', text):
            bad.append(f"{rel}: 暴露 glog")
        if re.search(r'#include\s+"[^"]*src/', text):
            bad.append(f"{rel}: 暴露 src/")
    if bad:
        fail("公共头洁净度检查失败:\n  " + "\n  ".join(bad))

    print(f"staged {len(closure)} headers -> {out_inc}")
    for rel in closure:
        rel_out = (rel[len("include/"):] if rel.startswith("include/")
                   else "jpov/" + rel)
        print(f"  {rel_out}")


if __name__ == "__main__":
    main()
