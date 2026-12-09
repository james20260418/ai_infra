// JPOV 云布局 —— 把「一层云的产品配置」变成一批体积云盒（纯 CPU、GL-free）
//
// 这一层只做**摆放**：几个云盒、多大、多高、多密。云的形状/光照在
// src/skydome/cloud_volume_glsl.h 与 cloud_renderer.cc 里，二者共用这里的
// CloudPuff（盒中心/半径/密度/朝向/种子）。
//
// 三条语义约定（与 interface/render_command.h 的 CloudLayer 一致）：
//   ① wind_dir_deg 是**吹向**（0=+x，90=+z），不是气象「来向」；
//   ② coverage 是**世界占地面积比**（云场里被云覆盖的比例），不是画面白度；
//   ③ 时间只影响**平流**：整场沿风向平移，形状本身不随时间变形。
//
// 为什么时间要回绕（长跑不秃）：
//   风 9 m/s 跑一小时 = 32 km，而云场默认半径 16 km。不做回绕的话云的
//   世界坐标会一路飘出云场，演示开半小时后天空就空了。这里在**风轴**上
//   把位置按 [-R, R] 取模，并让云量掩膜用**周期值噪声**（周期 = 2R）——
//   于是云盒跨过边界时掩膜、尺寸、密度都逐位相同，只是从远端换到近端，
//   视觉上等价于「无限云海从地平线另一侧补进来」。
//   注意：回绕是**风轴上的矩形瓦片**（u 取模、横风坐标原样），不是圆盘，
//   所以瓦片角点的云盒半径可以到 ~1.5×field_radius；远场裁剪由 max_distance_m 兜底。
//
// 注意：Builder 每帧从 (配置, 时间) 重新生成，不持有跨帧状态 ⇒ 可复现、
// 可单测，也不会因为掉帧累积误差。

#ifndef JPOV_SRC_SKYDOME_CLOUD_LAYOUT_H_
#define JPOV_SRC_SKYDOME_CLOUD_LAYOUT_H_

#include <cstdint>
#include <vector>

#include "tools/jpov/interface/render_command.h"

namespace jpov {

// 一个体积云盒。渲染侧逐实例上传；布局侧只关心几何与密度。
struct CloudPuff {
    Vec3f center;
    Vec3f radii;
    float density = 1.0f;      // 在 CloudMedium::density 之上的逐团抖动
    float yaw = 0.0f;          // 绕 Y 旋转（形状变体）
    float tilt = 0.0f;         // 绕 X 旋转（形状变体）
    float seed = 0.0f;         // 噪声域偏移（每朵不同）
    float sun_visibility = 1.0f;  // CPU 预计算的云间遮挡（渲染侧填）
};

// 单层的云盒上限。成本 ∝ 云盒数 × 覆盖像素；24 是 llvmpipe 上的实测甜点。
inline constexpr int kMaxCloudPuffsPerLayer = 40;

// 坐标抖动网格的候选倍数：候选点要比目标多，覆盖率掩膜才是「筛选」。
inline constexpr int kCloudCandidateMultiplier = 3;

// 把一层云按 (配置, 时间) 生成为云盒列表。
// out 会被清空；数量上限 kMaxCloudPuffsPerLayer。
// Pre-condition: out != nullptr；layer 的字段已通过 Renderer 的 CHECK。
void BuildCloudPuffs(const CloudLayer& layer,
                     uint32_t seed,
                     double time_s,
                     std::vector<CloudPuff>* out /*output*/);

}  // namespace jpov

#endif  // JPOV_SRC_SKYDOME_CLOUD_LAYOUT_H_
