# JPOV Release Demos — 对外功能 demo（行事标准）

这目录放**原子化的功能 demo**：每个 demo 只演示 JPOV 的一个能力，
只 include 发布包（dist）里的公共头、静态链接 `libjpov.a`。能力成熟后从开发期
viewer **迁移**到这里；viewer 保持原样、不再加新东西，同一能力不在两边各维护一份。
**demo 之间不共享任何源码/头**：外壳（命令行/字体/相机/面板）内联在各自的
`<demo>_demo.cc` 里；唯一共享的是 JPOV 发布包本身。

```
tools/jpov/release_demos/
├── README.md              ← 本文件：索引 + **行事标准**（新 demo 必须逐条满足）
├── skylight/              ← 已有 demo（README 仍是 6 节，待补齐 8 节）
├── instancing/
├── lighting/
├── particles/
├── sp_ui/
├── ssr-mirror/
├── water/                 ← 批 2
├── fog/
├── strip/
├── model/
└── picking/

每个 <demo>/ 内：
  build_demo.sh      ← 唯一构建入口
  <demo>_demo.cc     ← 源码 + 自带外壳（只用公共头）
  assets/            ← 本 demo 需要的资产（有的 demo 没有）
  README.md          ← 看什么 / 怎么操作 / 验收
```

## 一、结构与构建（硬要求）

1. **一个 demo 一个文件夹，各自独立**：文件夹里自带 `build_demo.sh`，那是它唯一的
   构建入口；上层没有共享脚本（只允许索引 README）。单独拷走一个文件夹就能复现。
2. `build_demo.sh` 默认行为（与发版一致）：
   - 先跑 `tools/jpov/package/export_dist.sh` 出**最新**发布包（默认 Linux + Windows）；
   - 再用该包的公共头 + `libjpov.a` 编译本 demo（**默认双平台出**）；
   - `--no-export` 跳过 export，复用 `output/jpov_dist/` 下各平台最新的包（快速迭代）；
   - 支持 `--platform linux|windows|all`、`--version`、`--dist`。
3. 源码约定：**默认单文件** `<demo>/<demo>_demo.cc`；允许同目录的 **demo 私有头**
   （如 `particles/viewer_particles.h`，只给这一个 demo 用）。只 include `<jpov/...>`
   公共头 + 同目录私有头（不许 include `src/`、不许依赖 glog/geom 仓库头、不许跨 demo
   include）。
4. 产物：`output/release_demos/<demo>/{linux,windows}/<demo>_demo[.exe]`，
   旁边自动拷 `fonts/`（`DejaVuSans.ttf` + `NotoSansCJK-Regular.otf` 子集）、本 demo 的
   `assets/` 和源码目录里的 `README.md`；构建前会清掉旧的 `assets/`/日志/bench 图。
5. 构建脚本必须自检：Linux `ldd`、Windows `objdump -p` 里不能再依赖 `libjpov`。
6. **产物尺寸**：编译后必须 `strip --strip-debug`（Linux / MinGW 各一次；
   只去 DWARF、保留符号表：30 MB → ~3.3 MB，45 MB → ~6.2 MB，崩溃栈仍有函数名）。
   CJK 字体统一用 `tools/jpov/fonts/NotoSansCJK-DemoSubset.otf`（约 1.9 MB）：
   字符集 = **《通用规范汉字表》(2013) 8105 字**（第三方数据，MIT，见
   `tools/jpov/fonts/togscc-8105.txt`）+ ASCII/Latin + 常用符号块；
   **不扫描 demo 源码**，所有 demo（含 `sp_ui` 文本输入）共用这一份。
   完整 `NotoSansCJK-Regular.ttc`（19.5 MB）只给开发期 viewer，不进 release demo。
   重新生成：`tools/jpov/fonts/make_demo_font.sh`（需要 fonttools，仅生成时用）。

## 二、UI 与交互 + 教材化（硬要求 —— 它是给人看、给人抄的）

> 下面这些不是「建议」，是新 release demo 的验收线。review 时逐条对。

1. **窗口可拉伸，UI 必须跟着排**：所有坐标来自 `winfo`，不写死；宽度/高度变化时
   重新计算面板宽、列布局、行高。不允许出现越界、重叠、负尺寸。
2. **设最小窗口尺寸**：`JPOV::Config::min_width / min_height`（0 = 不限制）。
   面板有最小可读尺寸，再小就会被引擎的 F3 HUD 压住（**HUD 永远画在主 FBO 最上层，
   应用盖不住**）。skylight 的最小尺寸是 **900x600**（HUD 约 452x320 + 面板 + 边距）。
3. **F3 调试面板默认开启**：`Config::debug_overlay = true`。发布 demo 要让人一眼看到
   硬件/fps/pass 耗时；窗口太矮时由用户按 F3 收起（不要自动关）。
4. **面板外观**：黑色底板，至少三层（外边框 / 面板底 / 标题条）+ 标题条分隔线；
   面板与窗口边缘保留固定边距（当前 16 px），底部居中。
5. **标题条**：左侧标题；右侧依次是**语言按钮**（`[中文]` / `[EN]`，当前语言带方括号）
   和**折叠按钮**（`收起 / 展开` → `Hide / Show`）。折叠后只留标题条，按钮仍可用。
6. **每个滑条一行短注释**：布局是「标签（左） + 滑条（中） + 一行短注释（右）」；
   注释写这个参数「大了会怎样 / 特殊值是什么」，不写实现。窄窗口（面板 < 860 px）
   自动隐藏注释并加宽标签列，不许让文字压到滑条或超出面板。
7. **中英文可切换**：所有面向用户的字符串都提供中英两套，走同一个取词函数；
   切换后标题、标签、注释、按钮、checkbox 全部跟着变，不许留半截中文。
8. **布局不重叠**：标签宽度按文本实测（或按比例留足），滑条 label 传空由 demo 自己画；
   复选框行、注释列、标题按钮之间互不覆盖。
9. **headless 与 UI 截图**：必须支持
   - `--capture <png>`：干净画面（不带面板，便于对比渲染结果）；
   - `--ui-capture <png>`：保留面板（检查 UI 布局 / 出文档图）；
   - `--collapsed`：配合 `--ui-capture`，面板起始为折叠状态（折叠图可复现，不靠手动点）；
   - `--size <W>x<H>`：换窗口/截图尺寸；
   - `--lang zh|en`：启动语言（便于一次出中英两张图）。
10. **验收尺寸**：至少检查 1280x720、最小尺寸（如 900x600）、以及一个更大尺寸
    （如 1600x900）；中英文各一张；折叠/展开各一张。
11. **教材化（每个 demo 也是用户照着改的样例）**：
    - README 按 8 节模板写：一句话 / 画面里有什么 / 核心 20 行在哪 / 3 个「动手改一改」实验 /
      参数表（物理含义+单位+默认）/ 「看到 X 说明 Y」排错表 / 已知边界 / 下一课（前置+后续）。
    - 源码用 `// ★ 本 demo 的核心就这 20 行` 标出教学点；面板/相机等外壳代码
      直接写在本 .cc 里（不共享），并标注「照抄即可，不是本课内容」。
    - **不设 demo 公共头**：demo 之间唯一共享的是 JPOV 发布包（公共头 + libjpov.a）。
      每个 demo 的外壳代码只属于它自己，避免新人误以为 `demo_kit` 是 JPOV 的主体。
    - 面板标签用**物理词 + 单位**（如「环境镜面强度 (0–1)」），实现词放注释。
    - 一屏只讲一件事：多概念场景（如 water）用章节机位 + 面板分组隔离；
      多层特效（如 particles）必须有单层开关。
12. **美术统一**：中性灰 PBR + 一个强调色；地面材质三选一；天空用 skylight 的
    noon/sunset 预设；相机 35–50° FOV + 固定 hero 机位。归档要像一套产品，不是测试场。

## 三、当前 demo

| demo | 演示的能力 | 批次 | 文档 |
|---|---|---|---|
| `skylight` | 标准天光 `SkyCommand`：浊度 / 日月方向 / 季节色温 / 月色 / 夜空 / IBL | 已完成 | [skylight/README.md](skylight/README.md) |
| `instancing` | `DrawInstancedObject`：一次 draw call 画 N 份 + 逐实例 tint；与逐个 draw 的 A/B | 1 | [instancing/README.md](instancing/README.md) |
| `lighting` | 点光强度 vs 物理半径（高光带宽）、tile culling A/B、PCF 采样核、曝光 | 1 | [lighting/README.md](lighting/README.md) |
| `particles` | 广告牌粒子：发光求和 vs 吸收覆盖、朝向、拉伸、软深度（火/烟/余烬/水花） | 1 | [particles/README.md](particles/README.md) |
| `sp_ui` | 即时模式面板：控件全集 + 最小面板 / 完整调试台 + 中英 + 折叠 | 1 | [sp_ui/README.md](sp_ui/README.md) |
| `ssr-mirror` | 屏幕空间反射：四段地面的锐→糊→env 阶梯 + 蒙皮/叶卡倒影 + 屏幕边界 | 1 | [ssr-mirror/README.md](ssr-mirror/README.md) |
| `water` | 全局水：风/涌 → 谱、逐通道吸收、Snell 窗、水上/水下机位 | 2 | [water/README.md](water/README.md) |
| `fog` | 盒形体积雾：god ray、自发光、圆角 vs 硬边、nz/tile 画质档 | 2 | [fog/README.md](fog/README.md) |
| `strip` | 半透明条带：覆盖集 vs 加法集、4/8/16/32 采样 A/B、玻璃壳 fresnel/天光 | 2 | [strip/README.md](strip/README.md) |
| `model` | 外部 glTF：材质通道档、包围盒自适应、cm/m 单位换算、0.5 m 网格 | 2 | [model/README.md](model/README.md) |
| `picking` | 三类 renderer 拾取 + 描边（屏空间恒宽、含遮挡外包络） | 2 | [picking/README.md](picking/README.md) |

**批 1（5 个）与批 2（5 个）已全部落地**；批 3 见设计文档 §11。

**产物尺寸（2026-12-09 压缩后，双平台合计）**：6 个 demo 由 **694 MB → 109 MB**。
主要来自三处：编译后 `strip --strip-debug`（30/45 MB → 3.3/6.2 MB）、CJK 子集字体
（19.5 MB → 1.9 MB，6 个 demo 共用同一套字表）、构建前清理旧 assets/日志/bench 图。
剩余大头是每平台一份 fonts（约 31 MB）、exe（约 55 MB）和 assets（particles 4.8 MB /
ssr 3.0 MB / sp_ui 2.3 MB 各两份）。

**1.0 的完整清单、场景设计、分批与教材化标准见
[`docs/jpov_release_demo_design.md`](../docs/jpov_release_demo_design.md)**（2026-12-08 定稿）。
新 demo 落地前先在那份文件里确认它属于哪一批、依赖哪些公共 API。

## 四、用法（以 skylight 为例，cwd = 仓库根）

```bash
# 出包 + 编 Linux + Windows（默认）
tools/jpov/release_demos/skylight/build_demo.sh

# 只编（用现成包，秒级迭代）
tools/jpov/release_demos/skylight/build_demo.sh --no-export

# 只出一个平台 / 指定版本 / 指定现成包
tools/jpov/release_demos/skylight/build_demo.sh --platform linux
tools/jpov/release_demos/skylight/build_demo.sh --version 1.0.0
tools/jpov/release_demos/skylight/build_demo.sh --no-export \
    --dist output/jpov_dist/jpov-0.0.0-dev-linux-x86_64

# 运行
output/release_demos/skylight/linux/skylight_demo              # WSL / Linux
output\release_demos\skylight\windows\skylight_demo.exe        # Windows
```

## 五、新增一个 demo 的步骤

1. 在 [demo 设计](../docs/jpov_release_demo_design.md) 里确认它在清单里、属于哪一批；
2. 复制一个现成 demo 文件夹（如 `instancing/`），目录名改成新 demo 名；
   外壳代码（命令行/字体/相机/面板）直接内联在 `<demo>_demo.cc` 里，不抽公共头；
   每个 demo 只依赖 JPOV 发布包，自带 `build_demo.sh` / `assets/` / `fonts/`；
3. 源码改名为 `<demo 名>_demo.cc`，并把 `build_demo.sh` 顶部的
   `DEMO="<demo 名>"` 改掉（脚本靠它找源文件和产物名）；
4. 按「二、UI 与交互」逐条实现（黑底、标题条、语言、折叠、右侧注释、最小尺寸、F3）；
5. 写本 demo 的 `README.md`（演示什么、操作、验收看什么）；
6. 在**本文件**第三节的表里加一行。

## 六、排错

- **找不到发布包**：去掉 `--no-export` 重新出包；或先跑
  `tools/jpov/package/export_dist.sh`。
- **字体缺失 / 面板不显示**：确认 exe 同级有 `fonts/NotoSansCJK-Regular.otf`；
  缺 CJK 字体时 demo 会主动关面板（而不是画出方块字）。
- **窗口拖不小 / 有个最小尺寸**：那是 `Config::min_width/min_height`，有意为之 ——
  低于它面板和 F3 HUD 会互相压住。
- **Windows 闪退**：看 exe 同级 `jpov_debug.log`（每次启动截断重写，含 GL 能力、
  shader 编译、`CHECK failed:` 栈）。调试时可用 `JPOV_DEBUG_LOG_MAX_BYTES` 压小上限。
