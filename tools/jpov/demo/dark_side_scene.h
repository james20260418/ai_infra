// JPOV dark_side viewer — 场景装配（header-only）
//
// 用途：一个专门验收「一般光源照不到」场景下 AO（SSAO / HBAO / GTAO）效果的
// 最小场景。布局沿用 skylight viewer 的标定场（三方块 + 灰地面 + 桌子/橡树 +
// 蓝人），另加一个巨大的**倒 L 遮挡体**（顶盖 + 一面墙）把太阳挡住：
//   · 顶盖：28×0.5×28 m 的板，下表面 y = 7 m，盖住整个标定场；
//   · 墙  ：后墙（z = −14 m），14×3.5×0.25 m 的半高墙，与顶盖咬合成倒 L。
// 太阳由 SkyDegrees 推导（默认仰角 45°/方位 45°），其直射光被顶盖 + 墙挡住，
// 场景对象只剩 ambient（单色 —— 本查看器**不开**三色环境光，见 app 里的
// MakeSkyLighting(..., false)），AO 的加减明暗因此能直接看出来。
//
// 几何/材质：顶盖与墙用各自独立的 MeshData::MakeBox 半尺寸建（本文件里），
// 其余布局/材质/天光推导全部复用 skylight_scene.h（同一份三方块与 BoxCenter）。

#ifndef JPOV_DEMO_DARK_SIDE_SCENE_H_
#define JPOV_DEMO_DARK_SIDE_SCENE_H_

#include "tools/jpov/include/jpov/jpov.h"

namespace jpov_dark_side {

// ── 倒 L 遮挡体（顶盖 + 后墙）──
// 顶盖：中心 (0, kRoofCenterY, 0)，半尺寸 (14, 0.25, 14) ⇒ 下表面 y = 7 m。
// 墙  ：中心 (0, kWallCenterY, kWallCenterZ)，半尺寸 (14, 3.5, 0.25) ⇒ 顶到 y = 7 m。
inline constexpr float kRoofHalfX = 14.0f;
inline constexpr float kRoofHalfY = 0.25f;
inline constexpr float kRoofHalfZ = 14.0f;
inline constexpr float kRoofUndersideY = 7.0f;
inline constexpr float kRoofCenterY = kRoofUndersideY + kRoofHalfY;

inline constexpr float kWallHalfX = kRoofHalfX;
inline constexpr float kWallHalfY = 0.5f * kRoofUndersideY;
inline constexpr float kWallHalfZ = 0.25f;
inline constexpr float kWallCenterY = kWallHalfY;
inline constexpr float kWallCenterZ = -kRoofHalfZ;

// 顶盖 / 墙的网格（MeshData::MakeBox 收的是**半**尺寸）。
inline jpov::MeshData MakeRoofMesh() {
    return jpov::MeshData::MakeBox(kRoofHalfX, kRoofHalfY, kRoofHalfZ);
}
inline jpov::MeshData MakeWallMesh() {
    return jpov::MeshData::MakeBox(kWallHalfX, kWallHalfY, kWallHalfZ);
}

// 中性灰、高粗糙（非金属）：只吃 ambient，颜色差异不干扰 AO 的明暗判读。
inline jpov::PBRMaterial RoofMaterial() {
    return jpov::PBRMaterial::SolidColorMR(
        /*color*/ {0.22f, 0.22f, 0.24f, 1.0f},
        /*metallic*/ 0.0f,
        /*roughness*/ 0.9f);
}
inline jpov::PBRMaterial WallMaterial() {
    return jpov::PBRMaterial::SolidColorMR(
        /*color*/ {0.30f, 0.29f, 0.27f, 1.0f},
        /*metallic*/ 0.0f,
        /*roughness*/ 0.9f);
}

}  // namespace jpov_dark_side

#endif  // JPOV_DEMO_DARK_SIDE_SCENE_H_
