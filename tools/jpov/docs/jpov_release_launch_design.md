# JPOV 发版（Release / Launch）设计 — 1.0 的必要条件与执行细节

> **状态**：讨论稿 · 2026-12-03 · 未拍板
> **用途**：定义「JPOV 满足什么条件才可以对外发一个版本」，以及发版要执行的具体步骤。
> §2 是八个需要逐条拍板的话题，每条我给了选项 + 推荐 + 代价；§7 是收敛后的 10 个问题。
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
| §7 | 12 个问题 + 我的默认答案 | **Danis 回复** |

---

## 1. 现状盘点（事实，全部有出处）

| # | 维度 | 现状 | 证据 |
|---|------|------|------|
| 1 | 构建系统 | Bazel 单仓，**离线可复现**（WORKSPACE 里没有任何 `http_archive`，第三方全在 `third_party/`） | `WORKSPACE` 注释 |
| 2 | Linux 产物 | ELF，需要 DISPLAY（WSL 里用 `xvfb-run`） | `tools/jpov/build_jpov_demo.sh` |
| 3 | Windows 产物 | **MinGW 交叉编译 + 全静态**（`--copt=-static --linkopt=-static`），单个 `.exe` 可双击 | `.bazelrc` `build:windows` 段 |
| 4 | 可执行体 | **25 个 `cc_binary`**（含 10 个 `.exe` 变体）+ 12 个 `build_*.sh` | `grep -c 'cc_binary(' tools/jpov/BUILD` |
| 5 | 测试 | **168 个 test target** | `bazel query 'tests(//tools/jpov/...)'` |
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
| `release/1.x` 分支 | 可选，只收 hotfix | 可变 |
| GitHub Release 附件 | 实际交付给用户的二进制 | 不可变（附件不可改，只能重发） |

**推荐：只打 tag，不开长期 release 分支。** hotfix 走 `fix/xxx` → PR → main → 打 `v1.0.1`。理由：双分支必然漂移，等真有人在 1.0 上等 bugfix 了再开分支也不迟（那时才有人需要）。

**dist 目录结构（提案）：**

```
jpov-1.0.0-win64/
├── jpov.exe                  # 门面启动器（T6）
├── bin/                      # 13 个 viewer exe
├── assets-core/              # demo 必需的最小资源
├── docs/
│   ├── jpov_reference.html   # 用户手册（单文件，双击即开）
│   └── THIRD_PARTY_LICENSES.md
├── VERSION
└── SHA256SUMS
```

Release 附件清单：`win64.zip` / `linux-x64.tar.gz` / `src.tar.gz` / `SHA256SUMS` / `jpov_reference.html`（单独一份，方便只想要手册的人）。

**依赖策略（沿用现状，写进文档）**：全静态 ⇒ dist 里**不会出现任何第三方 dll**，只有 Windows 自带的 `opengl32.dll` / `msvcrt.dll`。这是「双击就能跑」的根本原因，也是 1.0 不该改成动态链接的理由。

**体积问题**：assets 149 MB。推荐拆成 `assets-core`（默认包，只放 demo 必需，目标 < 30 MB）+ `assets-full.zip`（可选下载）。理由：150 MB 的 zip 在微信/邮件里传不动，而大部分场景用不到全部模型。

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

> 附带结论：**1.0 不发 `.so` / `.dll` 供外部链接，只随源码发 `.a`（或干脆不发库，让人自己编）。** 发了就等于承诺了一个我们维护不了的 ABI。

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

现在有 168 个 test target + 一批 gold 图。发版需要在这之上加，**但不要加错方向**：

| 门 | 内容 | 现状 | 缺口 |
|----|------|------|------|
| G1 编译 | Linux 全量 + Windows 交叉全量 | ✅ | 无 |
| G2 单测 | 168 targets | ✅ | 无 |
| G3 黄金图 | 现有 gold 全过 | ✅ | 无 |
| G4 **场景矩阵 e2e** | 所有 `--capture-*` 跑一遍，产出 gallery + diff | ❌ | **新增** |
| G5 **跨平台一致性** | Linux 产物 vs Windows 产物 同场景对比 | ❌ | **新增** |
| G6 **干净机 smoke** | 无开发环境的 Windows 上双击能开、能截 | ❌ | **新增（人工）** |
| G7 soak / 泄漏 | 30 min 不崩、内存不涨；ASAN 跑一轮 | ❌ | **新增（可只记录不断言）** |

**两个关键判断，避免 G5 变成假门禁：**

1. **跨平台不能比 gold 像素。** Linux 侧跑的是 llvmpipe（软件 Mesa），Windows 侧是真 GPU，光照/浮点/纹理过滤必然有差。G5 只能做**结构性 smoke**：同一场景出图成功 + 关键区域颜色均值差在阈值内 + 分辨率/Alpha 通道一致。**别承诺跨平台像素级一致，那是做不到的。**
2. **gold 只在"同平台同工具链"内有效。** 现有 gold 是 Linux/llvmpipe 基线，Windows 跑同一批 test 必须允许 diff（或者 Windows 侧不跑 gold，只跑 smoke）—— 这条要写进文档，否则 CI 一开 Windows 就红。

G4 的场景矩阵：把 13 个 viewer 的 capture 开关列成一张表（`--capture-*` × 场景号 × 输出张数），release 前全跑，输出 `gallery/index.html`（缩略图墙）+ `report.json`（每张的路径/尺寸/哈希）。**这张表本身就是手册的一部分**，一举两得。

---

### T6 · Demo 怎么给用户（把 25 个 viewer 包装成"产品"）

**先说不要做的**：不要合并二进制。25 个 exe 的代码路径差异很大（各自的 App 类、各自 main），合并成一个多模式 exe 是重构级工作量 + 回归风险，收益只是"少几个文件"。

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
 3. 测试        bazel test  tests(//tools/jpov/...)      (168 targets)
                gold 全过
 4. 场景矩阵    跑 G4 表 → gallery/ + report.json
 5. 打包        收集 exe/assets/docs → dist/
 6. 自检        解压到干净目录，校验无绝对路径依赖、手册可开、exe 能 --version
 7. 校验和      SHA256SUMS
 8. 打 tag      git tag -a v<version>（本地，不推）
 9. 人工闸门    Danis 确认后：git push --tags + 建 GitHub Release + 上传附件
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
| **镜像** | gcc 13.3 / MinGW 13.2 / **Mesa 25.2.8（llvmpipe，出 gold）** / ffmpeg / ImageMagick / osslsigncode / Blender / 字体包 | ❌ 靠人装，无 Dockerfile |
| **仓库** | third_party 全部（glog/glfw/protobuf/opencv/curl/ufbx/stb/tinygltf/distdir）+ fonts + assets | ✅ 断网可构建（CI 有 `verify.py` 把关） |
| **venv** | mediapipe 1.2 + opencv 5 + numpy 2.5（与系统 numpy 1.26 **不能共存**） | ⚠️ 按需，版本写在 requirements.txt |
| **Docker** | mantaflow 0.13 + Blender + pyopenvdb（体纹理重烘） | ✅ `genVolume/env/Dockerfile` |

**CI 实际覆盖的范围（`ci.yml` 三个 job）：**

| job | 装的包 | 干什么 |
|---|---|---|
| test | GL 头 6 个 + xvfb | Linux 全量 build + test |
| windows-build | `g++-mingw-w64-x86-64` | 交叉编 13 个 .exe |
| genvolume | `python3-numpy python3-openvdb python3-pil` | 两个 Python 工具的单测 |

**未被 CI 覆盖的（差集）**：ffmpeg、ImageMagick、osslsigncode、SciPy、Blender、mantaflow、mediapipe venv、字体包、**Mesa 版本**、30 MB 姿态模型。

**两个真隐患：**

1. **gold 图对 Mesa 版本敏感，但 CI 用的是 runner 自带的 Mesa（未钉死）。** runner 某天升级 → gold 集体飘红，而本地镜像（25.2.8）与 CI 不一致时会出现「本地绿、CI 红」。这条目前是静默的。
2. **「CI 绿」目前只证明「能构建」，不证明「你的镜像能跑」** —— 两者之间没有共同的事实来源。

**结论（2026-12-03 定）**：环境文档**按受众拆两份，B 不写**。

> Danis：改 JPOV 只能在维护者那个 Docker 里做 —— 「没有这个 docker 和里面的 agent 几乎维护不了它」。
> 所以维护者环境（原 §1 镜像表）**不进用户文档**，`jpov_environment.md` 保留并标注「维护者文档」。

**交付物清单（已确认）**：

```
tools/jpov/docs/
  INSTALL-library.md     ← A 库使用者：一屏
  INSTALL-tools.md       ← C 工具使用者：工具 × 依赖 表
  jpov_environment.md    ← B 维护者：标题加「维护者文档，非用户文档」

dist/
  jpov.pc                ← 生成物：pkg-config，A 的机器可读版（行业通行证）
  sbom.spdx.json         ← 生成物：第三方清单 + 许可（SPDX 标准）
```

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
- [x] `start` 启动器 + Core/Lab 分层
- [x] `release.sh` 全流程 + `VERSION` + `SHA256SUMS`
- [x] G4 场景矩阵 + gallery
- [x] G6 干净机 smoke（一次人工验收，记录在 `docs/release/1.0.0-smoke.md`）
- [x] 版本宏 + `jpov::VersionString()`
- [x] `THIRD_PARTY_LICENSES.md`
- [x] **库型（Ubuntu-only）**：`libjpov.so.1` + `include/jpov/` + `jpov.pc` + `jpovConfig.cmake` + `examples/` 三个 30 行样例
- [x] **公共头封闭化**（T1-附录）——这是库形态的前置条件，也是 agent 上下文收益的来源
- [x] `examples/consumer_smoke`：**不经过 Bazel**，用干净 Ubuntu 容器 + 纯 `g++` 编一个调用 JPOV 的 30 行程序并截图
- [x] **`INSTALL-library.md` + `INSTALL-tools.md`** + `jpov --env-check`（T8）

**不做（见 §6）：** 库二进制分发、C ABI、MSVC、包管理器、跨平台像素级一致、多语言绑定。

---

## 4. 发版必要条件（Definition of Release-Ready）

> 全部满足才算「可以发」。每条都可判定，不可判定的一律降级为"记录"。

- **R1** `VERSION` / `version.h` / git tag 三者一致（脚本校验）
- **R2** Linux 全量构建通过
- **R3** Windows 交叉全量构建通过
- **R4** 168 个 test target 全绿
- **R5** 现有 gold 全过（同平台基线）
- **R6** G4 场景矩阵全过，`gallery/` + `report.json` 产出
- **R7** G5 跨平台结构一致性通过（阈值见 §2-T5）
- **R8** G6 干净机 smoke 通过（人工签字，附截图）
- **R9** dist 自检：解压即用、手册可开、`jpov.exe --version` 正确
- **R10** 手册与代码一致性：`include/jpov/*.h` 清单与 `docs/reference/api.md` 的表格 diff 为空
- **R11** `SHA256SUMS` 与全部附件对应
- **R12** **consumer smoke 通过**：干净 Ubuntu 容器里，不用 Bazel、纯 `g++/CMake`，`#include <jpov/jpov.h>` 编出程序并成功截一张图
- **R13** 发布由 Danis 点「发」（同 PR merge 规则）
- **R14** `INSTALL-library.md` / `INSTALL-tools.md` 就位，且 `jpov --env-check` 输出与 `INSTALL-library.md` 清单一致

---

## 5. 执行清单（拍板后按序，粗估）

| 阶段 | 事项 | 产出 | 粗估 |
|------|------|------|------|
| P0 | 拍板 §7 的 10 个问题 | 本文档更新为「定稿」 | 1 轮对话 |
| P1 | 手册骨架（`docs/reference/` + pandoc 构建） | `jpov_reference.html` | 1 PR |
| **P1b** | **公共头封闭化 + 库打包**（`include/jpov/` 自洽、去 glog/GLFW/src 泄漏、`cc_shared_library` + `jpov.pc` + `jpovConfig.cmake` + `examples/`） | `libjpov.so.1` 可被 `g++` 直接链接 | **2~3 PR（最大单项）** |
| P2 | 版本号单点化 + `--version` + `-h` 统一 | 版本可查询 | 1 PR（小） |
| **P2b** | **`INSTALL-library.md` + `INSTALL-tools.md` + `jpov --env-check`**（T8） | 用户能自诊断环境 | 1 PR（小） |
| P3 | `release.sh` + dist 打包 + 自检 | 能产出 zip | 1 PR |
| P4 | G4 场景矩阵 + gallery | 矩阵表 + 出图脚本 | 1 PR |
| P5 | launcher | `jpov.exe` 列表页 | 1 PR |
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
| 合并 25 个 exe 为单二进制 | 重构风险 >> 收益 |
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
| Q3 | dist 里带不带全部 assets（149 MB）？ | 拆 `assets-core`（<30 MB）+ `assets-full` 可选 |
| Q4 | G4 场景矩阵跑多少？时间预算？ | 13 个 viewer 全跑，目标 < 30 min；超时再砍 Lab |
| Q5 | G5 跨平台门禁强度？ | 结构性 smoke（出图 + 区域均值），不比像素 |
| Q6 | demo 门面用 native launcher 还是目录 + README？ | native launcher（`jpov.exe`），Core/Lab 两页 |
| Q7 | Windows 上跑不跑 gold test？ | 不跑 gold，只跑 smoke（gold 是 Linux 基线） |
| Q8 | 手册要不要内嵌进 launcher（F1 打开）？ | 要，`ShellExecute`/`xdg-open` 打开 html |
| Q9 | 1.0 冻结哪几个头？ | 4 个（见 T4 表），其余标 experimental |
| Q10 | 环境契约做到哪一步？ | ①`INSTALL-library.md` + `INSTALL-tools.md` + ②`--env-check` 进 1.0；③CI 跑 Dockerfile 放 1.0 后（已定） |
| Q11 | 兼容层级承诺到哪一级？ | **L1（源码级）**；L2（ABI）等真要发给第三方时再谈 |
| Q12 | 许可证选型？ | **专有 / All rights reserved**（只有 Danis 可用）；第三方 notice 单独保留（已定） |

---

## 8. 话题批次（2026-12-03 18:11 更新）

### 8.1 第一批 · 已收敛

| 编号 | 结论 |
|---|---|
| T1 | **A 应用型 + D 库型（Ubuntu-only）**；撤销 C 源码型（救不了 Windows 开发者） |
| T3 | 不发 `.dll`/`.so` 给 MSVC 工程；C ABI 门面列 2.0；平台契约只锁 Ubuntu 22.04 + GCC 11 + CXX11 ABI |
| T4 | **只承诺 L1（源码级 / API）**，不承诺 L2（ABI）；`soname` 仍用 `.1`，手册写明「升级必须重编」 |
| T8 | **A/C 两份 `INSTALL-*` + `jpov.pc` + `sbom.spdx.json`**；B（维护者环境）留在 Docker，不写给用户 |
| N2 | **专有（Proprietary）**：`LICENSE` 写「All rights reserved / 仅授权使用」；**第三方 notice 仍必须随二进制发**（两件事） |
| N1 | **因 T4 降为 L1 而自动降级**：1.0 不需要 struct 版本化 / `SetOption`；只剩头文件封闭化（P1b） |

### 8.2 第二批 · 待讨论（按对 1.0 的影响排序）

| # | 话题 | 为什么必须现在谈 | 需要产出 |
|---|---|---|---|
| **N3** | **发版验收流程** | 已重定义为「自动门 + 人工验收包」（见 8.3） | `--selfcheck` + testkit 打包脚本 + 机器矩阵 |
| **N4** | **Demo 门面与 examples** | launcher 形态、Core/Lab 划分、`examples/` 三个样例的内容 —— 这直接决定“库好不好上手” | 一版原型 |
| **N5** | **发布流程与事故处理** | `release.sh` 细节 + hotfix 路径 + tag 打错/包有 bug 怎么回滚 | 脚本 + 一页回滚预案 |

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
| G2 单测（168 个 target） | 本地 / CI | 全绿 |
| G3 gold | 同平台基线 | 全绿；渲染变化允许，但**必须有人批准**（8.3.5） |
| G4 场景矩阵 | 发版机 | 出图成功 + 生成 `gallery/`；**人只看 gallery，不看窗口** |

#### 8.3.2 人工验收包 `jpov-1.0.0-testkit.zip`

```
bin/                     # 13 个 exe
assets-core/
selftest.bat / selftest.sh   # 一键：逐个跑 --selfcheck，写 results/
CHECKLIST.md             # 一张表，5 类逐项打勾
```

每个 viewer 新增 `--selfcheck`：固定场景渲染 N 帧 → 写 `results/<name>.json`：

- GL vendor / version / renderer 字符串
- 窗口创建成功 / 字体加载个数
- 截图路径 + 尺寸 + 像素均值 + 哈希
- 退出码

**Danis 的动线**：解压 → 双击 `selftest.bat` → 等 3 分钟 → 把 `results/` 发回来。**只看失败项。**

#### 8.3.3 人工真正不可替代的只有 3 件

1. **主观画质** —— “看起来对不对”只有人能判断
2. **交互手感** —— 拖拽 / 滚轮 / 键盘
3. **真实驱动兼容性** —— 能不能开窗（§8.3.4 的机器矩阵就是为了这个）

其余（功能能不能跑、出图成不成、字体缺不缺）**全部脚本化**，不浪费人的时间。

#### 8.3.4 交互验收：三层，人工只剩「按 60 秒」（2026-12-04 补）

**仓库里已经有这个模式的样板**：`test/sp_ui/sp_ui_replay_test.cc` 头部写得很清楚 ——
「伪造 `InputSnapshot` + 逐帧 `RunOnce` 就能把一段交互在无人值守下跑出来，而且能逐帧验像素」。
所以发版要做的是**推广这个样板**，不是新发明。

但必须把「交互」拆成两层，因为它们的可测性完全不同：

| 层 | 内容 | 能不能模拟 | 怎么验 |
|---|---|---|---|
| **A 逻辑可达性** | 合成 `InputSnapshot` → `OneIteration` → 命令/像素变化 | ✅ 完全能 | 回放测试（进 CI） |
| **B 平台映射** | 真实按键/鼠标/滚轮/DPI → GLFW → `InputSnapshot` | ❌ 不能 | **录放 + 跨平台 diff** |

**A（可达性）能自动化，但极易写成假绿**：只断言「命令数量变了」等于没测（什么输入都会让它变）。
必须断言**具体字段的具体变化**，例如：按住 Shift → `camera.move_speed` 1.0→2.0；
拖拽 → `yaw` 单调变化且符号正确。且每条断言都要**负向验证**（把映射改错，测试必须红）。

**B（平台映射）才是跨平台 bug 的盲区**：按键码、坐标系、滚动方向、点击计数的 250 ms 窗口、
HiDPI 缩放 —— 这些在 Linux 上永远是对的，到了 Windows 才露。但它可以变便宜：

```
--record-input <file>   把每帧 InputSnapshot 写盘（POD、~444 bytes、帧级快照，天生适合录）
--replay-input <file>   回放，进 CI 做回归
```

⇒ 每个平台只需「按 60 秒」（拖一下、滚一下、按几个键），三台机器的 snapshot 文件
**互相 diff**：同一动作产生不同 snapshot = 平台映射 bug，机器自动暴露。
再把其中一份固定成 CI 回放用例，以后改输入层立刻红。

**最终人工只剩两件小事**：

| 事项 | 频率 | 耗时 |
|---|---|---|
| 录一段输入（`--record-input`） | 每平台一次 | 60 秒 |
| 打开 Core 3 个看画质/手感 | 每平台一次 | 3 分钟 |

**时序类交互（snapshot 能模拟但容易漏）**：双击 250 ms 窗口、长按、惯性。
`InputSnapshot` 设计上已处理（`time_ratio` + Click 计数），测边界值即可：249 ms vs 251 ms 必须结果不同。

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

- **资产分发**：149 MB 怎么拆（`assets-core` / 全量包）
- **文档防腐**：`--dump-args` 生成 CLI 表 + CI diff 校验（否则 `cli.md` 必腐朽）
- **支持渠道**：`SUPPORT.md` / issue 模板 —— 现在用户只有一个人，可省
- **性能基线**：是否承诺帧率/内存（建议不承诺，只记录）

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
