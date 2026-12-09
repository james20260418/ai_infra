#!/usr/bin/env bash
# =============================================================================
# make_demo_font.sh — 重新生成 release demo 用的 CJK 子集字体
#
# 为什么需要：完整 NotoSansCJK-Regular.ttc 是 19.5 MB，而 release demo 每个文件夹
# 都要带一份字体。demo 只需要「UI 文案 + 常用中文（GB2312）+ 全部 CJK BMP」，
# 子集后 6.4 MB，覆盖范围不变（含 4E00-9FFF + 3400-4DBF Ext-A）。
#
# 依赖：fonttools（pip install fonttools）；只在重新生成时用，构建 demo 不需要。
#
# 用法：
#   tools/jpov/fonts/make_demo_font.sh
#   → 覆盖 tools/jpov/fonts/NotoSansCJK-DemoSubset.otf
#
# 注意：取 TTC 的 face 2（Noto Sans CJK SC）。改字符集/字体后，重跑 5 个
# release demo 的 build_demo.sh，确认中文 UI 没有 tofu。
# =============================================================================
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SRC="${1:-$HERE/NotoSansCJK-Regular.ttc}"
OUT="${2:-$HERE/NotoSansCJK-DemoSubset.otf}"

command -v pyftsubset >/dev/null || {
    echo "错误: 找不到 pyftsubset（pip install fonttools）" >&2
    exit 1
}
[[ -f "$SRC" ]] || { echo "错误: 找不到源字体 $SRC" >&2; exit 1; }

TMP_CHARS="$(mktemp)"
TMP_CHARS_GB="$(mktemp)"
trap 'rm -f "$TMP_CHARS" "$TMP_CHARS_GB"' EXIT

python3 - "$ROOT" "$TMP_CHARS" "$TMP_CHARS_GB" <<'PY'
import glob
import sys

root, out, out_gb = sys.argv[1], sys.argv[2], sys.argv[3]
chars = set()
# Latin / 标点 / 全角
chars.update(chr(c) for c in range(0x20, 0x7F))
chars.update(chr(c) for c in range(0xA0, 0x100))
chars.update(chr(c) for c in range(0x2000, 0x2070))
chars.update(chr(c) for c in range(0x3000, 0x3040))
chars.update(chr(c) for c in range(0xFF00, 0xFFF0))
# GB2312 全部（常用中文）
for hi in range(0xA1, 0xF8):
    for lo in range(0xA1, 0xFF):
        try:
            chars.add(bytes([hi, lo]).decode("gb2312"))
        except UnicodeDecodeError:
            pass
# demo 源码/README 里出现的所有字符（含英文与符号）
for pattern in ("tools/jpov/release_demos/*/*.cc",
                "tools/jpov/release_demos/*/README.md"):
    for path in glob.glob(f"{root}/{pattern}"):
        chars.update(open(path, encoding="utf-8").read())
chars = {c for c in chars if ord(c) >= 0x20 and c not in "\n\r\t"}
open(out_gb, "w", encoding="utf-8").write("".join(sorted(chars)))
print(f"charset GB2312: {len(chars)} chars")
# 全量版：再加全部 CJK BMP + Extension A（任意中文输入不 tofu）
chars.update(chr(c) for c in range(0x3400, 0x4DC0))
chars.update(chr(c) for c in range(0x4E00, 0xA000))
open(out, "w", encoding="utf-8").write("".join(sorted(chars)))
print(f"charset full: {len(chars)} chars")
PY

# face 2 = Noto Sans CJK SC；CFF 子集，stb_truetype 可以直接读。
# 全量版（sp_ui 这种有文本输入的 demo 用）
pyftsubset "$SRC" \
    --font-number=2 \
    --text-file="$TMP_CHARS" \
    --output-file="$OUT" \
    --no-hinting \
    --layout-features=''

# GB2312 版（无文本输入的 demo 用，1.6 MB）
pyftsubset "$SRC" \
    --font-number=2 \
    --text-file="$TMP_CHARS_GB" \
    --output-file="${OUT%.otf}-GB.otf" \
    --no-hinting \
    --layout-features=''

ls -lh "$OUT" "${OUT%.otf}-GB.otf"
