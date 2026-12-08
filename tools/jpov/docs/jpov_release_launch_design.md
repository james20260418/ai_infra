# JPOV 发版（Release / Launch）设计 — 1.0 的必要条件与执行细节

> **状态**：讨论稿 · 2026-12-04 · 方向基本收敛，细节待拍板
> **用途**：定义「JPOV 满足什么条件才可以对外发一个版本」，以及发版要执行的具体步骤。
> §2 是八个需要逐条拍板的话题，每条我给了选项 + 推荐 + 代价；§7 是收敛后的 16 个问题。
> 拍板后 §4 直接转成执行清单。

**一句话判断**：
**「发 exe」今天就能做到，剩下的只是流程；「被别人当库链接」今天做不到 —— 而且不是因为难，是因为没有出口。**

---

## 0. 这篇文档的读法

| 章节 | 内容 | 谁看 |
|------|------|------|
| §1 | 现状盘点（带证据，先对齐认知） | 都看 |
| §2 | 八个待定话题：问题 / 选项 / 推荐 / 代价 | **Danis 拍板** |
| §3 | 1.0 范围提案（做什么 / 不做什么） | 都看 |
| §4 | 发版必要条件 R1~R14（可判定） | 都看 |
| §5 | 执行清单（按序） | 我执行 |
| §6 | 明确不做（防 scope creep） | 都看 |
| §7 | 16 个问题 + 我的默认答案 | **Danis 回复** |

---

## 1. 现状盘点（事实，全部有出处）

| # | 维度 | 现状 | 证据 |
|---|------|------|------|
| 1 | 构建系统 | Bazel 单仓，**离线可复现**（WORKSPACE 里没有任何 `http_archive`，第三方全在 `third_party/`） | `WORKSPACE` 注释 |
| 2 | Linux 产物 | ELF，需要 DISPLAY（WSL 里用 `xvfb-run`） | `tools/jpov/build_jpov_demo.sh` |
| 3 | Windows 产物 | **MinGW 交叉编译 + 全静态**（`--copt=-static --linkopt=-static`），单个 `.exe` 可双击 | `.bazelrc` `build:windows` 段 |
| 4 | 可执行体 | **25 个 `cc_binary`**（含 10 个 `.exe` 变体）+ 12 个 `build_*.sh` | `grep -c 'cc_binary(' tools/jpov/BUILD` |
| 5 | 测试 | **169 个 test target** | `bazel query 'tests(//tools/jpov/...)'` |
| 6 | 资源体积 | `tools/jpov/assets` **149 MB** | `du -sh` |
| 7 | 库化程度 | **零出口**：全仓没有 `cc_shared_library` / `pkg_tar` / `install` / `exports_files`（jpov 侧） | `grep` 全仓 |
| 8 | 公共头封闭性 | `include/jpov/jpov.h` **直接 include `tools/jpov/src/renderer.h`、`src/gltf_loader.h`**，还 include `<GLFW/glfw3.h>` | 读文件 |
| 9 | include 路径风格 | 仓库根相对（`#include "tools/jpov/interface/..."`）⇒ 消费者必须复制整个仓库目录布局 | 读文件 |
| 10 | 依赖形态先例 | glog / GLFW 用**预编译静态库**放 `third_party/`；protobuf 源码构建；gtest 随身 | `WORKSPACE` |

**由此得到三条结论：**

1. **双平台产物已解决** —— Windows 包在 Linux 构建机上交叉编译产出，**不需要 Windows 构建机**。这是很大的优势，别丢。
2. **「发布库」的真正障碍不是编译，是接口边界**：公共头伸进 `src/`、依赖 GLFW 头、include 路径绑定仓库布局。这三条任意一条存在，别人就拿不走。
3. **可执行体太多、没有门面**：25 个 binary 平铺给用户 = 没有产品。

---

## 2. 八个待定话题

### T1 · 发布定位：1.0 到底发布什么？

| 选项 | 含义 | 代价 |
|------|------|------|
| **A 应用型** | dist 里只有 `exe + assets + 手册`，库不对外 | 低。今天就能做 |
| **B 库型（跨实现）** | 头文件 + 二进制库，任意第三方工程 link | 极高：要 C ABI 门面（T3） |
| **C 源码型** | 给源码 + Bazel，别人自己编进自己工程 | 中，但**救不了 Windows 开发者**（要 MinGW + 整仓 + 149 MB assets） |
| **D 库型（Ubuntu-only）** | 头文件 + `libjpov.so`，只承诺 Ubuntu + 指定 GCC 工具链 | 中高：要洗公共头 + 定平台契约；但 ABI 矩阵只有一个点 |

**推荐（2026-12-03 修订）：1.0 = A + D。** 应用型照发（Windows 用户消费 exe），同时把库形态做出来，只承诺一个平台点。

为什么改：`C 源码型` 名义上是「给别人源码」，实际上**没有 Windows 开发者能因此跑起来**——那需要 MinGW 交叉工具链、整个 Bazel 仓库、149 MB assets。它只对「本来就在这个仓库里开发的人」有意义，等于没发布。要么给能用的东西，要么别承诺。

**更关键的一点（收益来源）**：把 JPOV 包成库的价值，**八成来自「接口边界」，不是「二进制」**。

| 目标 | 需要什么 | 谁受益 |
|------|---------|--------|
| (a) 别人不编译就能用 | 稳定 ABI + 平台契约 | 外部工程 |
| (b) 上下文可压缩 | **封闭的头文件 + 一份手册 + 3 个 examples** | **agent（最直接的受益者）** |

(b) 是 (a) 的前置条件，而且 (b) 本身就值回票价：agent 以后只需要 `#include <jpov/jpov.h>` 读 200 行 + 手册一页，不必每次下钻 `src/`（今天 `jpov.h` 直接 include `src/renderer.h`，不下钻根本编不过）。

> **判据**：用户拿到 dist 能双击跑起来；Ubuntu 开发者 `g++ -ljpov` 能编出东西；**agent 只读 `include/jpov/` 就能正确调用**。

---

### T2 · 分发形态：release 到底长什么样

先纠一个常见误解：**「固定的 git 分支」不是发布物**。分支会动，发布物必须不可变。

| 标识 | 作用 | 可变性 |
|------|------|--------|
| `v1.0.0` **tag** | **发布的唯一真身** | 不可变 |
| `release/1.x` 分支 | **不采用**（见 §8.6.1）；只打 tag | 可变 |
| GitHub Release 附件 | 实际交付给用户的二进制 | 不可变（附件不可改，只能重发） |

**推荐：只打 tag，不开长期 release 分支。** hotfix 走 `fix/xxx` → PR → main → 打 `v1.0.1`。理由：双分支必然漂移，等真有人在 1.0 上等 bugfix 了再开分支也不迟（那时才有人需要）。

**dist 目录结构（2026-12-04 按 §8.5 更新）：**

```
jpov-v1.0.0-win64/
├── demos/
│   └── water/                # 一场景一 demo，目录自包含
│       ├── jpov_water.exe
│       ├── assets/
│       ├── main.cc
│       ├── README.md
│       └── screenshot.png
├── tools/
│   └── clothing_tool/        # 单 exe + fonts/
├── docs/
│   ├── jpov_reference.html   # 用户手册（单文件，双击即开）
│   └── THIRD_PARTY_LICENSES.md
├── VERSION
└── SHA256SUMS
```

Release 附件清单：`jpov-vX.Y.Z-win64.zip` / `jpov-vX.Y.Z-linux-x64.tar.gz` / `jpov-vX.Y.Z-src.tar.gz` / `SHA256SUMS` / `jpov_reference.html`（手册单独一份，方便只想要文档的人）。

**依赖策略（沿用现状，写进文档）**：**Windows 产物全静态** ⇒ Windows dist 里不会出现任何第三方 dll，只有系统自带的 `opengl32.dll` / `msvcrt.dll`。这是「双击就能跑」的根本原因，也是 1.0 不该把 Windows 改成动态链接的理由。Ubuntu 库形态另见 T1-附录。

**体积问题**：149 MB 全量资产**不进 dist**。按 §8.5 每个 demo 自带最小 `assets/`；确实需要额外模型时，另发 `assets-full.zip` 可选下载。理由：150 MB 的 zip 在微信/邮件里传不动，而大部分场景用不到全部模型。

---

### T3 · 跨平台与 ABI（最硬的一题）

**你的问题**：「JPOV 是个 Linux 环境的库，它是否可以被某个 Windows 工程使用并编译出双平台可运行的产物？」

**答案分三层，必须分开说，否则一定会踩坑：**

1. **源码级复用：可以，而且已经很顺。** 同一个仓库在同一台 Linux 机器上编出 Linux ELF 和 Windows PE，两边行为一致。这是 JPOV 现在最强的地方。
2. **Windows 工程 link 我们的 Windows 产物：取决于编译器。**
   - 用 **MinGW** 的工程 → 可以（同一套 GCC ABI）。
   - 用 **MSVC** 的工程 → **不行**，链接期就失败。原因：C++ ABI 不兼容 —— 名字修饰（name mangling）、异常/RTTI 实现、`std::string`/`std::vector` 内存布局、`new`/`delete` 归属全都不一样。不是"可能出问题"，是**符号名根本对不上**。
3. **Linux 工程 link 我们的 Linux 产物：可以，但要同编译器同 libstdc++ 大版本**（跨版本 `std::string` 的 ABI 有历史坑）。全静态链接能规避大半。

**如果想"任意工程都能用"，唯一稳定解是 C ABI 门面**：`extern "C"` 导出 + opaque handle + POD 结构体（对标 Vulkan / SDL 的做法）。代价：要重新设计一整套跨边界 API，且跨边界**不能传 STL 容器、不能共享所有权**，等于在现有 C++ 接口外再造一层。

**推荐：1.0 明说不承诺 MSVC / 不承诺二进制兼容，只承诺「同编译器、源码级」；C ABI 门面列 2.0 候选。**

理由：C ABI 门面的工作量约等于重写接口层，而现在的消费者（agent、自己的 viewer）都在同一个仓库里用源码编译，收益为零。但**文档必须写清楚**，否则这就是未来最大的技术债 —— 有人拿 `.dll` 塞进 MSVC 工程，折腾两天，最后骂 JPOV 不好用。

> 附带结论：**1.0 不发 Windows `.dll`**；Ubuntu-only 的 `libjpov.so.1` 按 T1-附录 / T4 发（只承诺 L1 源码级，同编译器、同 STL 大版本）。两者别混：不发 `.dll` 是因为 MSVC/MinGW ABI 矩阵维护不了，不是因为不做库。

---

### T4 · 版本与兼容契约

**先澄清「冻结」是什么**：它不是「每个大版本存一份头文件快照」，而是**一个承诺 + 一组规则**。分为三层：

| 层级 | 承诺 | 用户升级时要做 | 我们付出的代价 |
|---|---|---|---|
| **L0 不冻结** | 没有 | 每次都可能改代码 | 0，但“库”就没意义 |
| **L1 源码级（API）** | 1.x 内 `#include` 照旧能编过；只增不删 | **重新编译** | 低：头文件可以随便加新东西 |
| **L2 二进制级（ABI）** | 1.x 内**不用重编**，直接换 `.so` | 什么都不用做 | 高：已有 struct 一个字节都不能动 |

**关键洞察：一旦发 `.so`，用户默认就期待 L2。** 拿动态库的心理契约就是「换库不用重编」；只做 L1 的话，每次升级都要重编，那不如直接发源码。而且——**soname 本身就是 L2 的物理表示**：`libjpov.so.1` 里的 `1` 就是「major 1 的 ABI」。所以你说「每个大版本号一个固定配置」，**直觉完全正确**，只是它叫 ABI 而不是「头文件配置」。

**但 1.0 应该只承诺 L1，不承诺 L2。理由（2026-12-03 推论）**：

> License 定为「只有 Danis 能用」⇒ 消费者只有你自己 ⇒ 库和程序始终**一起重编** ⇒ 根本不需要「换 `.so` 不重编」这个能力。

L1 下，`render_command.h` 加字段是**完全安全**的（重编就好）—— N1 那个「3174 行冻结」的难题**直接消失**。代价只是手册里必须写一句：**升级 JPOV 必须重新编译你的程序**。

> 注意：`libjpov.so.1` 的 soname 是打包惯例，**不等于** L2 承诺。`INSTALL-library.md` 首屏必须写「升级必须重编」，否则用户会按动态库惯例理解成「换 `.so` 不用重编」。
> **2026-12-04 Danis 定：按此执行（发 `.so.1` + 首屏警告），不改发 `.a`。**

**1.x 内的规则（L1 语义）：**

| 允许 | 不允许 |
|---|---|
| 新增函数 / 类 / struct | 删或改已有函数签名 |
| 枚举末尾追加新值 | 改已有 struct 的字段顺序 / 类型 / 语义 |
| 任意加字段（因为要重编） | 改枚举已有值的含义 |
| 改实现、加 pass、改渲染结果 | 改已有类的继承关系 / 虚函数表 |

**将来真要发给第三方时，再升到 L2**（那时才需要 struct 版本化 / `SetOption` 拆旋钮，即 N1 的两个方案）。

- **版本号单点化**：`include/jpov/version.h` 里 `JPOV_VERSION_MAJOR/MINOR/PATCH` 宏 + 运行时 `jpov::VersionString()`。`VERSION` 文件和 git tag 必须一致（由 `release.sh` 校验）。
- **语义化版本**，但 1.0 只冻结**最小面**：

| 稳定面（1.x 只增不删） | 其余 |
|---|---|
| `jpov.h`（umbrella） | 所有 `src/` 下的东西：**明确 private** |
| `interface/render_command.h` | `interface/*` 其余头文件：**experimental**（可随时改） |
| `interface/input_snapshot.h` | `tools/` 下的工具 |
| `interface/window_info.h` | |

- **experimental 的表示法**：头文件首行写 `// EXPERIMENTAL — 1.x 内可能破坏性变更`，并在手册的 API 表里用一列标注。不搞命名空间隔离（成本高、收益低）。
- **废弃策略**：先标 `[[deprecated("use X")]]` 至少一个 minor 版本，下个 major 删。
- **已知债务**：`DESIGN.md` 自己写明「早期 API 描述与代码不一致，以代码为准」⇒ 契约的唯一出处必须是新建的 `docs/reference/api.md`，`DESIGN.md` 降级为历史设计文档。

---

### T5 · 质量门（含你说的「更大规模集成测试」）

现在有 169 个 test target + 一批 gold 图。发版需要在这之上加，**但不要加错方向**：

| 门 | 内容 | 现状 | 缺口 |
|----|------|------|------|
| G1 编译 | Linux 全量 + Windows 交叉全量 | ✅ | 无 |
| G2 单测 | 169 targets | ✅ | 无 |
| G3 黄金图 | 现有 gold 全过 | ✅ | 无 |
| G4 **场景矩阵 e2e** | 所有 `--capture-*` 跑一遍，产出 gallery + diff | ❌ | **新增** |
| G5 **跨平台一致性** | Linux 产物 vs Windows 产物 同场景对比 | ❌ | **新增** |
| G6 **干净机 smoke** | 无开发环境的 Windows 上双击能开、能截 | ❌ | **新增（人工）** |
| G7 soak / 泄漏 | 30 min 不崩、内存不涨；ASAN 跑一轮 | ❌ | **新增（可只记录不断言）** |

**两个关键判断，避免 G5 变成假门禁：**

1. **跨平台不能比 gold 像素。** Linux 侧跑的是 llvmpipe（软件 Mesa），Windows 侧是真 GPU，光照/浮点/纹理过滤必然有差。G5 只能做**结构性 smoke**：同一场景出图成功 + 关键区域颜色均值差在阈值内 + 分辨率/Alpha 通道一致。**别承诺跨平台像素级一致，那是做不到的。**
2. **gold 只在"同平台同工具链"内有效。** 现有 gold 是 Linux/llvmpipe 基线，Windows 跑同一批 test 必须允许 diff（或者 Windows 侧不跑 gold，只跑 smoke）—— 这条要写进文档，否则 CI 一开 Windows 就红。

G4 的场景矩阵：把所有发布的可执行体的 capture 开关列成一张表（`--capture-*` × 场景号 × 输出张数），release 前全跑，输出 `gallery/index.html`（缩略图墙）+ `report.json`（每张的路径/尺寸/哈希）。**这张表本身就是手册的一部分**，一举两得。

---

### T6 · Demo 怎么给用户（把 25 个 viewer 包装成"产品"）

> ⚠️ **2026-12-04 讨论后推翻「launcher」方案**：改为**一个 demo 一个 exe、一个场景一个文件夹**，不做启动器。
> 新方案见 §8.5；本节保留为历史讨论。

**先说不要做的**：不要合并二进制。25 个可执行体的代码路径差异很大（各自的 App 类、各自 main），合并成一个多模式 exe 是重构级工作量 + 回归风险，收益只是"少几个文件"。

**推荐：一个 native launcher + 分层目录。**

- `jpov.exe` = 启动器：一个窗口列出场景卡片（名称 / 一句话 / 缩略图），点一下 `CreateProcess` / `fork+exec` 启动 `bin/` 下对应 exe。JPOV 自己有 `ui.h` + 字体渲染，做一个列表页约 200 行，无新依赖。
- **反面教材：用 HTML 索引页启动 exe。** 浏览器对 `file://` 指向可执行文件会拦截/弹下载提示，Edge/Chrome 行为不一致，体验不可控。HTML 只用来**看文档和截图**，不用来启动程序。
- **分层**（解决"淹没感"）：
  - `Core`：`jpov_demo`（最小 render command 示例）、`jpov_skylight_viewer`（综合验收）、`jpov_model_viewer`（模型查看）
  - `Lab`：其余 10 个（fog / particle / strip / soft_mesh / sp_ui / polyline / text / pick_highlight / fbx …），在 launcher 里折叠到第二个页签
- 手册 = `docs/reference/*.md`（源）+ `jpov_reference.html`（单文件产物，pandoc `--embed-resources`），随 dist 发；launcher 里放一个「打开手册」按钮（`ShellExecute` / `xdg-open`）。

---

### T7 · 发版流程自动化

一个脚本 `tools/jpov/release.sh <version>`，把"人肉记忆"变成"机器检查"：

```
 1. 前置校验     git 干净 / 在 main / tag 不存在 / version 一致
 2. 构建        bazel build //tools/jpov/...            (Linux)
                bazel build //tools/jpov/... --config=windows
 3. 测试        bazel test  tests(//tools/jpov/...)      (169 targets)
                gold 全过
 4. 场景矩阵    跑 G4 表 → gallery/ + report.json
 5. 打包        收集 exe/assets/docs → dist/
 6. 自检        解压到干净目录，校验无绝对路径依赖、手册可开、exe 能 --version
 7. 校验和      SHA256SUMS
 8. 建 draft    git tag -a v<version>（本地）+ 创建 draft GitHub Release + 上传附件
 9. 人工闸门    Danis 点 Publish；发布后再 push tag（或由 GitHub 在 publish 时建 tag）
```

第 9 步必须人工 —— 和 PR merge 一样，发布权在 Danis 手上。

---

### T1-附录 · 「库型（Ubuntu-only）」可行性核查（2026-12-03 实测）

| 检查项 | 结论 | 证据 |
|--------|------|------|
| 静态依赖能否进 `.so` | ✅ 可以 | 用 `glog-static/lib/linux-x86_64/libglog.a` 现场链了个 `libprobe.so`，`g++ -fPIC -shared` 通过；`objdump -r` 无非 PIC 重定位（`R_X86_64_32/32S` 计数 0） |
| 公共头是否封闭 | ❌ **最大的一笔债** | `jpov.h` include `src/renderer.h`、`src/gltf_loader.h`、`<GLFW/glfw3.h>`；`render_command.h`（3174 行）include `<glog/logging.h>` |
| include 路径 | ❌ 绑定仓库布局 | 全部是 `#include "tools/jpov/..."`，必须改成 `jpov/...` |
| API 面大小 | ⚠️ 3 个稳定头合计 **4035 行** | `render_command.h` 单文件 3174 行，且含大量默认参数表 |

**「Ubuntu-only」必须细化成一个可判定的平台契约**，否则等于没锁：

```
平台契约 v1
  OS      : Ubuntu 22.04（决定 glibc 下限，GLIBC_2.35）
  编译器  : GCC 11.x
  ABI     : libstdc++ CXX11 ABI（_GLIBCXX_USE_CXX11_ABI=1）
  参考环境: docker/release-ubuntu22.04.Dockerfile —— 产物只能从它里面出
  承诺    : 不承诺跨 Ubuntu 大版本、不承诺 MSVC、不承诺 Clang
```

**ABI 面的一个真风险（必须现在决定）**：`render_command.h` 是个 3174 行、字段持续增长的巨型配置结构。**往 struct 里加字段对二进制 ABI 是破坏性的**（偏移变化）。如果整份冻结，1.x 期间配置项就加不动了——而 JPOV 恰恰是配置项天天长。

两个出路（择一）：

1. **结构体版本化**（Vulkan 的 `sType/pNext` 风格）：每个 struct 首字段 `uint32_t struct_size`，新增字段只追加在尾部，读者按 size 判断存在性。改动小、兼容好，但要给所有公开 struct 加首字段。
2. **把高频旋钮移出 ABI**：`jpov::SetOption(key, value)` / `GetOption` 字符串接口承载「滑条类」参数，结构体只保留几何/拓扑这类稳定数据。**我更推荐这条**——那 3174 行里绝大部分是默认参数表和调参项，本来就不该是 ABI。

---

### T8 · 环境契约：CI 不等于环境规格

**现状一句话：构建与 gold 只需要「镜像 + 本仓库」，但「镜像」没有规格化 —— 它在 CI 里是一串 apt 包，在开发机上是另一套手工环境，两者已经不一样了。**

已有 `tools/jpov/docs/jpov_environment.md`（194 行，2026-11-05），把依赖分成四层：

| 层 | 内容 | 可复现性 |
|---|---|---|
| **镜像** | gcc 13.3 / MinGW 13.2 / **Mesa 25.2.8（llvmpipe，出 gold）** / ffmpeg / ImageMagick / Blender / 字体包 | ❌ 靠人装，无 Dockerfile |
| **仓库** | third_party 全部（glog/glfw/protobuf/opencv/curl/ufbx/stb/tinygltf/distdir）+ fonts + assets | ✅ 断网可构建（CI 有 `verify.py` 把关） |
| **venv** | mediapipe 1.2 + opencv 5 + numpy 2.5（与系统 numpy 1.26 **不能共存**） | ⚠️ 按需，版本写在 requirements.txt |
| **Docker** | mantaflow 0.13 + Blender + pyopenvdb（体纹理重烘） | ✅ `genVolume/env/Dockerfile` |

**CI 实际覆盖的范围（`ci.yml` 三个 job）：**

| job | 装的包 | 干什么 |
|---|---|---|
| test | GL 头 6 个 + xvfb | Linux 全量 build + test |
| windows-build | `g++-mingw-w64-x86-64` | 交叉编 10 个 .exe |
| genvolume | `python3-numpy python3-openvdb python3-pil` | 两个 Python 工具的单测 |

**未被 CI 覆盖的（差集）**：ffmpeg、ImageMagick、SciPy、Blender、mantaflow、mediapipe venv、字体包、**Mesa 版本**、30 MB 姿态模型。

**两个真隐患：**

1. **gold 图对 Mesa 版本敏感，但 CI 用的是 runner 自带的 Mesa（未钉死）。** runner 某天升级 → gold 集体飘红，而本地镜像（25.2.8）与 CI 不一致时会出现「本地绿、CI 红」。这条目前是静默的。
2. **「CI 绿」目前只证明「能构建」，不证明「你的镜像能跑」** —— 两者之间没有共同的事实来源。

**结论（2026-12-03 定，2026-12-04 补第三类受众）**：环境文档**按受众拆三份，B 不写**。

> Danis：改 JPOV 只能在维护者那个 Docker 里做 —— 「没有这个 docker 和里面的 agent 几乎维护不了它」。
> 所以维护者环境（原 §1 镜像表）**不进用户文档**，`jpov_environment.md` 保留并标注「维护者文档」。

**交付物清单（已确认）**：

```
tools/jpov/docs/
  INSTALL-library.md     ← A 库使用者：一屏
  INSTALL-demos.md       ← D demo 使用者：**只有运行时要求**（2026-12-04 补）
  INSTALL-tools.md       ← C 工具使用者：工具 × 依赖 表
  jpov_environment.md    ← B 维护者：标题加「维护者文档，非用户文档」

dist/
  jpov.pc                ← 生成物：pkg-config，A 的机器可读版（行业通行证）
  sbom.spdx.json         ← 生成物：第三方清单 + 许可（SPDX 标准）
```

#### 2026-12-07 落地：布局 B + 单文件静态库（Danis 拍板 B）

发布包按 **布局 B** 铺公共头 —— **保留 `interface/` 层级**，不拍平：

```
jpov-<version>-<platform>-x86_64/
  include/jpov/jpov.h
  include/jpov/interface/*.h        ← 25 个头的闭包（含 ui.h；2026-12-08 补 animation_clip/animation_sampler/skeleton_retarget），include 已改写为 "jpov/interface/..."
  lib/libjpov.a                     ← 合并后的单文件静态库（Linux ELF / Windows COFF）
  lib/pkgconfig/jpov.pc
  lib/cmake/jpov/jpovConfig.cmake
  VERSION  README.md
```

三个产物（2026-12-07 实测通过）：

| 路径 | 作用 |
|---|---|
| `tools/jpov/package/export_dist.sh` | 构建 Linux + Windows，铺头、合并静态库、写 pc/cmake、出 tar.gz/zip |
| `tools/jpov/package/make_static_archive.py` | 按 cc_binary 的真实链接参数抽取全部 `.o` + 第三方 `.a`，成员重命名去重后合并 |
| `tools/jpov/test/jpov_integration_test/` | **纯 g++ / MinGW** 的消费者验收（简版天光查看器 + `build_and_run.sh`） |

实测：Linux `libjpov.a` 181.2 MiB / 175 members，Windows 129.6 MiB / 176 members；
两平台都用 dist 编出可执行体，Linux `xvfb-run` 出 1280×720 PNG（53,574 bytes），
Windows 产物只依赖系统 DLL（无 libstdc++/libgcc/libjpov.dll）。干净目录解包后重编结果相同。

⚠️ **Bazel 输出基座必须隔离**：`--config=windows` 不会换输出目录，同一个 `bazel-bin`
里的 COFF 会覆盖 ELF，而 Bazel 只按 action 缓存判「最新」。`export_dist.sh` 的 Windows
侧固定 `--output_base=/tmp/bazel_win_jpov`，并在合并后检查归档成员 magic
（Linux `7f454c46` / COFF `6486`）——不匹配直接失败。


为什么用 `INSTALL-*` 而不是 `requirements-*`：**`requirements.txt` 在 Python 圈专指 pip 依赖，名字一撞就歧义**；`INSTALL` 是老牌约定，语义就是「用之前先读我」。

**A（库使用者）的准确条文**：

```
OpenGL 3.3 core 或更高，且 GL_MAX_TEXTURE_IMAGE_UNITS ≥ 18
  · 全部 84 个 shader 都是 #version 330 core（GL 3.3 硬地板）
  · 纹理槽用到了 17 号，而 GL 3.3 规范只保证 16 个 ⇒ 实际额外要求 ≥ 18
  · 桌面驱动 / Mesa llvmpipe 均给 32，现实中默认满足
X11 六个库：x11 xrandr xinerama xcursor xi xrender（GLFW 只编了 X11/GLX，无 Wayland/EGL）
libstdc++（GCC 11 ABI）/ glibc ≥ 2.35
一个字体目录（若用 DrawText）
= apt 一行：libgl1 libx11-6 libxrandr2 libxinerama1 libxcursor1 libxi6 libxrender1 fonts-noto-cjk
```

**两个必须写进文档的坑**：

1. **必须有 X11 显示** —— `glfw-static/BUILD` 的 linkopts 只有 X11/GLX，没有 Wayland 也没有 EGL/OSMesa。无头服务器必须 `xvfb-run` 包一层。
2. **DrawText 需要字体文件真实存在** —— 在不含 `fonts/` 的目录启动会 `CHECK` abort。

**顺带发现（P1b 顺手修）**：`jpov.cc` 没有显式设 context 版本提示（只设了 `GLFW_VISIBLE`），等于靠驱动默认给最高兼容 context；建议补 `glfwWindowHint(3,3 core)` 把隐含假设显式化。

**还剩两件事（后置）**：

| 步 | 动作 | 何时 |
|---|---|---|
| ② | **`jpov --env-check`**：打印 GL vendor/version、`MAX_TEXTURE_IMAGE_UNITS`、DISPLAY、字体数、缺失项 → 非 0 退出 | 1.0 内（小） |
| ③ | **CI 改为跑 `docker/release-ubuntu22.04.Dockerfile`**（`container:` 字段） | 1.0 后 |

没有第三方 .so、没有 Python、没有 ffmpeg —— 这些都在 `.so` 和 exe 里了。**这个「短」是刻意设计出来的，应该守住。**

---

## 3. 1.0 范围提案

**做：**

- [x] 单文件手册 `jpov_reference.html` + Markdown 源（三层地图：L0 一页纸 / L1 每子系统一页 / L2 链到 design doc）
- [x] 标准 demo 模板 + 首批 3 个 demo（water / ui / particles，一场景一 demo，无启动器）
- [x] `release.sh` 全流程 + `VERSION` + `SHA256SUMS`
- [x] G4 场景矩阵 + gallery
- [x] G6 干净机 smoke（一次人工验收，记录在 `docs/release/1.0.0-smoke.md`）
- [x] 版本宏 + `jpov::VersionString()`
- [x] `THIRD_PARTY_LICENSES.md`
- [x] **库型（Ubuntu-only）**：`libjpov.so.1` + `include/jpov/` + `jpov.pc` + `jpovConfig.cmake` + `demos/` 首批三个样例（含源码/README/截图）
- [x] **公共头封闭化**（T1-附录）——这是库形态的前置条件，也是 agent 上下文收益的来源
- [x] `examples/consumer_smoke`：**不经过 Bazel**，用干净 Ubuntu 容器 + 纯 `g++` 编一个调用 JPOV 的 30 行程序并截图
- [x] **`INSTALL-library.md` + `INSTALL-demos.md` + `INSTALL-tools.md`** + `jpov --env-check`（T8）

**不做（见 §6）：** 跨平台库二进制（只发 Ubuntu-only）、C ABI、MSVC、包管理器、跨平台像素级一致、多语言绑定。

---

## 4. 发版必要条件（Definition of Release-Ready）

> 全部满足才算「可以发」。每条都可判定，不可判定的一律降级为"记录"。

- **R1** `VERSION` / `version.h` / git tag 三者一致（脚本校验）
- **R2** Linux 全量构建通过
- **R3** Windows 交叉全量构建通过
- **R4** 169 个 test target 全绿
- **R5** 现有 gold 全过（同平台基线）
- **R6** G4 场景矩阵全过，`gallery/` + `report.json` 产出
- **R7** G5 跨平台结构一致性通过（阈值见 §2-T5）
- **R8** G6 干净机 smoke 通过（人工签字，附截图）
- **R9** dist 自检：解压即用、手册可开、任一发布的可执行体 `--version` 正确
- **R10** 手册与代码一致性：`include/jpov/*.h` 清单与 `docs/reference/api.md` 的表格 diff 为空
- **R11** `SHA256SUMS` 与全部附件对应
- **R12** **consumer smoke 通过**：干净 Ubuntu 容器里，不用 Bazel、纯 `g++/CMake`，`#include <jpov/jpov.h>` 编出程序并成功截一张图
- **R13** 发布由 Danis 点「发」（同 PR merge 规则）
- **R14** `INSTALL-library.md` / `INSTALL-demos.md` / `INSTALL-tools.md` 就位，且 `jpov --env-check` 输出与 `INSTALL-library.md` 清单一致

---

## 5. 执行清单（拍板后按序，粗估）

| 阶段 | 事项 | 产出 | 粗估 |
|------|------|------|------|
| P0 | 拍板 §7 的 16 个问题 | 本文档更新为「定稿」 | 1 轮对话 |
| P1 | 手册骨架（`docs/reference/` + pandoc 构建） | `jpov_reference.html` | 1 PR |
| **P1b** | **公共头封闭化 + 库打包**（`include/jpov/` 自洽、去 glog/GLFW/src 泄漏、`cc_shared_library` + `jpov.pc` + `jpovConfig.cmake` + `examples/`） | `libjpov.so.1` 可被 `g++` 直接链接 | **2~3 PR（最大单项）** |
| P2 | 版本号单点化 + `--version` + `-h` 统一 | 版本可查询 | 1 PR（小） |
| **P2b** | **`INSTALL-library.md` + `INSTALL-demos.md` + `INSTALL-tools.md` + `jpov --env-check`**（T8） | 用户能自诊断环境 | 1 PR（小） |
| P3 | `release.sh` + dist 打包 + 自检 | 能产出 zip | 1 PR |
| P4 | G4 场景矩阵 + gallery | 矩阵表 + 出图脚本 | 1 PR |
| P5 | **标准 demo 模板 + 首批 3 个 demo**（water / ui / particles） | 可独立运行、可截图、带 README/源码 | 1 PR |
| P6 | G6 干净机验收 + R 清单逐条勾 | `docs/release/1.0.0.md` | 人工 |

顺序理由：**P1 先做**，因为手册会逼迫我们把 CLI/API 口径定下来；**P1b 是最大单项**，它同时决定「库能不能用」和「agent 能不能只读头文件」两件事，建议手册骨架验收后立刻开。

---

## 6. 明确不做（防 scope creep）

| 不做 | 理由 |
|------|------|
| `.dll` / Windows 二进制库 | 需要 C ABI 门面，工作量 ≥ 重写接口层（T3） |
| MSVC / Clang 支持 | 同上；Clang 的 libstdc++ ABI 虽兼容，但没人验证就不承诺 |
| 跨 Ubuntu 大版本兼容 | 平台契约只锁一个点，扩大矩阵 = 维护成本指数上升 |
| vcpkg / conan / apt 包 | 1.0 用户只有一个，收益为零 |
| 合并 25 个可执行体为单二进制 | 重构风险 >> 收益 |
| 跨平台像素级 gold 一致 | 物理上做不到（llvmpipe vs 真 GPU） |
| 符号版本（symbol versioning） | 只在动态库场景有意义，我们不发动态库 |
| install 到系统路径（`/usr/local`） | 引入环境污染，与"绿色解压即用"冲突 |
| Python / Rust 绑定 | 没有消费者 |

---

## 7. 待拍板的问题（每条附我的默认答案，回「按默认」即可）

| # | 问题 | 我的默认 |
|---|------|---------|
| Q1 | 1.0 定位是「应用型」还是「库型」？ | **A + D**：应用型照发 + 库型（Ubuntu-only）。`C 源码型` 撤销（救不了 Windows 开发者） |
| Q2 | 发布标识用 tag 还是长期 `release/1.x` 分支？ | 只打 tag；hotfix 走 PR 回 main |
| Q3 | dist 里带不带全部 assets（149 MB）？ | **不带全量**：每个 demo 自带最小 `assets/`；额外模型另发 `assets-full` 可选 |
| Q4 | G4 场景矩阵跑多少？时间预算？ | 所有发布的可执行体全跑，目标 < 30 min；超时再砍 Lab |
| Q5 | G5 跨平台门禁强度？ | 结构性 smoke（出图 + 区域均值），不比像素 |
| Q6 | demo 门面用 native launcher 还是目录 + README？ | **一个 demo 一个 exe**，不做 launcher；见 §8.5 |
| Q7 | Windows 上跑不跑 gold test？ | 不跑 gold，只跑 smoke（gold 是 Linux 基线） |
| Q8 | 手册要不要内嵌进 launcher（F1 打开）？ | 不做 launcher；每个 demo 自己用 F1/`--help` 打开手册，dist 根目录也放一份 |
| Q9 | 1.0 冻结哪几个头？ | 4 个（见 T4 表），其余标 experimental |
| Q10 | 环境契约做到哪一步？ | ①`INSTALL-library.md` + `INSTALL-demos.md` + `INSTALL-tools.md` + ②`--env-check` 进 1.0；③CI 跑 Dockerfile 放 1.0 后（已定） |
| Q11 | 兼容层级承诺到哪一级？ | **L1（源码级）**；1.0 发 `libjpov.so.1`，但 `INSTALL-library.md` 首屏必须写「升级必须重编」；L2（ABI）等真要发给第三方时再谈 |
| Q12 | 许可证选型？ | **专有 / All rights reserved**（只有 Danis 可用）；第三方 notice 单独保留（已定） |
| Q13 | hotfix 用回滚还是新版本？ | **不回滚**：hotfix = 新 PATCH 版本，已发布产物永不覆盖 |
| Q14 | stable 的判定标准？ | **Danis 人工判断**，不设固定天数；标记 `stable` 但不重新构建 |
| Q15 | 发版周期？ | **不定日期**，按变更发；不承诺 SLA |
| Q16 | 事故能力做到哪一步？ | 1.0 **不做报告包**；F3/F4 只保留键位；先用原始办法（猜想 → 构造场景 → 复现/known issue）。internal state dump 是后续方向，目标是给 JPOV 开发侧复现 |

---

## 8. 话题批次（2026-12-03 18:11 更新）

### 8.1 第一批 · 已收敛

| 编号 | 结论 |
|---|---|
| T1 | **A 应用型 + D 库型（Ubuntu-only）**；撤销 C 源码型（救不了 Windows 开发者） |
| T3 | 不发 `.dll`/`.so` 给 MSVC 工程；C ABI 门面列 2.0；平台契约只锁 Ubuntu 22.04 + GCC 11 + CXX11 ABI |
| T4 | **只承诺 L1（源码级 / API）**，不承诺 L2（ABI）；`soname` 仍用 `.1`，手册写明「升级必须重编」 |
| T8 | **库 / demo / tool 三份 `INSTALL-*` + `jpov.pc` + `sbom.spdx.json`**；B（维护者环境）留在 Docker，不写给用户 |
| N2 | **专有（Proprietary）**：`LICENSE` 写「All rights reserved / 仅授权使用」；**第三方 notice 仍必须随二进制发**（两件事） |
| N1 | **因 T4 降为 L1 而自动降级**：1.0 不需要 struct 版本化 / `SetOption`；只剩头文件封闭化（P1b） |

### 8.2 第二批 · 已定方向（细节待拍板，按对 1.0 的影响排序）

| # | 话题 | 为什么必须现在谈 | 需要产出 |
|---|---|---|---|
| **N3** | **发版验收流程** | 已重定义为「自动门 + 人工验收包」（见 8.3） | `--selfcheck` + testkit 打包脚本 + 机器矩阵 |
| **N4** | **Demo 门面与 examples** | 已定方向：**一场景一 demo、一 demo 一 example、不做 launcher**（见 §8.5，待拍板细节） | 三个标准 demo 模板 + 目录布局 |
| **N5** | **发布流程与事故处理** | 已定方向：**不回滚（hotfix = 新 patch）、stable 人工标记、GitHub Releases + 备份、事故先按原始办法（F4 键位保留）**（见 §8.6，细节待拍板） | `release.sh`；internal state dump 列后续方向 |

### 8.2.1 许可证的现实补充（N2 定稿细节）

- 当前 `james20260418/ai_infra` 是 **public repo**，且**仓库里没有 LICENSE 文件**。GitHub 对「无 LICENSE」的默认解释是「保留所有权利」（别人可以看、可以 fork，但不能用于自己的产品、不能再分发）。
- **这个默认靠不住**：它是隐式约定，别人不会去看。**必须显式加 `LICENSE`**，一句话就够：`Copyright (c) 2026 Danis. All rights reserved. 未经书面授权，不得使用、复制、修改或分发。`
- **但技术上是挡不住的**：public 仓库的源码始终可见。真要「只有你能用」，只能转 private（代价：CI 分钟数计入配额、外部协作者要加会员）。
- **两条边界别混**：我方 License（专有） vs 第三方 notice（BSD/zlib/Apache 要求**保留版权声明与免责声明**）。后者即使我们专有也**必须**随二进制散发，否则就是许可违约。
- Blender 是 GPL，**只能待在离线资产链**，不进运行时 —— 这条已写在 `jpov_environment.md`，发版时保持。

### 8.3 发版验收流程（N3 重定义，2026-12-03）

**结论**：N3 不是「三个数字」，而是**一套流程**，分两半 —— 自动门（机器跑，不占人）+ 人工验收包（Danis 跑，目标 ≤ 20 分钟/台）。

#### 8.3.1 自动门

| 门 | 跑在哪 | 判据 |
|---|---|---|
| G1 编译 | Linux 全量 + Windows 交叉 | 全过 |
| G2 单测（169 个 target） | 本地 / CI | 全绿 |
| G3 gold | 同平台基线 | 全绿；渲染变化允许，但**必须有人批准**（8.3.5） |
| G4 场景矩阵 | 发版机 | 出图成功 + 生成 `gallery/`；**人只看 gallery，不看窗口** |

G1~G4 合起来就是 **A 套件（`auto-release-test`）的机器部分**；B 套件见 §8.3.4.2。

#### 8.3.2 人工验收包 `jpov-1.0.0-testkit.zip`

```
demos/ + tools/              # 与 dist 同构，各自带自己的 assets/
auto-release-test.bat/.sh    # A：逐个跑 --selfcheck + 场景矩阵，写 results/auto/
input-release-test(.exe)     # B：提示式输入向导，写 results/input/
CHECKLIST.md                 # 一张表，逐项打勾
```

每个 demo / viewer 新增 `--selfcheck`：固定场景渲染 N 帧 → 写 `results/<name>.json`：

- GL vendor / version / renderer 字符串
- 窗口创建成功 / 字体加载个数
- 截图路径 + 尺寸 + 像素均值 + 哈希
- 退出码

**Danis 的动线**：解压 → 双击 `auto-release-test` → 等 3 分钟（**只看失败项**）→ 双击 `input-release-test` 跟着提示走完清单（约 2 分钟）→ 把 `results/` 发回来。

#### 8.3.3 人工真正不可替代的只有 3 件

1. **主观画质** —— “看起来对不对”只有人能判断（A1 只能保证“和基线一致”，不能保证“好看”）
2. **交互手感的主观部分** —— 顺滑、跟手、惯性。**映射正确性由 B 自动判定**，但“手感对不对”仍需人看
3. **真实驱动兼容性** —— 能不能开窗（§8.3.5 的机器矩阵就是为了这个）

其余（功能能不能跑、出图成不成、字体缺不缺）**全部脚本化**，不浪费人的时间。

#### 8.3.4 两个验收套件：A 自动化 / B 输入（2026-12-04 定名）

发版验收拆成两个可独立执行的套件。名字固定下来，后续文档、脚本、CI job、结果目录**一律只用这两个名字**：

| 套件 | 中文名 | 英文名（目录 / 可执行体 / CI job 统一用） | 谁跑 | 产出 |
|---|---|---|---|---|
| **A** | **自动化发版验收** | `auto-release-test` | 机器（CI / 发版机） | `results/auto/*.json` |
| **B** | **输入发版验收** | `input-release-test` | 人（跟着提示做动作） | `results/input/*.json` + 输入快照 |

名字只用这两个，不要再出现 `manual test` / `interaction test` / `e2e` 等同义词 —— 同义词一多，
「这次跑了什么」就说不清了。

##### 8.3.4.1 A · auto-release-test：渲染 + UI 两大块

A 只回答一个问题：**给定确定的 `InputSnapshot` 与场景，输出是否正确且稳定。** 完全无人值守。
Danis 的理解（UI + 渲染两大块）成立，落成下面两块：

| 块 | 验什么 | 手段 | 判据 |
|---|---|---|---|
| **A1 渲染** | pass 链、材质、光照、后处理、跨平台结构一致性 | gold 图 + G4 场景矩阵 + `--selfcheck` + G5 结构 smoke | gold 同平台全过；矩阵出图成功；跨平台区域均值在阈值内 |
| **A2 UI** | 布局、命中测试、弹层遮挡、**输入 → UI 逻辑**的映射 | 伪造 `InputSnapshot` + 逐帧 `RunOnce` 的回放测试（样板：`test/sp_ui/sp_ui_replay_test.cc`） | 断言**具体字段 / 几何**变化 + 每条都有负向验证 |

**A1 的输入必须包含 `demos/` 与 `tools/`**：每个 demo 至少出一张 `--capture` 截图
（**成功产出即可**；像素级对比只在同平台 gold 基线内做，不跨平台比）；
每个 tool 至少做一次 **launch smoke**（GUI 工具：启动 → 渲染一帧 → 正常退出；
批处理工具：启动 → 跑一个最小输入 → 正常退出）。tool 是闭源的，启动失败无法从源码发现，必须机器先撞一次。

**A2 的边界**：它验的是「snapshot 进来之后 UI 逻辑对不对」，**不验真实设备能否产生这个 snapshot** —— 后者是 B。
所以 A2 可以完全自动化，但它最容易写成假绿：只断言「命令数量变了」等于没测（任何输入都会让它变）。
必须断言具体值，例如：按住 Shift → `camera.move_speed` 1.0→2.0；拖拽 → `yaw` 单调且符号正确；
弹层打开时点穿 → 被盖住的按钮 `pressed` 必须仍为 false。每条断言都要**把映射改错时测试必须红**。

##### 8.3.4.2 B · input-release-test：提示式交互向导

B 只回答一个问题：**真实鼠标 / 键盘 / 滚轮 / DPI 经过 GLFW 是否映射成正确的 `InputSnapshot`。**
这正是 Linux 上永远对、到了 Windows 才露的盲区；机器无法模拟，所以做成一个**提示式向导 app**。

**形态**：单个可执行体 `input-release-test`，全屏窗口，一次只显示一步：

```
Step 3/N
请在窗口内按住鼠标左键，从左向右拖动 ≥ 200 px
[ 等待中… ]        Esc = 退出（标记未完成）
```

- 测试员按提示做动作；app 检测到**符合该步判据**的输入才进入下一步。
- 每步都有**可见反馈**（方块随拖动移动、滚动时数字变化）—— 让测试员确认「系统真的收到了」，而不是盲做。
- 全部步骤完成 → 写 `results/input/input-release-test-<platform>.json`：平台 / 驱动 / GL 版本、
  每步通过与否、耗时、关键 snapshot 摘要、完整输入序列（可直接作为 `--replay-input` 的 CI 用例）。

**只做正向检查（2026-12-04 Danis 定）**：

- 忽略与当前步骤无关的输入（误触、额外按键、鼠标乱晃）—— 不计失败、不扣分、不打断。
- 不做反向用例（例如「故意按错键必须报错」）：测试员是诚实操作者，不会盲猜按键混过去；
  精力应该花在正向路径的判据精度上，而不是防作弊。
- 但「忽略额外输入」**不等于「任何输入都算通过」**：每步判据必须是具体谓词 —— 方向符号 +
  最小位移 / 时长 + 起始状态（如必须先松开再按下），否则一次误触就可能假通过。
  这一点是向导能否替代人工判断的关键。

**判据举例**（每步都必须能机器判定，不能靠肉眼）：

| 步骤 | 提示 | 通过判据（`InputSnapshot` / 映射结果层） |
|---|---|---|
| 单击 | 单击左键一次 | 左键 down→up，位移 < 5 px，间隔 < 250 ms |
| 双击 | 快速双击左键 | 两次 click，间隔 100~250 ms，位移 < 5 px |
| 横向拖拽 | 左键从左拖到右 ≥ 200 px | 按住期间 `dx` 累计 > +200 px 且 `abs(dy) < 50 px` |
| 纵向拖拽 | 右键从上拖到下 ≥ 150 px | 按住期间 `dy` 累计 > +150 px 且 `abs(dx) < 50 px` |
| 滚轮 | 向上滚 3 格 | `scroll_y` 累计 > 0 且格数为 3（按平台约定符号） |
| 键盘 | 依次按 W A S D | 四个 key down/up 事件按序到达，键码与平台表一致 |
| 修饰键 | 按住 Shift 再拖拽 | Shift down 期间 `move_speed` 为基准的 2×（与 A2 同一断言口径） |
| DPI / 窗口 | 拖窗口边框改变大小 | 新 `window_size` 正确，鼠标坐标仍落在预期控件上 |

**失败与退出语义**：

- 单步 10 s 内未检测到 → 原地提示「未检测到，请重试」，**绝不自动跳过**（自动跳过 = 假绿）。
- 连续 3 次失败 → 该步标记 `fail`，继续下一步（保留失败证据，不阻断整个向导）。
- `Esc` 随时退出 → 结果文件标记 `incomplete`，缺的步骤写 `skipped`，**不能当成通过**。

**与「录 60 秒」的关系**：向导本身就是录放入口 —— 每步的 snapshot 序列直接落盘，
三台机器（M1/M2/M3）跑同一份步骤后**互 diff**：同一动作产生不同 snapshot = 平台映射 bug。
因此不再需要单独教测试员「随便录 60 秒」；把那 60 秒变成 12 个有判据的步骤。

**时序类交互**（snapshot 能模拟但容易漏）：双击 250 ms 窗口、长按、惯性。
`InputSnapshot` 设计上已处理（`time_ratio` + Click 计数），向导里测边界值即可：
249 ms vs 251 ms 必须结果不同。

**A / B 的分界线（一句话）**：A 验「给定 snapshot，程序做得对不对」；B 验「真实设备，能不能产出对的 snapshot」。
两条都过，才说明交互链路完整。

#### 8.3.5 机器矩阵（记录到 `docs/release/1.0.0-hw-matrix.md`）

| 机 | 配置 | 覆盖什么 |
|---|---|---|
| **M1** | Ubuntu 24.04 / llvmpipe / 无 GPU | 无显卡服务器、CI 等价环境 |
| **M2** | Windows 11 / NVIDIA 独显 | 主流桌面、高版本 GL |
| **M3** | Windows 11 / Intel 核显（或 WSL2） | 集显、混合显卡（Optimus） |

每台记录：OS 版本 / 驱动版本 / `--selfcheck` 结果目录。**下次发版沿用同一组机器**，差异才有可比性。

#### 8.3.6 gold 审批（硬规则）

- 现状：16 个 `*_gold_generator` 可执行体**直接覆写仓库里的图，零审批** ⇒ 任何人都能「改考卷」让测试变绿。
- 规则：**只有 Danis 能批准更新 gold**；任何改 gold 的 PR 必须附 **before/after 对照图 + 一句话说明为什么这次变化是对的**。
- 语义：「渲染结果变了」不是错误，「变了没人看过」才是错误。

### 8.4 可后置（1.0 不做，但要记着）

- **资产分发**：149 MB 怎么拆（每个 demo 最小 assets / `assets-full` 可选包）
- **文档防腐**：`--dump-args` 生成 CLI 表 + CI diff 校验（否则 `cli.md` 必腐朽）
- **支持渠道**：`SUPPORT.md` / issue 模板 —— 现在用户只有一个人，可省
- **性能基线**：是否承诺帧率/内存（建议不承诺，只记录）

---

### 8.5 N4 · Demo / Example 结构（2026-12-04 Danis 定方向，细节待拍板）

**目标**：1.0 发布时用一批标准 demo 替换现在大量 viewer；demo 同时是引擎开发者的单功能调试入口。

**先回答三个问题：**

| 问题 | 结论 |
|---|---|
| Tool 怎么发？ | 一个工具 = 一个可执行体；**能出 Windows 版就出，出不来的 Linux-only，不阻塞 1.0**；无安装器、无 launcher |
| Demo 怎么发？ | 一个场景 = 一个 demo = 一个 example = 一个文件夹；每个文件夹自包含 |
| 资源怎么配？ | 相对路径 + **exe 旁解析**；demo 只带自己用到的 assets；tool 的资源由用户 CLI 传入 |

#### 8.5.1 Tool：单 exe，资源是用户输入

- `jpov_clothing_tool` 已经是这个形态：一个 exe，`--cloth_path` 必填，缺参直接报错；
  只有字体随 exe（`fonts/`），由 `clothing_tool.sh` 拷到产物目录。
- **Tool 只发二进制，不发源码**（闭源）；它的环境要求单独写 `INSTALL-tools.md`，不沿用 demo 的运行时清单。
- **现状 & 决策（2026-12-04）**：`clothing/BUILD` 目前只有 Linux target（`target_compatible_with` 限 linux/x86_64），
  没有 `.exe` 目标。**Windows 版按难度决定**：容易就补，不容易就 Linux-only —— JPOV 用户本来就被强制在
  Linux 下开发，最不济在 Linux 里用工具即可。**这不是 1.0 的阻塞项**；真要补时单独验证对话框/字体/路径分隔符。
- 管理方式沿用 Python 工具的习惯：**解压即用，一个目录一个工具，不写注册表、不装系统路径**。

#### 8.5.2 Demo：一场景一 exe，废弃多场景 app

- 每个 demo 保留 skylight 的**相机操作 / 截图 / selfcheck** 能力，但**去掉场景切换器**；一个 demo 只讲一件事。
- **旋钮保留，但要做精致**：可调参数仍然给 UI 面板（不是只能改 CLI），统一样式 ——
  可折叠、半透明深色底板、固定宽度贴边，和 `clothing_tool` 的面板一致；次要面板默认收起。
  面板骨架抽成 header-only 的 `demo_kit.h`（只依赖公共 API），构建时随每个 demo 复制一份，
  demo 自己只声明参数，既统一观感又不引入共享运行时依赖。
- `jpov_skylight_viewer` 保留为**内部 lab（工地）**：多场景、多开关、用于开发调试，**不进 dist**。
- 一个 demo 自己的 `main.cc` 控制在 ~100~300 行（不含 `demo_kit`）；超过就说明它不是一个 example，而是两个。

#### 8.5.3 Demo 是范式：可复制调试，但 demo 本身不可妄动；Demo / Tool 双标准

**A. 调试工作流（2026-12-04 Danis 定）**

- demo 的第一身份是**样例**，第二身份才是调试工具。
- 引擎开发者调试新功能时，**复制** `demos/<name>/` 到 `scratch/<topic>/` 再改；
  **不要直接在 demo 上加临时 hack**。调试完把有价值的改动提炼回引擎，临时代码留在 `scratch/`（不入库）或 `lab/`（内部）。
- 合入 `demos/` 的每一行都按「用户会照着抄」的标准 review：布局、命名、注释、默认值、README、截图。
- 允许改 demo 的情况只有：公共 API 变了 / 功能行为变了 / 样例本身要展示新能力。
  改完必须同步 `screenshot.png` 与 `README.md`。

**B. Demo 与 Tool 是两套标准**

| 维度 | Demo | Tool |
|---|---|---|
| 源码 | **随 dist 发**（教学用） | **闭源**，只发二进制 |
| 受众 | 用户参考 + 引擎开发者临时调试 | 解决具体业务问题 |
| 环境文档 | `INSTALL-demos.md`：**只写运行时要求**（GL / 显示器 / 字体） | `INSTALL-tools.md`：逐工具列依赖 |
| 业务资产 | demo 自带 `assets/`，相对 exe | 由用户通过 CLI 传入；只有 `fonts/` 随 exe |
| 改动纪律 | 按样例标准 review，不可妄动 | 按工具功能正常迭代 |
| 验收 | `--capture` 必须出截图，进 A 套件 | 至少 launch smoke：启动 → 渲染一帧 → 正常退出 |

**共同底线（两条标准都满足）**：

- **绿色解压即用**：拷到任意硬盘路径都能跑，不需要安装、不写注册表/系统目录。
- **资产相对路径**：所有资源相对 exe 解析（`ResolveResourcePath`），不依赖启动时 cwd，不写死开发机绝对路径。

#### 8.5.4 目录布局

```
jpov-1.0.0/
├── tools/
│   └── clothing_tool/
│       ├── jpov_clothing_tool          # Linux
│       ├── jpov_clothing_tool.exe      # Windows（待补）
│       ├── fonts/
│       └── README.md
├── demos/
│   ├── water/
│   │   ├── jpov_water                 # Linux
│   │   ├── jpov_water.exe             # Windows
│   │   ├── assets/                    # 只含这个 demo 用到的文件
│   │   ├── assets.txt                 # 资源清单：构建时从 tools/jpov/assets/ 收集
│   │   ├── demo_kit.h                 # 面板/相机骨架（header-only，公共 API）
│   │   ├── main.cc
│   │   ├── CMakeLists.txt             # 外部工程编译示例（链接已安装的 jpov）
│   │   ├── README.md                  # 20 行：看什么、怎么跑、用了哪些 API
│   │   └── screenshot.png             # 预期效果（gold 截图）
│   └── ...
└── docs/jpov_reference.html
```

**每个 `demos/<name>/` 是一个可独立压缩、拷走就能跑的单元**：exe 和 `assets/` 同级，
源码与截图也在里面。`demo_kit.h` 每个 demo 带一份副本（~200 行），不依赖 `demos/` 下的其他目录。
用户不需要知道 dist 里还有别的 demo。

**源目录约定**：新 demo 一律放 `tools/jpov/release_demos/<name>/`（2026-12-07 定名；本文早先写的
`demos/` 是同一件事的旧叫法，以 `release_demos/` 为准）；现有的 `tools/jpov/demo/`
是旧 viewer 的“工地”，两者不混用 —— 否则「哪些代码是样例、哪些是内部调试」迟早分不清。

#### 8.5.5 资源解析规则（已有基础设施，直接沿用）

- `tools/common/utils.h` 已有 `GetExeDir()` + `ResolveResourcePath()`：
  查找顺序 = **exe 旁** → 原路径（cwd）→ bazel test 沙箱。
  所以 demo 里所有资源都写相对路径（如 `assets/models/...`），**不依赖启动时 cwd**，双击即可。
- **每个 demo 只带自己用到的 assets**，不做 149 MB 全量拷贝。构建时按 `assets.txt` 清单
  （仓库相对路径，一行一个）从 `tools/jpov/assets/` 取文件，保持原目录结构。
- 开发态可用 `--assets <repo>/tools/jpov/assets` 覆盖，避免每次改代码都重新收集；
  分发态默认用 exe 旁 `assets/`。
- **Tool 不打包业务资产**：模型/贴图由用户显式给路径；缺参直接报错，不猜默认值。
  唯一随 exe 的是 `fonts/`（字体是 UI 的硬依赖，不是业务资产）。
- 新增 demo 的资源路径**必须走 `ResolveResourcePath`**，禁止裸拼 `../assets/...` ——
  裸拼在 `bazel run` 下能过，拷到 Windows 就碎。

#### 8.5.6 Example = 源码 + 效果 + README（三合一）

每个 demo 文件夹同时承担三种用途：

| 用途 | 内容 | 验收 |
|---|---|---|
| 可运行 demo | exe + assets | 双击能开、`--capture` 能出图 |
| 教学 example | `main.cc` + `README.md` | 只 include 公共 API；读者能照着改 |
| 功能调试器 | 固定场景 + 面板旋钮 + CLI | **复制出去**调试；每个功能点有独立 demo，不用在 3000 行 app 里找 |

**硬规则：example 只能 include 公共头**（`<jpov/jpov.h>` + `interface/` + `include/jpov/`）。
一旦某个 demo 需要 `src/` 下的头，只有两种处理：① 把缺的能力补进公共 API；② 这个 demo 不属于 example，留在 lab。
这条规则让每个 demo 同时成为**消费者编译测试**：公共 API 不够用，demo 第一个编不过。

#### 8.5.7 旧 viewer 怎么处置（不同意"直接打包发"）

"好久不动的 viewer 直接当 demo 连源码发"有三个问题：

1. **它们不是 example，是历史快照**。多数直接 include `src/`（如 `soft_mesh_viewer`、`pick_highlight_viewer`、
   `skylight_viewer` 都 include `src/gltf_loader.h`），发出去等于把私有接口变成事实契约。
2. **发出去了就要维护**。用户会复制示例代码；每多一个 example，就多一份随 API 变更必须同步修改的代码。
3. **教学价值递减**。一个 1400 行的 `strip_viewer_app.h` 对读者是负担，不是帮助。

**处置规则**：

| 类别 | 处置 | 是否进 dist |
|---|---|---|
| 有独特教学价值、逻辑简单 | 重构成 `demos/<name>/`（只依赖公共 API） | ✅ |
| 功能仍在开发/多开关调试 | 留在 `lab/`（skylight、model editor 等） | ❌ |
| 已被取代、长期不动 | 删除（git 有历史）或移到 `legacy/` | ❌ |
| 工具型（clothing / gen3d / mocap） | 归 `tools/`，不算 example | ✅（作为 tool） |

**结论**：dist 里只放「我们愿意为它维护一个版本」的 example。宁可 8 个精品，不要 20 个腐坏的。

#### 8.5.8 迁移顺序（避免大爆炸）

1. **先立模板**：选 `water`、`ui`、`particles` 三个，按 §8.5.4 做成标准 demo
   （含 `assets.txt` + `README.md` + 截图 + `demo_kit` 折叠面板）。
2. **再接构建**：`release.sh` 按模板收集 exe/assets/源码 → `dist/demos/<name>/`，
   并跑每个 demo 的 `--capture` 与每个 tool 的 launch smoke。
3. **逐个迁移**：每迁一个，就从 `BUILD` 的"工地"清单里划掉一个；不做一次性重构。
4. **最后收 lab**：skylight 的多场景逐个拆成 demo；拆完仍保留一个精简版做开发调试。

**待定（1.0 前必须拍板）**：1.0 的 demo 清单（目标 6~8 个）尚未定；首批 3 个只是模板，不是全部。
发布前必须在 §8.5.8 列出最终清单，否则「替换大量 viewer」没有验收口径。
→ **2026-12-08 定稿：[`jpov_release_demo_design.md`](jpov_release_demo_design.md)**
（14 个 demo / 三批 / 场景设计 / llvmpipe 预算 / viewer 覆盖映射 / 教材化标准）。

**与 A/B 验收的接口**：

- 每个 demo 必须支持 `--capture`（至少一张 `screenshot.png`）与 `--selfcheck`，直接进 A 套件的 G4 场景矩阵；
  不接受"只能手点、不能出图"的 demo。
- 每个 tool 必须通过 **launch smoke**（启动 → 渲染一帧 → 正常退出）；tool 闭源，启动坏了用户只能看到黑屏，
  机器必须替用户先撞一次。

---

### 8.6 N5 · 发布流程与事故处理（2026-12-04 Danis 定方向，细节待拍板）

**结论先行：**

| 问题 | 结论 |
|---|---|
| hotfix 怎么处理？ | **不回滚**。修复 = 发一个新的 patch 版本；已发布产物永不覆盖、永不删除 |
| 什么时候算 stable？ | **Danis 人工判断**，不设固定观察天数；给同一版本打 `stable` 标记（**不重新构建**） |
| 发版周期？ | **不定日期**，按变更发；不承诺 SLA。开发周期不稳定，硬定周期只会制造空版本 |
| 产物放哪？ | **GitHub Releases** 是唯一对外入口；构建机 `output/releases/` + 备份盘各留一份 |
| 用户怎么安装？ | 下载某个 release，**锁定具体版本**；不跟 latest、不跟分支 |

#### 8.6.1 版本与通道

- 语义化版本 `vMAJOR.MINOR.PATCH`；hotfix 一律走 **PATCH**（`v1.0.1`），不移动 tag、不覆盖 release 附件。
- `latest` = GitHub 上最新的 release；`stable` = `docs/release/stable.json` 里记录的「人工判定可长期使用」的版本
  （字段：版本号 / 标记日期 / 依据 / 批准人）。
- **stable 只是标记，不是新产物**：同一份二进制不能既叫 latest 又叫 stable 还各存一份，否则校验和会对不上。
- `stable.json` 是**移动指针**（当前推荐版本），不是 tag 的一部分；查历史版本以 tag 为准。
- 旧 release 永久保留；GitHub 上可以隐藏但不能删除 —— 用户仓库可能锁着旧版本。

#### 8.6.2 `release.sh` 流程

| 步 | 动作 | 失败即停 |
|---|---|---|
| 1 | 前置校验：git 干净、在 main、tag 不存在、`VERSION` / `version.h` / 版本号一致 | ✅ |
| 2 | Linux 全量构建（**必须在 `docker/release-ubuntu22.04.Dockerfile` 内**：GCC 11 / glibc 2.35；维护者镜像的 gcc 13 只用于开发）+ Windows 交叉全量构建 | ✅ |
| 3 | 169 个 test target + gold（同平台基线）+ A 套件（demo 截图 / tool launch smoke） | ✅ |
| 4 | 打包 dist（见 8.6.3） | ✅ |
| 5 | 生成 `SHA256SUMS` 并自检（解压到干净目录、跑一次 `--version`） | ✅ |
| 6 | 创建 **draft** GitHub Release + 上传附件 | ✅ |
| 7 | 本地 `output/releases/vX.Y.Z/` 留一份；若设了 `$JPOV_BACKUP_DIR` 再 rsync 一份 | ✅ |
| 8 | **人工闸门**：Danis 点 Publish | — |

第 8 步和 PR merge 一样：**发布权在 Danis**。脚本只做到 draft，不自动 publish。

#### 8.6.3 产物清单与备份

每次 release 的附件固定为：

```
jpov-vX.Y.Z-win64.zip
jpov-vX.Y.Z-linux-x64.tar.gz
jpov-vX.Y.Z-src.tar.gz
jpov_reference.html
SHA256SUMS
```

- **GitHub Releases**：对外唯一入口，附件不可变。
- **构建机**：`output/releases/vX.Y.Z/` 保留同一份（含 `dist/` 与 `SHA256SUMS`）。
- `src.tar.gz` 的范围固定为：源码 + `third_party/` + 字体；**不含 `assets-full`**（demo assets 随 dist，额外模型单独下载）。
- Windows zip 只放**已通过 Windows 构建**的 tool；未通过的（如当前 clothing tool）不放进 Windows 包，release notes 明确标注「该 tool 仅 Linux 提供」。
- **备份盘**：`release.sh` 支持 `JPOV_BACKUP_DIR=<path>`，发布后 `rsync -a --delete-after` **该版本子目录**
  （`output/releases/vX.Y.Z/` → `$JPOV_BACKUP_DIR/vX.Y.Z/`），不要对整个备份根做 `--delete`；
  这个路径可以是外接盘/另一台机器，确保 GitHub 不可用时还有副本。
- 备份只增不删；删旧版本由 Danis 手动决定。

#### 8.6.4 用户怎么安装 JPOV

1. 从 GitHub Releases 下载对应平台的压缩包（或 `src.tar.gz`）。
2. 校验 `SHA256SUMS`。
3. 库用户：把 `include/jpov/` + `libjpov.so` 放到自己的依赖目录，用 `jpov.pc` / `jpovConfig.cmake` 接入。
4. **在用户仓库里锁定具体版本**（例如 `JPOV_VERSION=1.0.0`），不要写 `latest`、不要跟分支；
   升级 = 改版本号 + 重新编译（L1 源码级承诺，本来就要重编）。
5. demo/tool 用户：解压即用，不需要编译；资产相对 exe 解析（§8.5.5）。

#### 8.6.5 事故记录：先按原始办法，F4 只保留键位

**1.0 不建报告包/诊断工具。** 现阶段的事故处理就是原始办法：

1. 用户描述现象 + 提供截图；
2. JPOV 开发侧提出猜想；
3. 在 JPOV 里构造类似场景复现；
4. 复现不了 ⇒ 记 `known issue`，写清环境、现象、未复现原因，不假装修好了。

**F4 只保留键位**：`F3` = HUD，`F4` = 事故/导出键（与 `F3` 一样是引擎保留键，应用看不到）。
1.0 不实现导出逻辑，只把键位占住，后续接 dump 时不用改用户习惯；
C 端构建可以把 F3/F4 整体屏蔽（编译期开关或 config）。

事故文档仍然要留：`docs/release/incidents/<fixed-version>.md`，一条 P0/P1 一页：
症状 / 环境 / 复现步骤或“未复现” / 根因 / 修复版本 / 是否补回归。GitHub issue 可选。

#### 8.6.6 真正的质变：internal state dump 给开发侧（方向，不在 1.0）

原始办法的天花板很明显：GPU 配置五花八门，靠文字描述和“构造类似场景”经常复现不了，
最后只能记 known issue。真正的质变是 **JPOV 能 dump internal state，而且 dump 直接交给 JPOV 开发侧**
——这会自然形成分工：

| 角色 | 负责什么 |
|---|---|
| 用户 | 产生现象 + 回传 dump；不需要理解 JPOV 内部 |
| JPOV 开发侧 | 加载 dump、复现、定位、修复 |

**dump 不是 C 端自助诊断工具**，而是开发侧的输入。要做到这一点，至少分两层：

| 层 | 内容 | 谁实现 |
|---|---|---|
| 渲染指令 | `RenderCommandList` + `WindowInfo` + `FrameTime` + config | JPOV 引擎（版本化序列化器） |
| 应用状态 | 水体/粒子/布料等模拟状态 | demo/app 实现可选回调（`DumpAppState()`） |

**已知边界**：

- `RenderCommandList` 是 20+ 个 `std::vector` 的集合（不是 POD），不能 `memcpy`，必须写带版本号的序列化器
  （magic + version + 小端 + CRC32）。
- 应用状态在 demo/app 里，JPOV 不知道；没有 demo 配合就只能复现渲染，复现不了模拟。
- 资产按路径 + hash 引用，不内嵌；回放机需要同一份资产。
- 同 GPU/驱动才可能像素级；跨平台只能对比命令序列/结构。
- **crash 不承诺瞬间全量 dump**：信号处理器里不能分配内存、不能跑序列化；只留 OS core（Linux core /
  Windows WER minidump，后者需开 LocalDumps）+ 日志。「每帧预序列化」的飞行记录仪是更后面的候选。

**结论**：1.0 不做，先把原始办法 + known issue 用起来。等引擎 API 和序列化格式稳定后再开，
避免做一个半年后就对不上的 dump 格式。

---

## 附录 A · 证据命令（可复跑）

```bash
# 可执行体数量 / Windows 变体
grep -c 'cc_binary(' tools/jpov/BUILD
grep -c 'name = ".*\.exe"' tools/jpov/BUILD

# 测试规模
bazel query 'tests(//tools/jpov/...)' | wc -l

# 库化出口：应当无输出
grep -rn "cc_shared_library\|pkg_tar\|install\b" --include=BUILD tools/jpov

# 公共头泄漏实现目录（3 处）
grep -n 'src/' tools/jpov/include/jpov/jpov.h

# Windows 全静态
grep -n 'static' .bazelrc | sed -n '/windows/p'
```
