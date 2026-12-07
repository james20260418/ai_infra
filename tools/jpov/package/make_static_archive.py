#!/usr/bin/env python3
"""把 Bazel 链接参数里的目标文件/静态库合并成单个静态库。

用法:
  make_static_archive.py <params-file> <output.a> <execroot> <ar-tool> [exclude-substr...]

背景:
  Bazel 的 cc_library 产物默认是一堆 .pic.o + 少量第三方 .a，靠链接命令行
  一次性喂给 ld。发布 dist 时消费者不应该看到这份 15 KB 的路径清单，所以这里
  把同一个 cc_binary 链接参数里出现的全部目标文件与第三方库合并成一个 .a。

  合并后的 .a 与「原来那串 --start-lib 对象 + .a」在符号层面等价（ld 会在
  单个归档内反复解析未定义符号），但文件名/路径全部脱敏，且不再依赖 Bazel。

为什么不用 `ar -M` 直接 ADDARCHIVE:
  ar 的成员名是 basename，不同库里的同名成员（如 log.o / time.o）会互相覆盖。
  因此先把每个成员复制成唯一文件名（序号前缀），再一次性打包。
"""

import os
import shutil
import subprocess
import sys
import tempfile


def fail(msg: str) -> None:
    print(f"make_static_archive: {msg}", file=sys.stderr)
    sys.exit(1)


def main() -> None:
    if len(sys.argv) < 5:
        fail("usage: make_static_archive.py <params> <out.a> <execroot> <ar> [exclude...]")
    params_path, out_a, execroot, ar_tool = sys.argv[1:5]
    excludes = sys.argv[5:]

    tokens = [line.strip() for line in open(params_path, encoding="utf-8")
              if line.strip()]

    inputs = []          # [(kind, path)] kind = obj | archive
    for tok in tokens:
        if tok.startswith("-") or tok.startswith("@"):
            continue
        if tok.endswith(".o"):
            inputs.append(("obj", tok))
        elif tok.endswith(".a"):
            inputs.append(("archive", tok))

    if not inputs:
        fail(f"参数文件里没有找到 .o/.a: {params_path}")

    out_dir = os.path.dirname(os.path.abspath(out_a))
    os.makedirs(out_dir, exist_ok=True)

    seen = set()
    staged = []
    missing = []
    with tempfile.TemporaryDirectory(prefix="jpov_ar_") as tmp:
        index = 0
        for kind, rel in inputs:
            if any(x in rel for x in excludes):
                continue
            src = rel if os.path.isabs(rel) else os.path.join(execroot, rel)
            if not os.path.exists(src):
                missing.append(rel)
                continue
            real = os.path.realpath(src)
            if real in seen:
                continue
            seen.add(real)

            if kind == "obj":
                dst = os.path.join(tmp, f"{index:05d}_{os.path.basename(rel)}")
                shutil.copyfile(src, dst)
                staged.append(dst)
                index += 1
                continue

            # 归档：先校验成员名，再解包（校验必须在 ar x 之前：
            # 恶意成员名 ../../x 会在解包阶段就写到临时目录之外）。
            members = [line for line in subprocess.run(
                [ar_tool, "t", src], check=True, stdout=subprocess.PIPE,
                text=True).stdout.splitlines() if line]
            for member in members:
                norm_member = os.path.normpath(member)
                if (os.path.isabs(norm_member) or norm_member == ".." or
                        norm_member.startswith("../")):
                    fail(f"归档成员路径非法: {src} :: {member}")
            extract_dir = os.path.join(tmp, f"x{index:05d}")
            os.makedirs(extract_dir, exist_ok=True)
            subprocess.run([ar_tool, "x", src], cwd=extract_dir, check=True)
            for member in members:
                norm_member = os.path.normpath(member)
                member_path = os.path.join(extract_dir, norm_member)
                real = os.path.realpath(member_path)
                base = os.path.realpath(extract_dir)
                if real != base and not real.startswith(base + os.sep):
                    fail(f"归档成员逃逸临时目录: {src} :: {member}")
                if not os.path.exists(member_path):
                    fail(f"归档成员缺失: {src} :: {member}")
                dst = os.path.join(tmp, f"{index:05d}_{member}")
                shutil.copyfile(member_path, dst)
                staged.append(dst)
                index += 1

        if missing:
            fail("以下链接输入不存在（先确认 bazel build 成功）:\n  " +
                 "\n  ".join(missing))

        if os.path.exists(out_a):
            os.remove(out_a)
        # 分块调用，避免命令行过长。
        chunk = 200
        for i in range(0, len(staged), chunk):
            subprocess.run([ar_tool, "rcs", out_a, *staged[i:i + chunk]], check=True)

    size_mb = os.path.getsize(out_a) / (1024.0 * 1024.0)
    print(f"merged {len(staged)} members -> {out_a} ({size_mb:.1f} MiB)")


if __name__ == "__main__":
    main()
