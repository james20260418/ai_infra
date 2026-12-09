# ssr-mirror — 四种地面上的反射阶梯

> **一句话**：同一条 SSR 链路，在镜面 / 金属 / 光滑石砖 / 粗糙岩石上各是什么样。

**前置 / 下一课**：`lighting` → **ssr-mirror** → `water`（待补）。

---

## ① 这个 demo 回答什么

屏幕空间反射（SSR）不是「反射质量开关」，它有两条硬边界：

1. **只反射屏幕里有的东西**：把物体转出画面，它的倒影会**消失**（不是变黑）；
2. **粗糙度越高越依赖环境探针**：SSR 只给一份屏幕颜色，预滤波决定「多糊」，
   最后总要退回 `env_specular` 兜底。

## ② 画面里有什么（演员表）

| 元素 | 作用 |
|---|---|
| 四段 5 m 地面（沿 X 并排） | 镜面(1/0.02) / 金属(1/0.30) / 石砖(0/0.20) / 岩石(0/0.85) |
| 蓝人（mixamo_male，蒙皮） | 站在镜面段前：验证**蒙皮物体**的倒影完整（肩/腿不漏边） |
| 叶卡树（alpha 薄片） | 立在金属段旁：验证 **alpha cutout** 的倒影不碎（树干按 trunk 底对齐地面） |
| 4 个方块道具 | 给每段地面一个可辨认的倒影形状 |
| 天光 + `env_specular` | SSR 的兜底项来源（不开就没有可融合的底） |

四段地面 albedo 相同（0.56），**只有 metallic/roughness 变** —— 这样差异只能来自反射。

## ③ 核心 20 行在哪

`ssr-mirror_demo.cc`，搜索 `★ 本 demo 的核心就这 20 行`：

```cpp
jpov::SsrConfig ssr;
ssr.enabled = state_.ssr;
ssr.resolution_scale = 1.0f / N;        // ★ 唯一的成本旋钮：1/1..1/4
ssr.max_ray_pixels = 220;               // ★ 屏幕预算（覆盖范围 = 成本）
ssr.thickness_pixels = 6.0f;
ssr.tile_size = 2;
ssr.filter_hole_fill = ...;             // 三个遮丑滤波器，默认全关
cmds->ssr = ssr;                        // 前提：已经设置了 env_specular

cmds->DrawObject3D(floor_mesh_, floors_[i], center, up, front,
                   1.0f, false, 0, std::nullopt, /*ssr_reflector=*/true);
```

**`ssr_reflector = true` 是关键**：只有标了它的物体，属性 pass 才会写入视空间
法线与 mask；其余像素照常走环境镜面。四段地面共用一条命令模板，材质逐像素
从各自的 `PBRMaterial` 取。

## ④ 动手改一改（改一行 → 看什么）

1. 按 `3`（屏幕边界机位）：蓝人转到相机背后 → 他在镜面段上的倒影**整块消失**。
   这就是「屏幕空间」的定义，换任何 SSR 实现都一样。
2. 把「环境镜面强度」拉到 0：SSR 仍有命中，但没命中的像素变成纯黑
   （没有兜底项）。**SSR 必须与环境镜面一起用**。
3. 把「降采样」从 1/2 改成 1/4：画面不变锐度明显下降、ms 下降；
   改成 1/1 反之。这是唯一该动的成本旋钮。
4. 打开「补洞 / 离群点夹回」：镜面段里极细的缝隙与毛刺被抹平（代价是少量柔化）。

## ⑤ 参数表

| 面板标签 | 物理含义 | 范围 | 默认 |
|---|---|---|---|
| SSR 开关 | 整条链路总闸（关掉零开销） | on/off | on |
| 降采样 | SSR 分辨率 1/N（成本 ∝ 面积） | 1/1–1/4 | 1/2 |
| 射线预算 | 每条射线最多走多少屏幕像素 | 40–400 | 220 |
| 环境镜面强度 | 天光 IBL 消费量（SSR 的兜底） | 0–1 | 0.6 |
| 补洞 | 形态学补 1 px 缝（治梳齿） | on/off | off |
| 离群点夹回 | 3×3 方差引导的离群抑制 | on/off | off |
| à-trous | 边缘保持的多尺度平滑 | on/off | off |
| 背面命中 | 射线从反射源背面穿出时仍用 SSR 颜色（否则交回 env） | on/off | on |
| 高清喷雾（hint） | 升采样趟里用低分命中的 Q 做全分辨率重求交，替换 L（只改清晰度，不改覆盖率） | on/off | off |

快捷键：`1` hero 机位（四段全见）、`2` 低机位掠射、`3` 屏幕边界。

## ⑥ 看到 X 说明 Y

| 看到 | 说明 |
|---|---|
| 反射整块黑 | 没设 `env_specular`（合成时没有兜底项） |
| 只有地面有反射、物体没有 | 正常：`ssr_reflector` 标的是**反射面**，不是被反射物 |
| 倒影在画面边缘被硬切 | `SsrConfig::fade_edge_pixels` 默认 0；水皮链路另有一套 |
| 倒影「贴」在错误深度 | `thickness_pixels` 与实际几何厚度不匹配（柱状体最容易看出来） |
| 曲面（人）上反射断裂 | 属性 pass 用的是逐像素法线；光滑曲面在高降采样下会有块状 |
| 关掉 SSR 后画面几乎不变 | 该段 roughness 太高（岩石段），本来就退回 env |

## ⑦ 已知边界

- **屏幕空间**：屏幕外的物体不会出现在倒影里；掠射角度下信息不足，A（覆盖率）
  会自动淡出交回 env。
- 反射里没有「反射的反射」（一次弹射）。
- 半透明条带不写深度，不参与 SSR（见 `strip` 的已知边界）。
- 本 demo 的树是低模叶卡资产，倒影里会显得稀疏 —— 这是资产密度，不是 SSR 的锅。

## ⑧ 构建 / 运行 / 下一课

```bash
tools/jpov/release_demos/ssr-mirror/build_demo.sh             # 出包 + 双平台
tools/jpov/release_demos/ssr-mirror/build_demo.sh --no-export  # 只编

output/release_demos/ssr-mirror/linux/ssr-mirror_demo
output/release_demos/ssr-mirror/linux/ssr-mirror_demo --capture hero.png
output\release_demos\ssr-mirror\windows\ssr-mirror_demo.exe     # 双击
```

资产：`mixamo_male.glb`（0.9 MB，蒙皮）+ `willow_small.glb`（2.1 MB，叶卡树）。

**本机（llvmpipe）实测**：**≈76 ms @1280×720**（N=2 / 220 px）、**≈62 ms @960×540**（波动 ±15%）。

### 下一课

`water`（第二批）—— 水皮有自己独立的 SSR 配置（掠射淡出/拉丝），
与实心 SSR 是两个实例。
