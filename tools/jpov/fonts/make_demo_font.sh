#!/usr/bin/env bash
# =============================================================================
# make_demo_font.sh — 生成 release demo 用的 CJK 子集字体（与 demo 文案解耦）
#
# 字符集 = 《通用规范汉字表》(2013) 8105 字（第三方数据，见 togscc-8105.txt，
# MIT，来源 github.com/jaywcjlove/table-of-general-standard-chinese-characters）
#          + ASCII / Latin-1
#          + 常用标点与符号块
#            （箭头、数学、带圈数字、制表符、几何图形、全角）
#
# 字符集只来自上面的字表和通用符号块，与 demo 文案无关；
# 8105 字覆盖常用/次常用/姓氏地名科技用字；
# demo UI 与文本输入都用这一份。
#
# 依赖：fonttools（pip install fonttools）；只在生成时用，构建 demo 不需要。
# 用法：
#   tools/jpov/fonts/make_demo_font.sh
#   → 覆盖 tools/jpov/fonts/NotoSansCJK-DemoSubset.otf（约 1.9 MB）
# =============================================================================
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="${1:-$HERE/NotoSansCJK-Regular.ttc}"
OUT="${2:-$HERE/NotoSansCJK-DemoSubset.otf}"
LIST="$HERE/togscc-8105.txt"

command -v pyftsubset >/dev/null || {
    echo "错误: 找不到 pyftsubset（pip install fonttools）" >&2
    exit 1
}
[[ -f "$SRC" ]] || { echo "错误: 找不到源字体 $SRC" >&2; exit 1; }
[[ -f "$LIST" ]] || { echo "错误: 找不到字表 $LIST" >&2; exit 1; }

TMP_CHARS="$(mktemp)"
trap 'rm -f "$TMP_CHARS"' EXIT

python3 - "$LIST" "$TMP_CHARS" <<'PY'
import sys

src, out = sys.argv[1], sys.argv[2]
chars = {c for c in open(src, encoding="utf-8").read() if ord(c) >= 0x20}
# Latin / 常用标点 / 符号（不是 demo 文案，是通用的 UI 字符集）
for lo, hi in ((0x20, 0x7F), (0xA0, 0x100), (0x2000, 0x2070),
               (0x2190, 0x2200), (0x2200, 0x2300), (0x2460, 0x2500),
               (0x2500, 0x2580), (0x25A0, 0x2600), (0x2600, 0x2700),
               (0x3000, 0x3040), (0xFF00, 0xFFF0)):
    chars.update(chr(c) for c in range(lo, hi))
chars = {c for c in chars if c not in "\n\r\t"}
open(out, "w", encoding="utf-8").write("".join(sorted(chars)))
print(f"charset: {len(chars)} chars（通用规范汉字表 8105 + Latin/符号）")
PY

# face 2 = Noto Sans CJK SC；CFF 子集，stb_truetype 可以直接读。
pyftsubset "$SRC" \
    --font-number=2 \
    --text-file="$TMP_CHARS" \
    --output-file="$OUT" \
    --no-hinting \
    --layout-features=''

ls -lh "$OUT"
echo "字表来源：通用规范汉字表(2013) 8105 字；见 togscc-8105.txt / togscc-LICENSE.txt"
