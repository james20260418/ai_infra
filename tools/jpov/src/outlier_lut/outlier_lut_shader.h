// JPOV OutlierLut 着色器 —— 离群点（坏点）修复，单趟全屏后处理
//
// 位置：与 SMAA 同一张桌子（tone map 之后、输出分辨率、2D 之前的后处理链），
// 但**排在 SMAA 之前**：先把坏点修掉，再做抗锯齿（反过来的话 AA 会先把单点坏点
// 抹成一小片半透明灰斑，坏点判据就失效了）。
//
// 一趟做四件事（全部逐像素、无降采样、无金字塔）：
//   ① 取 3×3（8 邻域 + 中心），在 **luma** 上算 9 元中值 med；
//   ② 算 MAD = median(|luma_i − med|)，tol = max(uMadK·1.4826·MAD, uLumaFloor)；
//   ③ 把 9 个 tap「是否离群」压成 9 bit 索引（位序见 outlier_lut_table.h）；
//   ④ 查 512 项 R8 表拿修复强度 α，用**未被标记的邻居**的 B3 加权均值替换中心，
//      out = mix(center, repair, α·uStrength)。
//
// GLSL 版本约束（重要）：**本文件必须留在 #version 330 core**。330 没有位运算
// （`&`/`|`/`<<` 是 GLSL 4.00 才进核心），所以索引是用「累加 2 的幂」算出来的，
// 权重是按奇偶取 2/1 算出来的 —— 不要"顺手"改成位运算，那会在 330 上编译失败。
//
// luma 在 **gamma 空间（tone map 输出的 sRGB 编码值）**上算：坏点是感知现象，
// 「肉眼看见的亮点」才是要修的那个。修复颜色取邻域**原 RGB**（不是逐通道各自修），
// 否则三个通道各取一个邻居会拼出物理上不存在的颜色（彩边）。

#ifndef JPOV_SRC_OUTLIER_LUT_OUTLIER_LUT_SHADER_H_
#define JPOV_SRC_OUTLIER_LUT_OUTLIER_LUT_SHADER_H_

namespace jpov {

// ── 全屏三角形 VS（与 SMAA 同款：gl_VertexID 覆盖 NDC 的超大三角形）──
static const char* kOutlierLutVs = R"glsl(
#version 330 core
out vec2 vTexCoord;
void main() {
    vec2 pos;
    if (gl_VertexID == 0) pos = vec2(-1.0, -1.0);
    else if (gl_VertexID == 1) pos = vec2( 3.0, -1.0);
    else pos = vec2(-1.0,  3.0);
    vTexCoord = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.0, 1.0);
}
)glsl";

// ── 修复 FS ──
// 输入 = tone map 之后的 LDR（sRGB 编码）场景；输出 = 同分辨率 LDR。
static const char* kOutlierLutFs = R"glsl(
#version 330 core
in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D uColorTex;   // LDR 场景（本 pass 之前已写入）
uniform sampler2D uLutTex;     // 512×1 R8 决策表（NEAREST）
uniform vec4 uRtMetrics;       // xy = 1/w, 1/h；zw = w, h
uniform float uMadK;           // MAD 倍数（阈值灵敏度）
uniform float uLumaFloor;      // tol 的绝对下限（防 MAD=0 时全图误判）
uniform float uStrength;       // 全局修复强度 [0,1]

const vec3 kLumaWeights = vec3(0.2126, 0.7152, 0.0722);

// 9 元中值。冒泡排 5 趟后，最大的 5 个已落在 v[4..8] ⇒ v[4] 就是第 5 小（=中值）。
// 参数是值传递（GLSL 的 in 参数是副本），排序不会影响调用方。
float Median9(float v[9]) {
    for (int pass = 0; pass < 5; ++pass) {
        for (int i = 0; i < 8 - pass; ++i) {
            float lo = min(v[i], v[i + 1]);
            float hi = max(v[i], v[i + 1]);
            v[i] = lo;
            v[i + 1] = hi;
        }
    }
    return v[4];
}

void main() {
    vec2 texel = uRtMetrics.xy;

    // taps[0..7] = 8 邻域（顺时针自北），taps[8] = 中心。
    // ⚠️ 这个顺序就是表索引的位序，改它必须同步改 outlier_lut_table.h。
    vec4 taps[9];
    taps[0] = textureLod(uColorTex, vTexCoord + vec2( 0.0,  1.0) * texel, 0.0);
    taps[1] = textureLod(uColorTex, vTexCoord + vec2( 1.0,  1.0) * texel, 0.0);
    taps[2] = textureLod(uColorTex, vTexCoord + vec2( 1.0,  0.0) * texel, 0.0);
    taps[3] = textureLod(uColorTex, vTexCoord + vec2( 1.0, -1.0) * texel, 0.0);
    taps[4] = textureLod(uColorTex, vTexCoord + vec2( 0.0, -1.0) * texel, 0.0);
    taps[5] = textureLod(uColorTex, vTexCoord + vec2(-1.0, -1.0) * texel, 0.0);
    taps[6] = textureLod(uColorTex, vTexCoord + vec2(-1.0,  0.0) * texel, 0.0);
    taps[7] = textureLod(uColorTex, vTexCoord + vec2(-1.0,  1.0) * texel, 0.0);
    taps[8] = textureLod(uColorTex, vTexCoord, 0.0);

    float luma[9];
    for (int i = 0; i < 9; ++i) {
        luma[i] = dot(taps[i].rgb, kLumaWeights);
    }

    float med = Median9(luma);

    float dev[9];
    for (int i = 0; i < 9; ++i) {
        dev[i] = abs(luma[i] - med);
    }
    // MAD：偏差自身的 9 元中值，再乘高斯一致性常数 1.4826 得到 σ 的鲁棒估计。
    // floor 是必须的：平坦区 + 单个坏点时 MAD=0 ⇒ 任何微小差异都会被判离群。
    float mad = Median9(dev);
    float tol = max(uMadK * 1.4826 * mad, uLumaFloor);

    // 索引 = 各 bit 的加权和（330 没有位运算 ⇒ 用累加 2 的幂）。
    int index = 0;
    int bit_value = 1;
    for (int i = 0; i < 8; ++i) {
        if (dev[i] > tol) {
            index += bit_value;
        }
        bit_value *= 2;
    }
    if (dev[8] > tol) {
        index += 256;
    }

    float alpha = texelFetch(uLutTex, ivec2(index, 0), 0).r * uStrength;
    vec4 result = taps[8];
    if (alpha > 0.0) {
        // 修复值：只相信「未被标记」的邻居，权重 = B3 3×3 的边缘权重（北/东/南/西 = 2，对角 = 1）。
        vec3 acc = vec3(0.0);
        float weight_sum = 0.0;
        for (int i = 0; i < 8; ++i) {
            if (dev[i] <= tol) {
                float tap_weight = (i % 2 == 0) ? 2.0 : 1.0;
                acc += taps[i].rgb * tap_weight;
                weight_sum += tap_weight;
            }
        }
        if (weight_sum > 0.0) {
            result = vec4(mix(taps[8].rgb, acc / weight_sum, alpha), taps[8].a);
        }
    }
    FragColor = result;
}
)glsl";

}  // namespace jpov

#endif  // JPOV_SRC_OUTLIER_LUT_OUTLIER_LUT_SHADER_H_
