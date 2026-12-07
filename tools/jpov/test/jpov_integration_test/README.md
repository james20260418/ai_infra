# JPOV 静态集成验收（jpov_integration_test）

**这组文件不属于 Bazel 构建** —— 它是发布包的「消费者视角」验收：只用
`dist/` 里的公共头和 `libjpov.a`，纯 `g++` / MinGW 编译一个真实应用。

## 它证明什么

| 验收点 | 怎么证明 |
|---|---|
| 公共头自洽 | 只 `#include "jpov/jpov.h"`，不 include `tools/jpov/src/`，不需要 glog 头 |
| 静态库可消费 | `-L<dist>/lib -ljpov` 一条链接完成；`ldd` 里没有 `libjpov.so` |
| 跨平台 | Linux ELF + Windows PE（MinGW，`-static`，无 `.dll` 依赖） |
| 真能出图 | Linux 侧 `xvfb-run` 跑一帧，校验 PNG 签名/尺寸/大小 |

应用本身是**简版天光查看器**：灰色地面 + 三块不同 PBR 材质的方块 + 标准天光
（`CreateDefaultSkyCommand` 推导主平行光与 ambient）。没有模型加载、没有 UI 面板、
没有字体依赖 —— 刻意把变量压到只剩「JPOV 渲染主链」。

## 用法

```bash
# 1) 先导出发布包（Linux + Windows）
tools/jpov/package/export_dist.sh

# 2) 编译 + Linux 跑一帧截图
tools/jpov/test/jpov_integration_test/build_and_run.sh --run

# 只编某一个平台
tools/jpov/test/jpov_integration_test/build_and_run.sh --platform linux --run
tools/jpov/test/jpov_integration_test/build_and_run.sh --platform windows

# 定位闪退：可见窗口跑一帧（窗口/GL 路径） / 纯 headless 自检
output/jpov_integration_test/windows/minimal_skylight_viewer.exe --smoke out.png
output/jpov_integration_test/windows/minimal_skylight_viewer.exe --diag

# 指定 dist（默认自动找 output/jpov_dist/ 下最新包）
tools/jpov/test/jpov_integration_test/build_and_run.sh \
    --dist /path/to/jpov-0.0.0-dev-linux-x86_64 --run
```

产物在 `output/jpov_integration_test/{linux,windows}/`。

## Windows 闪退怎么定位（行车记录仪日志）

exe 同级会生成 **固定文件名** `jpov_integration_log.txt`（不再是时间戳名）。
这份日志在 **CRT 初始化阶段**就打开，所以能覆盖「main 之前就崩」的情况；
如果 exe 放在 `\\wsl$` / 网络盘 / 只读目录，改落到
`%TEMP%\jpov_integration_log.txt`，路径写在日志第一行。

日志里会记录：
- `[boot]`：CRT init / main 进入
- `[stage]`：Init / Setup / RunOnce / Run 的前后
- 未捕获异常：异常码、出错地址、**exe RVA**、栈上的返回地址
  （可用 `x86_64-w64-mingw32-addr2line -e <exe> -f -C 0x<RVA>` 反查）

建议的定位顺序：

```powershell
# 1) 纯 headless：只验证 GL/着色器/一帧渲染（不建可见窗口）
.\minimal_skylight_viewer.exe --diag

# 2) 可见窗口 + 一帧：验证窗口创建 + WGL context
.\minimal_skylight_viewer.exe --smoke out.png

# 3) 交互模式（真正的 Run 循环）
.\minimal_skylight_viewer.exe
```

任何一步闪退，把同目录的 `jpov_integration_log.txt` 发出来即可。

## 为什么 Windows 要单独一个 Bazel output base

`export_dist.sh` 的 Windows 构建固定用 `--output_base=/tmp/bazel_win_jpov`。
Bazel 5 的 `--config=windows` **不会**把产物放进另一个输出目录：同一个
`bazel-bin` 里的 `.a` / `.pic.o` 会被 COFF 覆盖，而 Bazel 只按 action 缓存判断
「最新」，不会发现文件格式已经变了。混用会导致下一次 Linux 链接拿到 COFF 目标文件。
脚本在合并静态库后会检查归档成员 magic（ELF `7f454c46` / COFF `6486`），
不匹配直接失败。
