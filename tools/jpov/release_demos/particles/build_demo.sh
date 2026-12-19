#!/usr/bin/env bash
# =============================================================================
# build_demo.sh — <DEMO> demo 的**唯一构建入口**（独立脚本，不依赖上层脚本）
#
# 流程（与发版一致）：
#   1) 默认先跑 tools/jpov/package/export_dist.sh，出最新的 Linux + Windows 发布包；
#      --no-export 可跳过这一步（直接用 output/jpov_dist/ 下最新的包，便于快速迭代）。
#   2) 用发布包的公共头 + libjpov.a 编译本目录的 <DEMO>_demo.cc（默认双平台）。
#   3) 把字体 + 本 demo 需要的资产拷到 exe 同级（相对路径解析，双击可跑）。
#
# 用法（cwd = 仓库根）：
#   tools/jpov/release_demos/<DEMO>/build_demo.sh                 # 出包 + 编 Linux + Windows
#   tools/jpov/release_demos/<DEMO>/build_demo.sh --no-export     # 用现成包，只编
#   tools/jpov/release_demos/<DEMO>/build_demo.sh --platform linux
#   tools/jpov/release_demos/<DEMO>/build_demo.sh --dist <某平台 dist 目录>
#
# 产物：output/release_demos/<DEMO>/{linux,windows}/<DEMO>_demo[.exe]（旁边带 fonts/ assets/）
# =============================================================================

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
JPOV_DIR="$(cd "$HERE/../.." && pwd)"
REPO_DIR="$(cd "$JPOV_DIR/../.." && pwd)"

DEMO="particles"                       # 本目录的 demo 名（源文件 = ${DEMO}_demo.cc）
CJK_FONT="NotoSansCJK-DemoSubset.otf"   # 通用规范汉字表 8105 字子集（约 1.9MB）
OUT_ROOT="$REPO_DIR/output/release_demos/$DEMO"

# 本 demo 需要的资产：源路径（相对 tools/jpov/）：目标路径（相对 exe 目录）
ASSETS=(
    "assets/fire/mp/flames_pairs_v71_12x6.png:assets/flames_v71_12x6.png"
    "assets/smoke/danis_smoke_s5orig_soft_12x6.png:assets/smoke_12x6.png"
    "assets/particles/ember_soft_dot.png:assets/ember.png"
    "assets/water/water_s5_flow_12x6.png:assets/water_12x6.png"
)

PLATFORM="all"
DIST_DIR=""
VERSION=""
DO_EXPORT=1

log()  { printf '\n==> %s\n' "$*"; }
fail() { printf '错误: %s\n' "$*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --platform) PLATFORM="$2"; shift 2 ;;
        --version) VERSION="$2"; shift 2 ;;
        --dist) DIST_DIR="$2"; shift 2 ;;
        --no-export) DO_EXPORT=0; shift ;;
        -h|--help) sed -n '2,/^$/p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "未知参数: $1" >&2; exit 2 ;;
    esac
done

case "$PLATFORM" in
    linux|windows|all) ;;
    *) fail "未知平台: $PLATFORM（linux / windows / all）" ;;
esac

if [[ -n "$DIST_DIR" && "$DIST_DIR" != /* ]]; then
    DIST_DIR="$(cd "$DIST_DIR" && pwd)" || { echo "dist 目录不存在: $DIST_DIR" >&2; exit 2; }
fi
# --dist 只对应一个平台：从目录名推断（jpov-<ver>-linux-x86_64 / -windows-x86_64），
# 并与显式 --platform 对账（拿 Windows 库编 Linux 只会在链接期报一堆无关错）。
if [[ -n "$DIST_DIR" ]]; then
    case "$(basename "$DIST_DIR")" in
        *-linux-*) DIST_PLATFORM="linux" ;;
        *-windows-*) DIST_PLATFORM="windows" ;;
        *) DIST_PLATFORM="" ;;
    esac
    if [[ -n "$DIST_PLATFORM" ]]; then
        if [[ "$PLATFORM" == "all" ]]; then
            PLATFORM="$DIST_PLATFORM"
        elif [[ "$PLATFORM" != "$DIST_PLATFORM" ]]; then
            fail "--dist 指向 $DIST_PLATFORM 包，但 --platform 是 $PLATFORM"
        fi
    elif [[ "$PLATFORM" == "all" ]]; then
        fail "--dist 目录名既不是 *-linux-* 也不是 *-windows-*，请显式给 --platform"
    fi
fi
OUT_ROOT="$(mkdir -p "$OUT_ROOT" && cd "$OUT_ROOT" && pwd)"

# ── 1) 出包（默认）──────────────────────────────────────────────────────────
if [[ "$DO_EXPORT" == 1 ]]; then
    case "$PLATFORM" in
        linux) EXPORT_PLATFORMS="linux" ;;
        windows) EXPORT_PLATFORMS="windows" ;;
        all) EXPORT_PLATFORMS="linux,windows" ;;
    esac
    export_args=(--platforms "$EXPORT_PLATFORMS")
    if [[ -n "$VERSION" ]]; then
        export_args+=(--version "$VERSION")
    fi
    log "导出最新 JPOV 发布包（$EXPORT_PLATFORMS）"
    "$JPOV_DIR/package/export_dist.sh" "${export_args[@]}"
else
    log "跳过 export：使用 output/jpov_dist/ 下最新的包"
fi

# ── 2) 找包 ────────────────────────────────────────────────────────────────
find_dist() {
    local platform="$1"
    if [[ -n "$DIST_DIR" ]]; then
        echo "$DIST_DIR"
        return
    fi
    local candidate="" latest=0 dir mtime
    for dir in "$REPO_DIR"/output/jpov_dist/jpov-*-"$platform"-*; do
        [[ -d "$dir" ]] || continue
        mtime="$(stat -c %Y "$dir" 2>/dev/null || echo 0)"
        if (( mtime > latest )); then
            latest="$mtime"
            candidate="$dir"
        fi
    done
    [[ -n "$candidate" ]] || \
        fail "找不到 $platform 发布包；先跑 tools/jpov/package/export_dist.sh（或去掉 --no-export）"
    echo "$candidate"
}

LINUX_DIST=""
WINDOWS_DIST=""
if [[ "$PLATFORM" != "windows" ]]; then
    LINUX_DIST="$(find_dist linux)" || exit 1
fi
if [[ "$PLATFORM" != "linux" ]]; then
    WINDOWS_DIST="$(find_dist windows)" || exit 1
fi

copy_runtime_assets() {
    local out="$1"
    local font missing=0
    # 产物目录是构建脚本独占的：先清掉上一次的资产；旧日志按下方规则归档。
    rm -rf "$out/assets" "$out/fonts"
    # 旧日志不要直接删：崩溃现场可能就躺在里面。只有命中致命标记才留档
    # （时间戳文件，保留最近 5 份）；普通运行的日志照旧删掉，不占空间。
    if [[ -f "$out/jpov_debug.log" ]]; then
        if grep -qE '(^F[0-9]{8} |\*\*\* (Check failure|SIG(SEGV|ABRT|BUS|FPE|ILL))|terminate called (after throwing|without an active exception)|Assertion .* failed)' \
            "$out/jpov_debug.log"; then
            ts="$(date -r "$out/jpov_debug.log" +%Y%m%d-%H%M%S)"
            mv -f "$out/jpov_debug.log" "$out/jpov_debug.log.crash.$ts.log"
        else
            rm -f "$out/jpov_debug.log"
        fi
        ls -1t "$out"/jpov_debug.log.crash.*.log 2>/dev/null | tail -n +6 | xargs -r rm -f || true
    fi
    rm -f "$out/jpov_bench.png" "$out/jpov_selfcheck.png"
    mkdir -p "$out/fonts"
    # 字体是 UI 的硬依赖：缺 DejaVu 画不出拉丁字，缺 CJK 面板会整体关掉（demo 的
    # 兜底行为）。构建期就报错，避免交付一个「看起来正常、其实没有面板」的包。
    # Latin 用 DejaVu；CJK 用通用规范汉字表子集（1.9 MB，完整 TTC 是 19.5 MB）。
    for font in DejaVuSans.ttf; do
        if [[ -f "$JPOV_DIR/fonts/$font" ]]; then
            cp -f "$JPOV_DIR/fonts/$font" "$out/fonts/"
        else
            printf '错误: 缺少字体 %s（release demo 的 UI 需要它）\n' \
                "$JPOV_DIR/fonts/$font" >&2
            missing=1
        fi
    done
    if [[ -f "$JPOV_DIR/fonts/$CJK_FONT" ]]; then
        cp -f "$JPOV_DIR/fonts/$CJK_FONT" \
            "$out/fonts/NotoSansCJK-Regular.otf"
    else
        printf '错误: 缺少字体 %s（先跑 tools/jpov/fonts/make_demo_font.sh）\n' \
            "$JPOV_DIR/fonts/$CJK_FONT" >&2
        missing=1
    fi
    (( missing == 0 )) || exit 1

    local entry src dst
    for entry in ${ASSETS[@]+"${ASSETS[@]}"}; do
        src="$JPOV_DIR/${entry%%:*}"
        dst="$out/${entry##*:}"
        if [[ ! -f "$src" ]]; then
            printf '错误: 缺少资产 %s\n' "$src" >&2
            exit 1
        fi
        mkdir -p "$(dirname "$dst")"
        cp -f "$src" "$dst"
    done

    # 交付目录自带说明：拿到 output/ 单个文件夹的人不用回仓库找 README。
    cp -f "$HERE/README.md" "$out/README.md"
}

# ── 3) 编译 ────────────────────────────────────────────────────────────────
build_linux() {
    local dist="$1"
    local out="$OUT_ROOT/linux"
    mkdir -p "$out"
    log "Linux: 编译 ${DEMO}（dist=$(basename "$dist")）"
    g++ -std=c++20 -O2 -Wall -Wextra \
        -I"$dist/include" \
        "$HERE/${DEMO}_demo.cc" \
        -L"$dist/lib" -ljpov \
        -lGL -lX11 -lXrandr -lXinerama -lXcursor -lXi -lXrender -ldl -lpthread -lm \
        -o "$out/${DEMO}_demo"
    # 只去 debug 段、保留符号表：30 MB → ~3.3 MB（崩溃栈仍有函数名）。
    strip --strip-debug "$out/${DEMO}_demo"
    # 注意：不能写 `ldd | grep -q` —— grep 提前退出会让 ldd 吃 SIGPIPE，
    # 在 `set -o pipefail` 下整条管道返回 141，检查会被静默跳过。先收全量输出。
    local deps
    deps="$(ldd "$out/${DEMO}_demo" 2>/dev/null || true)"
    if [[ "$deps" == *libjpov* ]]; then
        fail "产物仍依赖 libjpov.so，静态集成失败"
    fi
    copy_runtime_assets "$out"
    ls -lh "$out/${DEMO}_demo" | sed 's/^/  /'
}

build_windows() {
    local dist="$1"
    local out="$OUT_ROOT/windows"
    mkdir -p "$out"
    command -v x86_64-w64-mingw32-g++ >/dev/null || \
        fail "找不到 x86_64-w64-mingw32-g++（apt install g++-mingw-w64-x86-64）"
    log "Windows: MinGW 交叉编译 ${DEMO}（dist=$(basename "$dist")）"
    # MinGW + -std=c++20 打开 __STRICT_ANSI__：M_PI 需先定义 _USE_MATH_DEFINES
    # （与 .bazelrc 的 build:windows 同一约定）。
    x86_64-w64-mingw32-g++ -std=c++20 -O2 -Wall -Wextra -D_USE_MATH_DEFINES= \
        -mwindows \
        -I"$dist/include" \
        "$HERE/${DEMO}_demo.cc" \
        -L"$dist/lib" -ljpov \
        -static -lopengl32 -lwinmm -lgdi32 -luser32 -lkernel32 -lws2_32 -lpthread -lm \
        -o "$out/${DEMO}_demo.exe"
    # 只去 debug 段、保留符号表：45 MB → ~6.2 MB（崩溃栈仍有函数名）。
    x86_64-w64-mingw32-strip --strip-debug "$out/${DEMO}_demo.exe"
    local deps
    deps="$(x86_64-w64-mingw32-objdump -p "$out/${DEMO}_demo.exe" \
        2>/dev/null || true)"
    if [[ "$deps" == *"DLL Name: libjpov"* ]]; then
        fail "Windows 产物仍依赖 libjpov.dll"
    fi
    copy_runtime_assets "$out"
    ls -lh "$out/${DEMO}_demo.exe" | sed 's/^/  /'
}

if [[ "$PLATFORM" != "windows" ]]; then
    build_linux "$LINUX_DIST"
fi
if [[ "$PLATFORM" != "linux" ]]; then
    build_windows "$WINDOWS_DIST"
fi

# ── 4) 汇总 ────────────────────────────────────────────────────────────────
OUT_REL="${OUT_ROOT#"$REPO_DIR"/}"
log "完成。产物在 $OUT_REL/"
if [[ -x "$OUT_ROOT/linux/${DEMO}_demo" ]]; then
    echo "  Linux   : $OUT_REL/linux/${DEMO}_demo"
fi
if [[ -f "$OUT_ROOT/windows/${DEMO}_demo.exe" ]]; then
    echo "  Windows : $OUT_REL/windows/${DEMO}_demo.exe"
fi

# ---- JPOV 签名（身份参数：JPOV_SIGNING_IDENTITY / --identity，默认 jpov）----
"$REPO_DIR/tools/jpov/signing/sign_jpov.py" --identity "${JPOV_SIGNING_IDENTITY:-jpov}" "$OUT_ROOT"
