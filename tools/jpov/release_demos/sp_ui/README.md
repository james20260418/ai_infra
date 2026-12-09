# sp_ui — 即时模式面板，从最小到完整

> **一句话**：一个调试面板该长什么样、控件怎么摆、窗口拉伸时怎么重排。

**前置 / 下一课**：`canvas2d`（待补）→ **sp_ui** → `instancing`。

---

## ① 这个 demo 回答什么

`jpov::Ui` 是即时模式（immediate-mode）：每帧重建、不做自动布局、每个控件都要
一个 `UiRect`。本 demo 给你两套可抄的布局：

- **最小面板**（5 个控件）：80% 的项目真正需要的量；
- **完整调试台**：滑条 / 复选 / 下拉 / 文本输入 / 按钮 / 状态行 + 两个复用的
  「电机」子面板；
- **sp_ui 主题**：面板底板本身就是一块 `Plate2D` 流水板材（4×4 波形**翻书** + 横向平铺 +
  银边剖面 + 投影），圆角/边框/材质全是解析 SDF、一次 draw call —— 不是加一块卡，
  而是**替换整个面板的底板**。
- **按钮也是整键皮**：每颗按钮 = 一张 4×4 钢面扫光翻书（`plate_button_steel_4x4.png`），
  hover / pressed 不换图、只换 tint；normal → hover 用 `hover_ratio` + `0.35 s` 做
  **延迟渐变**：`hover_ratio` + 0.35 s 线性过渡，hover 渐亮、pressed 直落；不再出现默认扁平按钮。
- 其它控件统一换成 sp_ui 配色：深蓝灰底 + 银边 + 暖铜强调（圆角 8 / 银边 1.5），
  滑条轨道、复选框、输入框、下拉都跟面板同一套材质语言。

按面板上的按钮或 `M` 键切换，对照两种布局的差别。

## ② 画面里有什么（演员表）

| 元素 | 作用 |
|---|---|
| 自转方块 | 面板参数的「受体」：转速 / 金属度 / 材质预设立即生效 |
| 地台 + 灰地面 + 天光 | 与其它 demo 同一套美术约定 |
| 面板 | 本 demo 的主角 |

## ③ 核心 20 行在哪

`sp_ui_demo.cc` 的 `OneIteration` 里搜 `★ 本 demo 的核心就这 20 行`：

```cpp
cmds->DrawObject3D(cube_mesh_, cube_material_, {0.0f, 0.84f, 0.0f},
                   {0.0f, 1.0f, 0.0f},
                   {std::sin(angle_), 0.0f, std::cos(angle_)});
```

—— 是的，渲染只有这一行。本课真正要读的是 `DrawPanel()`：

```cpp
panel_.Begin(input, winfo, "标题", "Title", /*content_rows=*/rows);  // 外壳 + 布局
panel_.Slider(0, 0, "自转速度", "Spin", &state_.spin, 0, 3, 2, "弧度/秒", "rad/s");
panel_.Check(0, 1, "自动旋转", "Auto rotate", &state_.auto_rotate);
panel_.Combo(1, 1, "材质预设", "Preset", &state_.preset, presets);
panel_.ui().InputText("名字", state_.name, sizeof(state_.name), panel_.Cell(2, 0));
panel_.End(cmds);   // 先画外壳再 Emit 控件，顺序不能反
```

**布局是调用方的事**：`Cell(row, col)` 给出网格坐标，控件 box 由你决定；
窗口尺寸变了就重新算（`Panel::Begin` 每帧按 `winfo` 重排）。

### 复用一个子面板

```cpp
void DrawMotor(int row, MotorState* m, ...) { /* 标签 + 滑条 + 复选 */ }
DrawMotor(4, &state_.motor_a, "电机 A", "Motor A");
DrawMotor(5, &state_.motor_b, "电机 B", "Motor B");
```

同一段代码、另一份状态 —— 这就是即时模式 UI 最常用的复用方式。
注意：**控件 box 变化会重置跨帧状态**（输入框失焦、下拉收起），
所以拖动过程中不要改布局。

## ④ 动手改一改（改一行 → 看什么）

1. 按 `M` 切到最小面板：只剩 5 个控件。观察面板高度、留白与可读性 —— 这就是
   大多数项目该有的量。
2. 把窗口拉到最小（900×600）再拉到 1600×900：面板宽度跟着变，窄窗口自动丢掉
   右侧注释列（`with_hint_` 分支），文字不会压到滑条。
3. 在文本输入框里按住方向键 / Home / End：光标按字符移动（不是只能在末尾），
   `Enter` / `Esc` 失焦。

## ⑤ 参数表

| 面板标签 | 含义 | 范围 | 默认 |
|---|---|---|---|
| 自转速度 | 方块角速度 | 0–3 rad/s | 0.8 |
| 自动旋转 | 关掉后用「自转速度」只影响下次开启 | on/off | on |
| 金属度 | `PBRMaterial::metallic` | 0–1 | 0.35 |
| 材质预设 | roughness 0.85 / 0.35 / 0.05 | 3 档 | 半光 |
| 名字 | 文本输入框（UTF-8，最多 63 字节） | 文本 | 我的方块 |
| 电机 A/B 速度 | 子面板复用示例 | 0–100 % | 40 % |
| 电机 A/B 反转 | 复选示例 | on/off | off |

面板底板：4×4 水波图集 / 8 fps 翻书 + `tiling 2×1`；银边 `border_bump=1`、圆角 18 px。
文字用暗色 tint 压住纹理，保证任何一帧都读得清。

按钮：整键钢面皮 / 10 fps 扫光翻书 / tint 渐变 0.35 s（normal 0.62 → hover 暖白 →
pressed 0.30）；`最小面板 / 完整面板`（= `M`）、`记录名字`（把输入框内容写进状态行）、
标题条的 `[中文]/[EN]/收起` 全部走同一套皮。

> 外壳代码（命令行 / 字体 / 相机 / 面板骨架）直接写在本 demo 的 `.cc` 里，**不抽公共头**；
> demo 之间唯一共享的是 JPOV 发布包（公共头 + `libjpov.a`）。

## ⑥ 看到 X 说明 Y

| 看到 | 说明 |
|---|---|
| 中文变成方块或面板整块消失 | 缺 `fonts/NotoSansCJK-Regular.otf`（子集）；demo 的兜底是**关面板**而不是画方块 |
| 输入框一点就失焦 | 该控件的 `UiRect` 在两帧之间变了（重排）⇒ 被当作新控件 |
| 下拉展开后被别的控件盖住 | 弹层在 `Emit` 末尾画；不要自己再往 cmd 里追加更晚的 2D 指令 |
| 面板被 F3 HUD 压住 | HUD 永远在最上层；把窗口最小尺寸设到 900×600 以上 |
| 文字与滑条重叠 | 标签宽度没用 `MeasureTextWidth` 实测；`Panel::Label` 已经做了这个 |

## ⑦ 已知边界

- 无自动布局、无滚动容器：控件多了要自己分页 / 分列。
- 一个面板同一时刻只有一个输入焦点 / 一个展开的下拉（设计如此）。
- 折叠只收起内容行，标题条与语言/折叠按钮始终可用。

## ⑧ 构建 / 运行 / 下一课

```bash
tools/jpov/release_demos/sp_ui/build_demo.sh             # 出包 + 双平台
tools/jpov/release_demos/sp_ui/build_demo.sh --no-export  # 只编

output/release_demos/sp_ui/linux/sp_ui_demo
output/release_demos/sp_ui/linux/sp_ui_demo --ui-capture panel.png   # 带面板截图
output\release_demos\sp_ui\windows\sp_ui_demo.exe                     # 双击
```

**本机（llvmpipe）实测**：**≈42 ms @1280×720**、**≈32 ms @960×540**（波动 ±15%）。

### 下一课

`instancing` —— 面板讲完了，回到渲染：一次 draw call 画 N 份。
