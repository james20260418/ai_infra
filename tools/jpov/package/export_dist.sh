#!/usr/bin/env bash
# =============================================================================
# export_dist.sh — 导出 JPOV 静态集成发布包（Linux + Windows）
#
# 产出（默认 output/jpov_dist/）：
#   jpov-<version>-linux-x86_64/
#     include/jpov/jpov.h                  ← 布局 B：保留 interface/ 层级
#     include/jpov/interface/*.h
#     lib/libjpov.a                        ← 合并后的单文件静态库
#     lib/pkgconfig/jpov.pc
#     lib/cmake/jpov/jpovConfig.cmake
#     VERSION  README.md
#   jpov-<version>-windows-x86_64/         （同一布局，MinGW COFF 静态库）
#   jpov-<version>-linux-x86_64.tar.gz
#   jpov-<version>-windows-x86_64.zip
#
# 为什么静态库要「合并」：
#   Bazel 的 cc_library 默认把依赖拆成 100+ 个 .a / .pic.o，链接命令是一份
#   15 KB 的参数文件。分发时消费者只应该看到 -ljpov。合并脚本按 cc_binary
#   的真实链接参数抽取全部成员，重命名去重后打成单个 libjpov.a。
#
# ⚠️ 两个 Bazel 输出基座必须隔离：
#   Linux 用默认 output base；Windows 用独立 --output_base（默认
#   /tmp/bazel_win_jpov）。混用同一个 output base 会让 COFF 覆盖 ELF 目标文件，
#   而 Bazel 不会察觉（它只按 action 缓存判断「最新」）。
#
# 用法：
#   tools/jpov/package/export_dist.sh
#   tools/jpov/package/export_dist.sh --version 1.0.0
#   tools/jpov/package/export_dist.sh --platforms linux
#   tools/jpov/package/export_dist.sh --skip-build      # 复用已有 bazel 产物
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
JPOV_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_DIR="$(cd "$JPOV_DIR/../.." && pwd)"

VERSION="0.0.0-dev"
DIST_ROOT="$REPO_DIR/output/jpov_dist"
PLATFORMS="linux,windows"
DO_BUILD=1
WIN_OUTPUT_BASE="${JPOV_WIN_OUTPUT_BASE:-/tmp/bazel_win_jpov}"

usage() {
    sed -n '2,40p' "$0" | sed 's/^# \{0,1\}//'
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --version) VERSION="$2"; shift 2 ;;
        --dist-dir) DIST_ROOT="$2"; shift 2 ;;
        --platforms) PLATFORMS="$2"; shift 2 ;;
        --skip-build) DO_BUILD=0; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "未知参数: $1" >&2; usage; exit 2 ;;
    esac
done

# 版本号会拼进目录名并被 rm -rf/ tar/zip 使用：必须是单段安全字符，
# 绝不允许路径分隔符或 ".."（否则 --version ../../.. 会删到 DIST_ROOT 之外）。
if [[ ! "$VERSION" =~ ^[0-9A-Za-z][0-9A-Za-z._-]*$ ]] || [[ "$VERSION" == *".."* ]]; then
    echo "非法 --version: $VERSION（只允许字母/数字/._-，且不能含 ..）" >&2
    exit 2
fi

log()  { printf '\n==> %s\n' "$*"; }
fail() { printf '错误: %s\n' "$*" >&2; exit 1; }

write_pc() {
    local out="$1" platform="$2"
    mkdir -p "$(dirname "$out")"
    {
        echo "prefix=\${pcfiledir}/../.."
        echo "exec_prefix=\${prefix}"
        echo "includedir=\${prefix}/include"
        echo "libdir=\${prefix}/lib"
        echo ""
        echo "Name: jpov"
        echo "Description: JPOV rendering sandbox (static library)"
        echo "Version: $VERSION"
        echo "URL: https://github.com/james20260418/ai_infra"
        if [[ "$platform" == "windows" ]]; then
            echo "Libs: -L\${libdir} -ljpov -static -lopengl32 -lwinmm -lgdi32 -luser32 -lkernel32 -lws2_32 -lpthread -lm"
        else
            echo "Libs: -L\${libdir} -ljpov -lGL -lX11 -lXrandr -lXinerama -lXcursor -lXi -lXrender -ldl -lpthread -lm"
        fi
        echo "Cflags: -I\${includedir} -std=c++20"
    } > "$out"
}

write_cmake() {
    local out="$1" platform="$2"
    mkdir -p "$(dirname "$out")"
    local syslibs
    if [[ "$platform" == "windows" ]]; then
        syslibs='opengl32;winmm;gdi32;user32;kernel32;ws2_32;pthread;m'
    else
        syslibs='GL;X11;Xrandr;Xinerama;Xcursor;Xi;Xrender;dl;pthread;m'
    fi
    cat > "$out" <<EOF
# jpovConfig.cmake — 由 export_dist.sh 生成，不要手改。
# 用法：find_package(jpov REQUIRED) + target_link_libraries(app PRIVATE jpov::jpov)

get_filename_component(_jpov_prefix "\${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

add_library(jpov::jpov STATIC IMPORTED)
set_target_properties(jpov::jpov PROPERTIES
    IMPORTED_LOCATION "\${_jpov_prefix}/lib/libjpov.a"
    INTERFACE_INCLUDE_DIRECTORIES "\${_jpov_prefix}/include"
    INTERFACE_COMPILE_FEATURES "cxx_std_20"
    INTERFACE_LINK_LIBRARIES "$syslibs"
)
unset(_jpov_prefix)
EOF
    cat > "$(dirname "$out")/jpovConfigVersion.cmake" <<EOF
set(PACKAGE_VERSION "$VERSION")
if(PACKAGE_VERSION STREQUAL PACKAGE_FIND_VERSION)
    set(PACKAGE_VERSION_COMPATIBLE TRUE)
    set(PACKAGE_VERSION_EXACT TRUE)
else()
    set(PACKAGE_VERSION_COMPATIBLE FALSE)
endif()
EOF
}

write_readme() {
    local dir="$1" platform="$2"
    cat > "$dir/README.md" <<EOF
# JPOV $VERSION — $platform-x86_64（静态库）

## 目录

\`\`\`
include/jpov/jpov.h           入口头
include/jpov/interface/       公共接口（布局 B，保留 interface 层级）
lib/libjpov.a                 单文件静态库
lib/pkgconfig/jpov.pc         pkg-config
lib/cmake/jpov/jpovConfig.cmake
\`\`\`

## 编译一个程序

\`\`\`bash
c++ -std=c++20 -I<dist>/include app.cc -L<dist>/lib -ljpov \\
    -lGL -lX11 -lXrandr -lXinerama -lXcursor -lXi -lXrender -ldl -lpthread -lm
\`\`\`

pkg-config：

\`\`\`bash
export PKG_CONFIG_PATH=<dist>/lib/pkgconfig
c++ -std=c++20 app.cc \$(pkg-config --cflags --libs jpov)
\`\`\`

CMake：

\`\`\`cmake
find_package(jpov REQUIRED)
target_link_libraries(app PRIVATE jpov::jpov)
\`\`\`

## 运行前提

- OpenGL 3.3 core 或更高，且 \`GL_MAX_TEXTURE_IMAGE_UNITS >= 18\`
- Linux 需要 X11 显示（无头机器用 \`xvfb-run -a\`）
- 静态链接，不依赖 libjpov.so
EOF
}

stage_headers() {
    local include_dir="$1"
    mkdir -p "$include_dir"
    python3 "$SCRIPT_DIR/stage_headers.py" "$JPOV_DIR" "$include_dir"
}

package_linux() {
    local out="$DIST_ROOT/jpov-$VERSION-linux-x86_64"
    case "$out" in "$DIST_ROOT"/*) ;; *) fail "输出路径越界: $out" ;; esac
    rm -rf "$out"
    mkdir -p "$out/lib"

    local bazel_bin exec_root params ar_tool
    if [[ "$DO_BUILD" == 1 ]]; then
        log "构建 Linux（默认 output base）"
        ( cd "$REPO_DIR" && bazel build //tools/jpov:jpov_skylight_viewer )
    fi
    bazel_bin="$(cd "$REPO_DIR" && bazel info bazel-bin)"
    exec_root="$(cd "$REPO_DIR" && bazel info execution_root)"
    params="$bazel_bin/tools/jpov/jpov_skylight_viewer-2.params"
    [[ -f "$params" ]] || fail "找不到 Linux 链接参数: $params"
    ar_tool="$(command -v ar)" || fail "找不到 ar"

    stage_headers "$out/include"
    log "合并 Linux 静态库"
    python3 "$SCRIPT_DIR/make_static_archive.py" "$params" "$out/lib/libjpov.a" \
        "$exec_root" "$ar_tool" "/_objs/jpov_skylight_viewer.exe/" "/_objs/jpov_skylight_viewer/"

    # 防混产：Linux 归档里必须是 ELF 目标文件（magic 7f 45 4c 46）。
    local first_member magic
    first_member="$("$ar_tool" t "$out/lib/libjpov.a" | sed -n '1p')"
    magic="$("$ar_tool" p "$out/lib/libjpov.a" "$first_member" | head -c 4 | od -An -tx1 | tr -d ' \n' || true)"
    if [[ "$magic" != "7f454c46" ]]; then
        fail "Linux 静态库不是 ELF（magic=$magic；output base 被 Windows 构建污染？先 bazel clean）"
    fi

    write_pc "$out/lib/pkgconfig/jpov.pc" linux
    write_cmake "$out/lib/cmake/jpov/jpovConfig.cmake" linux
    write_readme "$out" linux
    echo "$VERSION" > "$out/VERSION"
    log "打包 Linux tar.gz"
    ( cd "$DIST_ROOT" && tar czf "jpov-$VERSION-linux-x86_64.tar.gz" "jpov-$VERSION-linux-x86_64" )
}

package_windows() {
    local out="$DIST_ROOT/jpov-$VERSION-windows-x86_64"
    case "$out" in "$DIST_ROOT"/*) ;; *) fail "输出路径越界: $out" ;; esac
    rm -rf "$out"
    mkdir -p "$out/lib"

    local bazel_bin exec_root params ar_tool
    if [[ "$DO_BUILD" == 1 ]]; then
        log "构建 Windows（独立 output base: $WIN_OUTPUT_BASE）"
        ( cd "$REPO_DIR" && bazel --output_base="$WIN_OUTPUT_BASE" build \
            //tools/jpov:jpov_skylight_viewer.exe --config=windows )
    fi
    bazel_bin="$(cd "$REPO_DIR" && bazel --output_base="$WIN_OUTPUT_BASE" info bazel-bin --config=windows)"
    exec_root="$(cd "$REPO_DIR" && bazel --output_base="$WIN_OUTPUT_BASE" info execution_root --config=windows)"
    params="$bazel_bin/tools/jpov/jpov_skylight_viewer.exe-2.params"
    [[ -f "$params" ]] || fail "找不到 Windows 链接参数: $params"
    ar_tool="$(command -v x86_64-w64-mingw32-ar || true)"
    [[ -n "$ar_tool" ]] || fail "找不到 x86_64-w64-mingw32-ar（apt install binutils-mingw-w64-x86-64）"

    stage_headers "$out/include"
    log "合并 Windows 静态库"
    python3 "$SCRIPT_DIR/make_static_archive.py" "$params" "$out/lib/libjpov.a" \
        "$exec_root" "$ar_tool" "/_objs/jpov_skylight_viewer.exe/" "/_objs/jpov_skylight_viewer/"

    # MinGW x86_64 COFF 的 machine 字段 = 0x8664（小端 64 86）。
    local first_member magic
    first_member="$("$ar_tool" t "$out/lib/libjpov.a" | sed -n '1p')"
    magic="$("$ar_tool" p "$out/lib/libjpov.a" "$first_member" | head -c 2 | od -An -tx1 | tr -d ' \n' || true)"
    if [[ "$magic" != "6486" ]]; then
        fail "Windows 静态库不是 x86_64 COFF（magic=$magic）"
    fi

    write_pc "$out/lib/pkgconfig/jpov.pc" windows
    write_cmake "$out/lib/cmake/jpov/jpovConfig.cmake" windows
    write_readme "$out" windows
    echo "$VERSION" > "$out/VERSION"
    log "打包 Windows zip"
    ( cd "$DIST_ROOT" && rm -f "jpov-$VERSION-windows-x86_64.zip" && \
      python3 -m zipfile -c "jpov-$VERSION-windows-x86_64.zip" "jpov-$VERSION-windows-x86_64" )
}

mkdir -p "$DIST_ROOT"
DIST_ROOT="$(cd "$DIST_ROOT" && pwd)"
IFS=',' read -r -a wanted <<< "$PLATFORMS"
for p in "${wanted[@]}"; do
    case "$p" in
        linux) package_linux ;;
        windows) package_windows ;;
        *) fail "未知平台: $p（只支持 linux / windows）" ;;
    esac
done

if command -v sha256sum >/dev/null; then
    ( cd "$DIST_ROOT" && for f in ./*.tar.gz ./*.zip; do
        [[ -f "$f" ]] && sha256sum "$f"
      done > SHA256SUMS )
fi

log "完成。产物："
ls -lh "$DIST_ROOT" | sed 's/^/  /'
