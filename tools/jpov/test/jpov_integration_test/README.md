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

# 指定 dist（默认自动找 output/jpov_dist/ 下最新包）
tools/jpov/test/jpov_integration_test/build_and_run.sh \
    --dist /path/to/jpov-0.0.0-dev-linux-x86_64 --run
```

产物在 `output/jpov_integration_test/{linux,windows}/`。

## 为什么 Windows 要单独一个 Bazel output base

`export_dist.sh` 的 Windows 构建固定用 `--output_base=/tmp/bazel_win_jpov`。
Bazel 5 的 `--config=windows` **不会**把产物放进另一个输出目录：同一个
`bazel-bin` 里的 `.a` / `.pic.o` 会被 COFF 覆盖，而 Bazel 只按 action 缓存判断
「最新」，不会发现文件格式已经变了。混用会导致下一次 Linux 链接拿到 COFF 目标文件。
脚本在合并静态库后会检查归档成员 magic（ELF `7f454c46` / COFF `6486`），
不匹配直接失败。
