# JPOV 静态集成验收（jpov_integration_test）

**这组文件不属于 Bazel 构建** —— 它是发布包的「消费者视角」验收：只用
`dist/` 里的公共头和 `libjpov.a`，纯 `g++` / MinGW 编译一个真实应用。

## 它证明什么

| 验收点 | 怎么证明 |
|---|---|
| 公共头自洽 | 只 include `<jpov/jpov.h>` / `<jpov/interface/ui.h>`，不碰 `src/`、不需要 glog 头 |
| 静态库可消费 | `-L<dist>/lib -ljpov` 一条链接完成；`ldd` 里没有 `libjpov.so` |
| 跨平台 | Linux ELF + Windows PE（MinGW，`-mwindows` GUI 子系统，无控制台） |
| 真能出图 | Linux 侧 `xvfb-run` 跑一帧，校验 PNG 签名/尺寸/大小 |
| 标准 debug 日志 | 每次启动生成/截断 `jpov_debug.log`，超限自动截断 |

应用本身是**简版天光查看器**：
- 三块不同 PBR 材质的方块（低反 / 高光 / 金属）+ 灰色地面 + 柱子 + 墙
- 右键拖拽旋转视角、滚轮缩放
- 底部面板：浊度 / 太阳仰角 / 太阳方位 / 季节色温 / 环境镜面 + 天光消费量
- 天光由 `CreateDefaultSkyCommand` 推导主平行光与 ambient

## 用法

```bash
# 1) 先导出发布包（Linux + Windows）
tools/jpov/package/export_dist.sh

# 2) 编译 + Linux 跑一帧截图
tools/jpov/test/jpov_integration_test/build_and_run.sh --run

# 只编某一个平台
tools/jpov/test/jpov_integration_test/build_and_run.sh --platform linux --run
tools/jpov/test/jpov_integration_test/build_and_run.sh --platform windows

# 定位闪退：可见窗口跑一帧 / 纯 headless 自检
output/jpov_integration_test/windows/minimal_skylight_viewer.exe --smoke out.png
output/jpov_integration_test/windows/minimal_skylight_viewer.exe --diag
```

产物在 `output/jpov_integration_test/{linux,windows}/`。Windows 版旁边会带
`fonts/`（面板文字用）；只拷 exe 也能跑，但没有底部面板。

## Windows 闪退怎么定位（行车记录仪日志）

**标准通路**：每次 `JPOV::Init()` 都会把 stderr 截断重定向到 exe 同级
`jpov_debug.log`（可见窗口默认开；headless 由
`Config::debug_log_in_headless` 控制）。所有 `JPOV_LOG_*` / glog / 第三方库输出 /
`CHECK` 崩溃栈 / 未捕获异常都写进同一个文件。

- **每次启动清空**：不会跨启动累积。
- **体积上限**：`Config::debug_log_max_bytes`（默认 8 MiB，每帧检查，超限截断）。
  调试时可用环境变量 `JPOV_DEBUG_LOG_MAX_BYTES=<字节>` 临时压小。
- 落不了盘（`\\wsl$` / 网络盘 / 只读目录）时退到 `%TEMP%\jpov_debug.log`，
  真实路径写在日志第一行与 `--diag` 输出里。

建议的定位顺序：

```powershell
# 1) 纯 headless：只验证 GL/着色器/一帧渲染（不建可见窗口）
.\minimal_skylight_viewer.exe --diag

# 2) 可见窗口 + 一帧：验证窗口创建 + WGL context
.\minimal_skylight_viewer.exe --smoke out.png

# 3) 交互模式（真正的 Run 循环）
.\minimal_skylight_viewer.exe
```

任何一步闪退，把同目录的 `jpov_debug.log` 发出来即可。日志里有
`GL init: renderer=... max_fs_tex_units=...` 和能力不足的具体 `Check failed:` 行。

## 为什么 Windows 要单独一个 Bazel output base

`export_dist.sh` 的 Windows 构建固定用 `--output_base=/tmp/bazel_win_jpov`。
Bazel 5 的 `--config=windows` **不会**把产物放进另一个输出目录：同一个
`bazel-bin` 里的 `.a` / `.pic.o` 会被 COFF 覆盖，而 Bazel 只按 action 缓存判断
「最新」，不会发现文件格式已经变了。混用会导致下一次 Linux 链接拿到 COFF 目标文件。
脚本在合并静态库后会检查归档成员 magic（ELF `7f454c46` / COFF `6486`），
不匹配直接失败。
