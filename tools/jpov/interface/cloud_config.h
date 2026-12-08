// 云海「人类可读」配置 —— 艺术层，用户只碰这一份（与 water_config.h 同构）。
//
// 分层（2026-12-08 Danis 定，照水体那套）：
//   CloudSeaConfig（本文件，8~10 个旋钮）
//        │  BuildCloudSea()（本文件，纯 CPU / 可单测 / 只在配置或时间变化时算）
//        ▼
//   ParticleCloudCommand（粒子列表 + σ/侵蚀/特征尺度 + 积分器）
//        │  每帧只上传 command（渲染侧见 src/skydome/particle_cloud_renderer.h）
//        ▼
//   GLSL（解析核 + 噪音边 / 逐点 march；BSM 可选）
//
// 为什么"云 = 粒子布局 + 介质参数"而不是"一张 3D 纹理"：
//   本项目的云是 **volumetric impostor**（每个粒子 = 一个云盒，盒内连续密度场）。
//   所以"云量/云型"落在**布局**上（几个团、多大、多高），"厚薄/透光"落在**介质**上
//   （σ_t、密度倍率），"花椰菜/丝缕"落在**形状噪声**上（特征尺度、侵蚀）。
//
// 三条语义约定（与水体一致的踩坑经验）：
//  ① 风向 = **吹向**（不是气象"来向"）；面板给"来向"时在这一层转一次。
//  ② coverage 是**屏幕外的世界量**（云的占地面积比），不是"画面上有多少白"。
//  ③ 随机性：`seed` 每份配置一个；用**按索引哈希**而不是流式 RNG ——
//     改一个参数不会把其余云的种子整体挪位（可复现、可缓存）。
//
// 与渲染器的契约：
//   · 粒子数 > 16 时 BSM 自动关闭（CloudBsm 只支持 16 个盒子），readout 会标出来；
//   · integrator 默认 kAnalyticCore（便宜 3.5×，画质同档）；要 A/B 可切 kMarch。

#ifndef JPOV_INTERFACE_CLOUD_CONFIG_H_
#define JPOV_INTERFACE_CLOUD_CONFIG_H_

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "tools/jpov/interface/render_command.h"

namespace jpov {
namespace cloud {

// 云型：只决定**默认倾向**（高度剖面 / 厚度 / 侵蚀 / 亮度），
// 用户仍然可以逐项覆盖 —— 和 UE5 的"云型只是 4 个 height profile"同一个思路。
enum class CloudType : int {
    kCumulus = 0,        // 积云：平底 + 圆顶，厚，边缘花椰菜
    kStratocumulus = 1,  // 层积云：扁片成海，顶部波浪起伏
    kAltocumulus = 2,    // 高积云：中等厚度、带状
    kCirrus = 3,         // 卷云：极薄、丝缕、高
};

inline const char* CloudTypeName(CloudType t) {
    switch (t) {
        case CloudType::kCumulus:
            return "cumulus";
        case CloudType::kStratocumulus:
            return "stratocumulus";
        case CloudType::kAltocumulus:
            return "altocumulus";
        case CloudType::kCirrus:
            return "cirrus";
    }
    return "?";
}

// 一份"云海"。默认值是"层积云云海"（最像 Danis 给的片状样例）。
struct CloudSeaConfig {
    // ── ① 云层在哪、多厚 ────────────────────────────────────────────
    CloudType type = CloudType::kStratocumulus;
    float altitude_m = 2200.0f;     // 云底高度（米，y-up）
    float thickness_m = 700.0f;     // 层厚（米）—— 决定"云有多厚"和垂直剖面
    float coverage = 0.55f;         // 云量 0..1（世界占地面积比）

    // ── ② 介质（决定"多实/多透"）────────────────────────────────────
    // σ_t（1/m，density=1 时）。云 0.01~0.06/m；卷云 0.004~0.012。
    float extinction_1pm = 0.024f;
    float density = 1.0f;           // 密度倍率（0.2~1.5）

    // ── ③ 形状（决定"像不像云"）─────────────────────────────────────
    float feature_scale_m = 900.0f;  // 单个云团的特征半宽（米）
    float erosion = 0.72f;           // 0..1 侵蚀：越大边缘越碎、内部明暗越丰富
    float verticality = 0.45f;       // 高/宽比：0.1 扁盘（层云）… 0.9 塔（积云）
    float brightness = 1.35f;        // 层亮度（受光面总体曝光）

    // ── ④ 风（布局层，不是 shader 层）──────────────────────────────
    float wind_speed_ms = 9.0f;      // 10 m 高处风速
    float wind_dir_deg = 90.0f;      // **吹向**（0 = +x，90 = +z）

    // ── ⑤ 分层（云海不能是一条带）────────────────────────────────
    // 分层：**不同高度的云层**（层积云甲板 + 高积云/卷云），不是一个层里的抖动。
    // 从低机位看，同一高度层的云永远落在同一条仰角带上（物理如此）；
    // 要打破"一条横弧"，只能真的叠不同高度的层。
    int layer_count = 2;              // 1 = 单层；2~3 = 叠层
    float layer_altitude_step_m = 0.0f;  // 层间高度差（米）；0 = 都放在 altitude 上
    float layer_spread = 0.35f;       // 同层内的垂直抖动（× thickness）

    // ── ⑥ 各向异性（卷云丝缕）─────────────────────────────────────
    float aniso = 1.0f;         // >1 = 沿风向拉长噪声（卷云 3~6；其它 1）

    // ── ⑦ 分布 ────────────────────────────────────────────────────
    float field_near_m = 6000.0f;     // 云场最近距离（米）
    float field_radius_m = 16000.0f;  // 云场最远距离（米）—— 铺到多远
    // 云场方位（**世界**）：360 = 铺满整圈；作者常把云只放在镜头对着的那一侧。
    float field_center_az_deg = 0.0f;
    float field_spread_deg = 360.0f;
    int max_puffs = 28;               // 上限（>16 会自动关 BSM）
    uint32_t seed = 0;                // 每份配置一个（可复现）
};

// 质量档：只影响**渲染成本**，不改变外观语义（和 WaterQuality 一样）。
struct CloudQuality {
    int view_steps = 96;             // 视线采样数（解析核按 /4 用 24 步）
    bool bsm = false;                // 光空间阴影（≤16 个盒子；云海尺度下默认关）
};

// 只读摘要：给面板/日志核对"配置到底生成了什么"（与 WaterReadout 同义）。
struct CloudReadout {
    int puffs = 0;
    float coverage_actual = 0.0f;    // 实际被云覆盖的方位比例
    float layer_top_m = 0.0f;
    bool bsm_active = false;         // 粒子 ≤16 且 quality.bsm
    uint32_t seed = 0;
};

// ── 随机：按索引哈希（不随参数变化整体挪位）────────────────────────────
inline uint32_t CloudHash(uint32_t seed, uint32_t i) {
    uint32_t x = seed * 747796405u + i * 2891336453u;
    x ^= x >> 17;
    x *= 0xed5ad4bbu;
    x ^= x >> 11;
    x *= 0xac4c1b51u;
    x ^= x >> 15;
    return x;
}
inline float CloudRand01(uint32_t seed, uint32_t i) {
    return static_cast<float>(CloudHash(seed, i) & 0xFFFFFFu) /
           static_cast<float>(0x1000000);
}
inline float CloudRandRange(uint32_t seed, uint32_t i, float lo, float hi) {
    return lo + (hi - lo) * CloudRand01(seed, i);
}

// 2D 值噪声（σ=1 的平滑插值）：云量/云型在**世界平面**上要有大尺度结构，
// 否则"云量 0.6"会变成均匀撒点（这是"不自然"的第一大来源）。
inline float CloudValueNoise2(float x, float z, uint32_t seed) {
    const float fx = std::floor(x);
    const float fz = std::floor(z);
    const int ix = static_cast<int>(fx);
    const int iz = static_cast<int>(fz);
    float tx = x - fx;
    float tz = z - fz;
    tx = tx * tx * (3.0f - 2.0f * tx);
    tz = tz * tz * (3.0f - 2.0f * tz);
    auto at = [seed](int a, int b) {
        const uint32_t h = CloudHash(seed, static_cast<uint32_t>(a * 73856093) ^
                                               static_cast<uint32_t>(b * 19349663));
        return static_cast<float>(h & 0xFFFFFFu) / static_cast<float>(0x1000000);
    };
    const float n00 = at(ix, iz);
    const float n10 = at(ix + 1, iz);
    const float n01 = at(ix, iz + 1);
    const float n11 = at(ix + 1, iz + 1);
    const float a = n00 + (n10 - n00) * tx;
    const float b = n01 + (n11 - n01) * tx;
    return a + (b - a) * tz;
}

// 云型 → 默认倾向（用户没显式改的字段用它补齐；改了就尊重用户的）。
inline void ApplyCloudTypeDefaults(CloudSeaConfig* cfg) {
    switch (cfg->type) {
        case CloudType::kCumulus:
            cfg->thickness_m = std::max(cfg->thickness_m, 900.0f);
            cfg->verticality = std::max(cfg->verticality, 0.72f);
            cfg->erosion = std::max(cfg->erosion, 0.78f);
            cfg->extinction_1pm = std::max(cfg->extinction_1pm, 0.028f);
            break;
        case CloudType::kStratocumulus:
            cfg->thickness_m = std::min(cfg->thickness_m, 420.0f);
            cfg->verticality = std::min(cfg->verticality, 0.28f);
            cfg->erosion = std::min(cfg->erosion, 0.55f);
            break;
        case CloudType::kAltocumulus:
            cfg->thickness_m = std::min(cfg->thickness_m, 500.0f);
            cfg->verticality = std::min(cfg->verticality, 0.35f);
            cfg->erosion = std::min(cfg->erosion, 0.60f);
            break;
        case CloudType::kCirrus:
            cfg->thickness_m = std::min(cfg->thickness_m, 220.0f);
            cfg->verticality = std::min(cfg->verticality, 0.12f);
            cfg->erosion = std::min(cfg->erosion, 0.50f);
            cfg->extinction_1pm = std::min(cfg->extinction_1pm, 0.012f);
            cfg->density = std::min(cfg->density, 0.55f);
            break;
    }
}

// ── 布局（"模拟装置"）：把配置变成一批云盒 ───────────────────────────────
//
// 做法：在云场圆盘上按**极坐标抖动网格**撒候选点，用 2D 噪声做"云量掩膜"，
// 只保留掩膜高于阈值的位置；每个保留点长出一个云盒，尺寸/高度/密度带抖动。
// 风只做**平流**（整场随时间平移），形状本身不随风变形 —— 与"静态布局 + 时移"一致。
inline void BuildCloudSea(const CloudSeaConfig& cfg_in, const CloudQuality& quality,
                          double time_s, ParticleCloudCommand* out /*output*/,
                          CloudReadout* readout /*output*/) {
    CloudSeaConfig cfg = cfg_in;
    ApplyCloudTypeDefaults(&cfg);
    cfg.coverage = std::clamp(cfg.coverage, 0.0f, 0.98f);
    cfg.thickness_m = std::max(cfg.thickness_m, 40.0f);
    cfg.feature_scale_m = std::max(cfg.feature_scale_m, 40.0f);
    cfg.field_radius_m = std::max(cfg.field_radius_m, 2000.0f);
    cfg.max_puffs = std::clamp(cfg.max_puffs, 1, 64);

    out->shape = CloudParticleShape::kVolumeBox;
    out->integrator = CloudIntegrator::kAnalyticCore;
    out->sigma = cfg.extinction_1pm;
    out->view_steps = std::max(quality.view_steps, 16);
    out->noise_amp = std::clamp(cfg.erosion, 0.0f, 1.0f);
    out->brightness = std::max(cfg.brightness, 0.0f);
    // 特征尺度：CloudVolumeDensity 里的 feature_m 是"噪声基频"，取云的 ~1/3
    // 才会出花椰菜（等于云团尺寸会让整朵均匀，太小则变成噪点）。
    out->feature_m = std::max(cfg.feature_scale_m * 0.33f, 20.0f);
    out->particles.clear();

    // 风向（吹向）→ 世界方向（aniso 与平流共用这一份）。
    const float wr0 = cfg.wind_dir_deg * 3.14159265358979323846f / 180.0f;
    const float wr = wr0;
    const float wx = std::cos(wr);
    const float wz = std::sin(wr);
    // 各向异性沿**风向**拉长（卷云丝缕的方向就是风的方向）。
    out->aniso = std::max(cfg.aniso, 1.0f);
    out->aniso_dir = Vec3f(wx, 0.0f, wz);
    const float drift_x = wx * cfg.wind_speed_ms * static_cast<float>(time_s);
    const float drift_z = wz * cfg.wind_speed_ms * static_cast<float>(time_s);

    // 候选点：极坐标抖动网格。ring 数随 max_puffs 走，保证密度可控。
    // 候选点要比目标粒子多 ~3 倍：云量掩膜才是"筛选"，不是"决定数量"。
    const int rings = std::clamp(static_cast<int>(std::sqrt(
                                     static_cast<float>(cfg.max_puffs)) * 2.0f), 4, 14);
    const int per_ring = std::max(6, cfg.max_puffs * 3 / rings + 2);
    const float mask_scale = 1.0f / (cfg.field_radius_m * 0.55f);  // 噪声频率

    int puffs = 0;
    int kept_sectors = 0;
    int total_sectors = 0;
    for (int r = 0; r < rings && puffs < cfg.max_puffs; ++r) {
        // 距离**对数均匀**：云海要一直退到地平线，等距圆环会让近处空一大片。
        const float t = (static_cast<float>(r) + 0.55f) / static_cast<float>(rings);
        const float near_m = std::clamp(cfg.field_near_m, 500.0f,
                                        cfg.field_radius_m * 0.9f);
        const float radius = near_m * std::pow(cfg.field_radius_m / near_m, t);
        for (int k = 0; k < per_ring && puffs < cfg.max_puffs; ++k) {
            const uint32_t idx = static_cast<uint32_t>(r * 131 + k * 17);
            // 方位：先取云场中心 ± 张角，再按候选索引抖动。
            const float half_spread =
                0.5f * std::clamp(cfg.field_spread_deg, 1.0f, 360.0f) *
                3.14159265358979323846f / 180.0f;
            const float az_center = cfg.field_center_az_deg *
                                    3.14159265358979323846f / 180.0f;
            const float az_j = CloudRandRange(cfg.seed, idx + 1, -0.35f, 0.35f);
            const float az = az_center + half_spread *
                             (-1.0f + 2.0f * ((static_cast<float>(k) + 0.5f +
                                               az_j) / static_cast<float>(per_ring)));
            const float rr = radius * CloudRandRange(cfg.seed, idx + 2, 0.86f, 1.14f);
            float px = std::cos(az) * rr - drift_x;
            float pz = std::sin(az) * rr - drift_z;

            // 云量掩膜：两层噪声（大尺度云团 + 中尺度缝隙）。
            const float n_big = CloudValueNoise2(px * mask_scale, pz * mask_scale,
                                                 cfg.seed);
            const float n_mid = CloudValueNoise2(px * mask_scale * 3.1f + 19.0f,
                                                 pz * mask_scale * 3.1f - 7.0f,
                                                 cfg.seed + 1u);
            const float mask = 0.68f * n_big + 0.32f * n_mid;
            ++total_sectors;
            // 掩膜归一化到 [0,1]（值噪声的实测分布 ≈ 0.18~0.82），
            // 阈值 = 1-coverage ⇒ **保留比例 ≈ coverage**（这才是"云量"的语义）。
            const float mask_norm =
                std::clamp((mask - 0.18f) / 0.64f, 0.0f, 1.0f);
            if (mask_norm < 1.0f - std::clamp(cfg.coverage, 0.0f, 0.98f)) {
                continue;
            }
            ++kept_sectors;

            // 子层：把云分到 N 层，每层有自己的高度中心 ⇒ 不再是"一条横弧"。
            const int layers = std::clamp(cfg.layer_count, 1, 6);
            const int layer = static_cast<int>(CloudHash(cfg.seed, idx + 20) %
                                               static_cast<uint32_t>(layers));
            const float layer_t = (layers > 1)
                                      ? (static_cast<float>(layer) /
                                             static_cast<float>(layers - 1) - 0.5f)
                                      : 0.0f;
            const float layer_y = cfg.altitude_m + cfg.thickness_m * 0.5f +
                                  layer_t * cfg.layer_altitude_step_m;

            const float size_j = CloudRandRange(cfg.seed, idx + 3, 0.55f, 1.75f);
            // 云团尺寸按距离缩放：feature_scale 是"12 km 处"的参考尺度，
            // 远了按比例放大 ⇒ 画面上角尺寸稳定（云海才有"一直铺到地平线"的观感）。
            const float dist_scale = std::clamp(radius / 12000.0f, 0.45f, 2.0f);
            const float half_w = cfg.feature_scale_m * size_j * dist_scale *
                                 (1.0f + 0.55f * (n_big - 0.5f));
            // 垂直尺寸跟**层厚**走，不跟距离放大：远云的角尺寸靠水平放大就行，
            // 垂直也放大会把整层变成一坨"巨型馒头"（实测：层积云海变成一朵透镜云）。
            const float half_h = std::max(cfg.thickness_m * 0.5f *
                                              CloudRandRange(cfg.seed, idx + 8, 0.75f, 1.15f),
                                          30.0f);
            const float y_j = CloudRandRange(cfg.seed, idx + 4,
                                             -std::clamp(cfg.layer_spread, 0.0f, 1.5f),
                                             std::clamp(cfg.layer_spread, 0.0f, 1.5f));

            CloudParticle p;
            p.center = {px, layer_y + cfg.thickness_m * y_j, pz};
            p.radii = {half_w,
                       half_h,
                       half_w * CloudRandRange(cfg.seed, idx + 5, 0.82f, 1.18f)};
            p.density = cfg.density * CloudRandRange(cfg.seed, idx + 6, 0.82f, 1.08f) *
                        (0.85f + 0.30f * (n_mid - 0.5f));
            p.seed = CloudRand01(cfg.seed, idx + 7) * 97.0f;
            // 形状变体（体积档用 yaw/tilt 当两个变体旋钮，见 renderer 的 ShapeSeed/ShapeAmp）。
            // 这一条是"不要复制粘贴"的关键：不加的话同帧所有云长得一模一样。
            p.yaw = CloudRandRange(cfg.seed, idx + 9, 0.0f, 6.2831853f);
            p.tilt = CloudRandRange(cfg.seed, idx + 10, -0.5f, 0.5f);
            p.sun_visibility = 1.0f;   // 由 demo/调用方用 CPU 预计算覆盖
            out->particles.push_back(p);
            ++puffs;
        }
    }

    out->use_bsm = quality.bsm && out->particles.size() <= 16u;
    // 云海尺度下 BSM 的光空间图太粗（texel≈extent/256），粒子数一多更糟。
    if (out->particles.size() > 16u) {
        out->use_bsm = false;
    }

    if (readout != nullptr) {
        readout->puffs = static_cast<int>(out->particles.size());
        readout->coverage_actual = (total_sectors > 0)
                                       ? static_cast<float>(kept_sectors) /
                                             static_cast<float>(total_sectors)
                                       : 0.0f;
        readout->layer_top_m = cfg.altitude_m + cfg.thickness_m;
        readout->bsm_active = out->use_bsm;
        readout->seed = cfg.seed;
    }
}

}  // namespace cloud
}  // namespace jpov

#endif  // JPOV_INTERFACE_CLOUD_CONFIG_H_
