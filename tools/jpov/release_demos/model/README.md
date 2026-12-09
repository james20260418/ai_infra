# model — 把外部 glTF 放进引擎，会踩哪三件事？

> 前置：[`lighting`](../lighting/README.md)（PBR 材质与阴影）  
> 下一课：[`ssr-mirror`](../ssr-mirror/README.md)（环境反射）· [`skinning`](../skinning/README.md)（骨骼动画）

## ① 这个 demo 回答什么问题

外部资产（.glb / .gltf）进引擎时，最容易出问题的不是几何，而是**材质通道、包围盒、单位**。
这个 demo 同时展示这三件事，并且让它们可以被**逐个切换观察**。

## ② 画面里有什么

| 演员 | 来源 | 为什么这么摆 |
|---|---|---|
| 投石机 | `samples/catapult/catapult.glb`（3.0 MB，单 primitive） | 细节多、颜色单一，材质通道变化最明显 |
| 钱包 | `samples/wallet/tripo_wallet.glb`（0.8 MB） | 小尺寸资产，用来对照"包围盒自适应" |
| 0.5 m 地面网格 | 程序化合并 mesh（84 个三角形，**一次 draw**） | 不看数字，直接用格子量模型 — 0.5 m 一格 |

相机每次换模型都按 `bounds` 重新自适应（对角线 × 1.15），所以"大模型不裁、小模型不糊"。

## ③ 核心 20 行在哪

1. **单位**：`LoadModel()` 里的

```cpp
jpov::GltfLoadOptions options;
options.unit_meters = (state_.unit_index == 0) ? spec.authored_unit_m
                                               : ((state_.unit_index == 1) ? 0.01f : 1.0f);
model_ = LoadGltf(asset_dir_ + spec.path, options);
```

`0` = 按文件自述（glTF 规范默认米）。读错的后果不是报错，而是模型大/小 100 倍。

2. **材质通道**：`DrawModel()`（标了 `★ 本 demo 的核心就这 8 行`）

```cpp
for (const jpov::GltfPrimitive& prim : model_.primitives) {
    const jpov::PBRMaterial material =
        ApplyMode(prim.material, static_cast<MaterialMode>(state_.material_mode));
    cmds->DrawObject3D(prim.mesh_id, material, center_, {0,1,0}, {0,0,1}, state_.scale_mul);
}
```

多材质资产 = **多个 primitive**，每个 primitive 自带一份材质；想单看某个通道就复制材质、
关掉其它通道（资产本身不动）。

## ④ 动手改一改

1. **切「长度单位 → cm → mm」**：同一个文件瞬间变成 1/100 / 1/1000 大小，网格上一目了然。
   （真实资产单位写错就长这样 —— 引擎不会替你猜。）
2. **切「材质档：原始 → 仅底色 → 金属 → 粗糙」**：
   仅底色看颜色、金属看高光、粗糙看**法线贴图**的明暗细节。
3. **关掉「1 m 网格」**：模型还在，但你立刻失去"它到底多大"的参照 —— 这就是为什么
   hero 图/归档图里网格是有意义的，不是装饰。

## ⑤ 参数表

| 面板名 | 实现字段 | 范围 | 默认 | 物理含义 |
|---|---|---|---|---|
| 模型 | `state_.model_index` | 投石机 / 钱包 | 投石机 | 换资产（触发重新加载 + 相机自适应） |
| 长度单位 | `GltfLoadOptions::unit_meters` | 自述 / 0.01 / 0.001 | 自述 | 源文件一个单位等于多少米（米 / 厘米 / 毫米） |
| 材质档 | `MaterialMode` | 原始/仅底色/金属/粗糙 | 原始 | 只改材质副本，不改资产 |
| 模型缩放 | `state_.scale_mul` | 0.1–10 | 1.0 | 显示缩放（不改变"单位"语义） |
| 太阳仰角 | `SkyParams::sun_dir` | 2–80° | 42° | 直射光方向 |
| 环境镜面 | `EnvSpecular` | 0–2 | 0.6 | 天光探针强度（0 = 关） |
| 0.5 m 网格 | `state_.grid_on` | 开/关 | 开 | 0.5 m 参考格（21×21 条） |

## ⑥ 看到 X 说明 Y

| 现象 | 原因 |
|---|---|
| 模型黑成一片 | 材质缺 baseColor 且 `metallic=1`（金属没有环境可反射就是黑的）；切「仅底色」确认 |
| 模型只有 1/100 大 | `unit_meters` 把 cm 当成了米 |
| 纹理花掉 / 方向不对 | 资产用了非 sRGB 的 baseColor，或法线贴图是 DirectX 约定（引擎按 glTF/OpenGL 约定） |
| 相机钻进了模型 | 资产的 `bounds` 不覆盖全部顶点（loader 的 bounds 由顶点算，不会错 —— 多半是换模型时没重新自适应） |
| 看不到网格 | 网格 2 cm 厚、抬离地面 2 cm；相机贴地（phi≈0）时会看不见 |

## ⑦ 已知边界（引擎级，不是本 demo 的锅）

- `LoadGltf` **不读动画通道**（glTF `animations`）；动画请走 FBX（见 `skinning` 课）。
- 没有"材质通道可视化"专用 shader：本 demo 用「复制材质 + 关通道」表达，
  法线的可视化只能间接看（拉粗糙度档）。
- 一个 glTF 有多个 mesh/node 时会各自成为 primitive，**摆放是整体**的（同一个 center/up/front）。
- `unit_meters` 只影响长度换算，不改法线/贴图坐标。

## ⑧ 下一课

- 反射：`ssr-mirror`（四种地面对比）
- 蒙皮与动画：`skinning`（批 3）
- 设计文档：`tools/jpov/docs/jpov_model_viewer_arch.md`（viewer 侧架构）

## 构建 / 运行

```bash
tools/jpov/release_demos/model/build_demo.sh
tools/jpov/release_demos/model/build_demo.sh --no-export

output/release_demos/model/linux/model_demo --capture hero.png
output/release_demos/model/linux/model_demo --ui-capture ui.png
output/release_demos/model/linux/model_demo --selfcheck
```

- 资产：3.8 MB（≤5 MB 预算）。
- 本机（llvmpipe）实测：默认档 **≈39 ms @ 1280×720**。
