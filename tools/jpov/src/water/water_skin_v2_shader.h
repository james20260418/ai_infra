// JPOV 水皮 V2（单像素多法线采样）—— GLSL
//
// 设计：docs/jpov_water_skin_v2_design.md。**2026-11-26 验收通过，样貌固定**：
//
//     水皮 V2 = 一个公式 + 每像素 S 个法线采样 + 两个截断旋钮
//
// ┌─ 链路（从上到下就是一次着色）──────────────────────────────────────────────┐
// │ ① ResolveSurfaceV2   几何，**永不 discard**，唯一真状态                       │
// │     · 视线 → rd；**地平线钳位**（|rd.y| < 1 px 拉到水面一侧，天际线那一行不漏）│
// │     · 波浪求交 t + 中心法线 N + 足迹 footprint（含谱截断）                    │
// │ ② RejectOccludedV2   唯一 discard 点                                         │
// │     · !hit / !wave_ok / 场景更近 / **钳位像素：这一像素有几何就 discard**      │
// │ ③ ShadeAboveV2 | ShadeBelowV2   S 个样本**各自着色**再平均，EmitWBO          │
// │     · 样本位置：中心交点 + 椭圆足迹内的 Hammersley 抖动（面积均匀、静态确定）  │
// │     · 法线：对样本 xz 调 WaveNormalAtXZ（解析梯度，与几何同一份谱）            │
// └──────────────────────────────────────────────────────────────────────────┘
//
// ┌─ 两个旋钮（WaterWaves）──────────────────────────────────────────────────┐
// │ v2_sample_count          S ∈ [1,16]，默认 4（实测 S≥4 已收敛）              │
// │ v2_truncate_px_main      主波截断乘数，默认 **0 = 不截断**                   │
// │ v2_truncate_px_detail    细节波截断乘数，默认 **1 = 走 V1 那条 3~8 px 线**    │
// │ v2_env_lod               探针模糊（env LOD ← 方差）；false = LOD 恒 0            │
// │ v2_m1 / v2_m2 / v2_m3    未解析斜率的三条通道（默认 开/开/关，见下）             │
// │ 语义：`3T ~ 8T px`；T=1 与 V1 同一条线（乘 1.0 精确 ⇒ 可与 V1 逐字节对比）。   │
// │ 为什么分开：主波管几何/剪影，细节波只进法线 —— 实测**噪点元凶是细节波**。      │
// │ 为什么主波默认不截断：截掉主波会把远处的"骨架"拿掉（变平），而它并不产生噪点。  │
// │ 方差份额（与 V1 的分工一致，别合并）：                                          │
// │   σ²（各向同性迹/2）  → F_eff（⇒ α / 透射率）                                  │
// │   var_p（视线投影）   → env_lod（反射方向在该方位内摆动；各向同性会低估 2~4×）  │
// │   M1 的 a2            → 盘角² + uSunFootprint·footprint_a2 + 2·normal_var_px    │
// │                          （V1 同式，cap 0.25）                                  │
// │ 太阳 a2 **不能**吃 MSS：MSS 是与距离无关的常数（8 m/s 时 σ²≈0.03），加进 lobe   │
// │ 会让半角恒 ~14°、近场一片糊；V1 的注释里也写死了"不再叠加解析 σ_slope"。         │
// └──────────────────────────────────────────────────────────────────────────┘
//
// ⭐ 与 V1（water_skin_shader.h）的关系：**独立的一整份 pass**（自己的 renderer /
//    program / WBO 附件），V1 一行不改、逐字节保留，靠 `WaterWaves::v2` 二选一。
//    差别只有一条：V1 用「1 个法线 + 若干二阶补偿量」去近似面积分，V2 **直接采样**。
//    相对 V1 的净变化：
//      · 不再有：`far` 二分流、`var_p_mean` 与 `var_p` 两份投影的冗余（V2 各留一个）、
//        `dFdx` 项直接进 a2 的写法（改由 M1 统一管）；
//      · 仍然有（而且必须）：`footprint_a2` / `normal_var_px`（M1）、`env_lod` 及其仰角上限、
//        `a2` 的 0.25 兜底 —— 这些在 V1 里就被证明是对的，照抄；
//      · 新增：M2 多散射对账（含环境反射）、M3 glints、CSM 阴影、两个截断旋钮、S 个样本。
//
// ⭐ 导数纪律（2026-11-26 修正）：V2 **有** dFdx（M1 的 footprint_a2 / normal_var_px），
//    但它们**只出现在 ResolveSurfaceV2 里**——那里没有任何 discard，控制流必然一致。
//    历史教训「导数必须先于 discard」因此变成结构性约束：全 pass 只有
//    `RejectOccludedV2` 一个 discard 点，且在 ResolveSurfaceV2 之后。
//    （唯一残留的隐式导数是 `texture(uSceneDepth, …)` 的 LOD 选择，深度图 NEAREST 无 mip。）
//
// ⭐ MSS（Cox–Munk 短波）**不在波表里** ⇒ 永远不可采样，作为 σ 偏置保留，
//    参与反射率 F、太阳 lobe 宽度、探针 LOD 三处（见 docs §7）。
//
// ⭐ 三条必须写死的纪律（docs §6.1）：
//    ① 不能平均法向再着色一次：mean(Shade(N_i)) ≠ Shade(mean(N_i))；
//    ② 不能平均 env 再乘平均 F：mean(F_i·E_i) ≠ mean(E_i)·mean(F_i)；
//    ③ C 与 alpha 必须用同一批样本（反射/透射的能量账才守恒）。
//
// ⭐ 采样点位置的纪律（Danis 2026-11-26）：世界 xz 一律用「海面是平的」推演，
//    **绝不用中心像素的 N** 把偏移投影到切平面 —— 否则中心法线的噪声会变成采样位置、
//    再被采回来（正反馈，噪声收不住）。
//
#ifndef JPOV_SRC_WATER_WATER_SKIN_V2_SHADER_H_
#define JPOV_SRC_WATER_WATER_SKIN_V2_SHADER_H_

namespace jpov {
namespace water {

// ───────────────────────── 公共：uniform + 求交 + 采样 + 发射 ─────────────────────────
//
// 相机基约定与 V1 **完全一致**（与 Primitives3DRenderer::BuildMVP 的 lookAt 同源）：
//   rd = normalize(fwd + right·(ndc.x·tanHalfFov·aspect) + up'·(ndc.y·tanHalfFov))
//
// 波浪部分（WaveSampleAt / WaveWarpAt / WaveDetailGrad / WaveSurfaceHit 与那组 uWave*）
// 与介质部分（MediumAt）由共享片段提供：本 pass 只调用它们，不重复实现物理。
// ⚠️ 本片段**不含 `#version`**，使用方要在最前面拼 `#version 330 core\n`。
inline constexpr const char* kWaterSkinV2CommonGlsl = R"glsl(
in vec2 vNdc;

uniform vec2  uViewport;     // 3D FBO 尺寸（把 gl_FragCoord 换成 uv 采场景深度）
uniform vec3  uCamPos;       // 相机世界位置（y 是绝对高度；xz 只用于平面求交与深度）
// 相机在同一帧的**波浪局部系**里的 xz（= cam.xz − origin，CPU 用 double 减）。
// 为什么单独一个量（而不是在着色器里减）：`cam + rd·t` 的结果在 1e5~1e6 m 量级时，
// float 的 ulp 已经是 0.008~0.06 m —— 细节波（λ=0.3 m，k≈21）的相位会因此震 ±0.2~1.3 rad。
// 只有在**求位置之前**就换成局部坐标，相位才真的是小数相乘。
uniform vec2  uCamPosXZLocal;
uniform vec3  uCamFwd;       // 视线方向（单位）
uniform vec3  uCamRight;     // 右（单位，已正交化）
uniform vec3  uCamUp;        // 上（单位，已正交化）
uniform float uTanHalfFov;   // tan(fov/2)
uniform float uAspect;       // 宽/高
uniform float uNear;
uniform float uFar;
uniform float uDepthBiasM;       // 水面与场景深度的比较容差（米）
uniform sampler2D   uSceneDepth; // MRT#1 场景深度（gl_FragCoord.z，1.0 = 背景/远平面）

// ── 太阳（解析 GGX，盘状光源）──
// 与介质那份 uWaterSun* 分开：介质可以关，水面依然有日盘像。
uniform int   uHasSun;            // 0 = 无太阳 ⇒ 这一项恒 0
uniform vec3  uSunToward;         // 指向太阳（气侧，单位）
uniform vec3  uSunIrradiance;     // color × intensity（辐照度语义）
uniform float uSunAngularRadius;  // 盘角半径（弧度，> 0）
// 像素足迹带宽开关（与 V1 同名同义；GPU 对拍测试传 0 关掉）。
// M1 从谱方差换成 V1 的 dFdx 口径后，这一项回来了 —— 见 SkinV2LobeA2。
uniform float uSunFootprint;

// 每像素法线采样数 S ∈ [1, 16]（renderer 已 CHECK）。S = 1 ⇒ 只取中心法线。
uniform int uSampleCount;
// 亚像素补偿三条通道的开关（known_issue §10.16 的 M1/M2/M3；F_eff 没有开关）。
uniform int uEnvLodOn;    // 0 ⇒ 探针 LOD 恒 0
uniform int uM1On;        // lobe 拉宽：a2 = min(盘角² + 2σ², 0.25)
uniform int uM2On;        // 多散射能量对账（M1 的必要配件）
uniform int uM3On;        // glints：各向异性 lobe + 静态颗粒
// CSM：水皮是纯镜面（无 diffuse albedo）⇒ 阴影只作用在**太阳的像**上。
// 环境反射（天光探针）不吃阴影（那需要 AO，不是 CSM）。
uniform int uHasCsm;

const int   kMaxSkinSamples = 16;
const float kBackgroundDepth = 0.999999;

// 无偏振电介质菲涅尔（含全内反射）。与 water_optics.h 的 FresnelDielectric 同源。
float FresnelDielectric(float cos_i, float n1, float n2) {
    float eta = n1 / n2;
    float sin2_t = eta * eta * (1.0 - cos_i * cos_i);
    if (sin2_t >= 1.0) {
        return 1.0;   // 全内反射
    }
    float cos_t = sqrt(1.0 - sin2_t);
    float rs = (n1 * cos_i - n2 * cos_t) / (n1 * cos_i + n2 * cos_t);
    float rp = (n1 * cos_t - n2 * cos_i) / (n1 * cos_t + n2 * cos_i);
    return 0.5 * (rs * rs + rp * rp);
}

// NDC 深度 → 视轴深度（米）。与 water_skin_math.h 的 LinearizeDepthNdc 同源。
float LinearizeDepthNdc(float ndc_z, float near_plane, float far_plane) {
    float ndc = ndc_z * 2.0 - 1.0;
    return 2.0 * near_plane * far_plane / (far_plane + near_plane - ndc * (far_plane - near_plane));
}

// 反射方向夹到地平线以上的最小 y（= sin 1°）。由 renderer 从 water::kHorizonClampSin 上传
// （**单一出处**：CPU 常量在 water_skin_math.h；V1 用的是同一个 uniform 名）。
// ⚠️ 这是**探针缺陷补偿**（探针下半球是地色），不是物理；探针补下半球后应删。
uniform float uHorizonClampSin;

// 把反射方向夹到地平线以上并精确归一化（先夹 y、再把 xz 缩放到 sqrt(1−y²)）。
vec3 ClampReflectionAboveHorizon(vec3 dir) {
    float xz = sqrt(dir.x * dir.x + dir.z * dir.z);
    if (dir.y >= uHorizonClampSin) {
        return normalize(dir);
    }
    if (xz < 1.0e-6) {
        return vec3(0.0, 1.0, 0.0);   // 正下方（反射不会出现，防御）
    }
    float scale = sqrt(1.0 - uHorizonClampSin * uHorizonClampSin) / xz;
    return vec3(dir.x * scale, uHorizonClampSin, dir.z * scale);
}

// 把**法线**魔改到「反射方向不低于地平线」（与 env 的 ClampReflectionAboveHorizon 同口径）。
// 只钳 R，再反解出能产生这个 R 的 N（单位向量时 N ∝ R − rd，反射对称）。
// ⚠️ 这是刻意的「非物理法线」：波纹对倒影的扭曲仍在（只要 R 本身在地平线以上），
//    只有「要反射到水下」的那些像素被抬到地平线。on == 0 ⇒ 原样返回。
// 唯一出处：query 趟（`kWaterSkinV2QueryGlsl`）。抽成函数是为了让"钳位口径"只有一份，
// 下游（着色趟/装置）看到的法线必然同源。
vec3 ClampNormalAboveHorizon(vec3 N, vec3 rd, int on) {
    if (on == 0) {
        return N;
    }
    vec3 R = reflect(rd, N);
    if (!(R.y < uHorizonClampSin)) {
        return N;
    }
    vec3 Rc = ClampReflectionAboveHorizon(R);
    vec3 Nc = Rc - rd;
    float nl = length(Nc);
    if (nl > 1.0e-6 && Nc.y > 0.0) {
        return Nc / nl;
    }
    return N;
}

// ── 一次求交的全部中间量（V2 版：**只有几何**，没有方差/导数类派生量）──
struct WaterSurfaceV2 {
    bool  hit;            // 射线打中水面（t > 0）
    bool  wave_ok;        // 波浪求交成功（无波浪恒 true）
    float t;              // 中心交点射线参数（欧氏，波浪时 = 二分解）
    vec2  pos_xz;         // 中心交点 xz（**波浪局部系**，含高度置换）—— 采样围绕它铺开
    vec3  rd;             // 视线方向（单位）
    vec3  N;              // 中心法线（S=1 时就是它；也是调试可视化用的那个）
    vec3  H;              // 中心像素的半向量（太阳像用；**导数也从它求**）
    float footprint_a2;   // 像素足迹带宽（V1 同口径：0.25·(|dFdx H|²+|dFdy H|²)）
    float normal_var_px;  // 像素内法线方差（V1 同口径：0.5·|dFdx N|²）
    float cos_i;          // 中心样本的 |dot(rd, N)|
    float footprint;      // 一个像素在水面上的世界尺寸（米，沿地面**径向**；见 SkinV2SampleOffset）
    float graze;          // max(|rd.y|, 护栏)：短半轴 = 0.5·footprint·graze
    bool  horizon_clamped; // |rd.y| 被钳到水面一侧（天际线那一行；见 ResolveSurfaceV2）
};

// 着色输出（生产只用 C/α；调试读中心样本的 F / 探针反射色 / 探针 LOD）。
struct WaterShadeV2 {
    vec3  C;               // 层色（P 点辐射度，**S 个样本的平均**，未乘相机段衰减）
    float alpha;           // 层遮挡率（S 个样本的平均）
    float fresnel_debug;   // 调试（13）：**第一个样本**（i=0；S=1 时就是中心）的 F
    float env_lod_debug;   // 调试（11）：探针 LOD（全像素常量，由 σ² 决定）
    float a2_debug;        // 调试（14）：太阳 lobe 的 a2（第一个样本；0.25 为满量程）
    vec3  refl_debug;      // 调试（12）：第一个抖动样本的探针反射色（未乘 F）
    // ⚠️ 调试 9（cos_i）/ 默认（法线色）用的是**中心法线** s.N，与 12/13 不是同一个采样点；
    //    S>1 时 i=0 落在离中心 sqrt(0.5/S)·footprint 处。别看混。
};

// NDC → 视线方向（单位）。相机基约定与文件顶部一致。
vec3 SkinV2RayDir(vec2 ndc) {
    return normalize(uCamFwd
                     + uCamRight * (ndc.x * uTanHalfFov * uAspect)
                     + uCamUp    * (ndc.y * uTanHalfFov));
}

// 求交 + 中心法线 + 足迹。**永不 discard**（discard 一律在 RejectOccludedV2）。
// 与 V1 的 ResolveSurface 相比：少了 H / footprint_a2 / normal_var_px / var_p*（都退休了），
// 多了 pos_xz（采样原点，**局部系**）与 graze（椭圆短轴因子）。
void ResolveSurfaceV2(out WaterSurfaceV2 s) {
    s.rd = SkinV2RayDir(vNdc);

    // ── 地平线钳位（**照抄 V1 的老口径**，Danis 2026-11-26 第三次报障后要求）──
    // 水面与天空的「地平线以下」起点都在 rd.y = 0，卡在同一条线上 ⇒ 边界那一行会露出
    // 天空在地平线以下填的 ground_color（"地缝"/暗线，观感是水皮覆盖不足）。
    // 做法：|rd.y| < 1 px 的射线一律**拉到水面那一侧**，让这一层多盖一像素。
    //   · 水面上方：rd.y → −eps（交点在"无穷远"但仍在前方 ⇒ t > 0）
    //   · 水面下方：rd.y → +eps（看向水面，同样多盖一像素）
    // ⚠️ 只改**求交用的方向**，不改亮度/反射的数学 —— 这一行本来就是半覆盖的边界像素。
    float pixel_angle = 2.0 * uTanHalfFov / uViewport.y;   // 一个像素的视角（弧度）
    float horizon_eps = pixel_angle;                       // = 1 px（与 V1 的 0.0016@720p/60° 同量级）
    s.horizon_clamped = false;
    if (abs(s.rd.y) < horizon_eps) {
        float sign_y = (uCamPos.y < uWaterLevelY) ? 1.0 : -1.0;
        s.rd = normalize(vec3(s.rd.x, sign_y * horizon_eps, s.rd.z));
        s.horizon_clamped = true;
    }

    // 波浪场的求值一律在「相对 uWaveOriginXZ 的局部 xz」里做；y 保持世界系
    //（高度的基准是 uWaterLevelY，与 xz 无关）。见 uCamPosXZLocal 的注释。
    vec3 cam_wave = vec3(uCamPosXZLocal.x, uCamPos.y, uCamPosXZLocal.y);

    // ── 视线 ∩ 水面（无波浪 ⇒ 平面解析解；有波浪 ⇒ 二分求交，**不截断谱**）──
    float t_raw = (uWaterLevelY - uCamPos.y) / s.rd.y;
    s.hit = (t_raw > 0.0);
    s.t = max(t_raw, 1.0e-3);   // 不可见的像素用安全值，只为让后续运算有定义

    s.footprint = WaveFootprint(uCamPos, s.rd, uWaterLevelY, pixel_angle);
    // 椭圆短轴因子：像素在水面上的足迹是**各向异性**的 ——
    //   径向（视线在水平面的投影方向）被 1/|rd.y| 拉长 ⇒ 整宽 = footprint（半轴 = 1/2）；
    //   横向方向本身就在水面内 ⇒ 整宽 = t·pixel_angle = footprint·|rd.y|。
    // 用圆盘会把横向细节一起糊掉（掠射时短轴比长轴小 1/|rd.y| 倍）。
    s.graze = max(abs(s.rd.y), kWaveGrazeFloorSin);

    s.pos_xz = cam_wave.xz + s.rd.xz * s.t;
    s.N = vec3(0.0, 1.0, 0.0);
    s.wave_ok = true;
    if (uWaveCount > 0) {
        vec3 pos_w = vec3(0.0);
        vec3 nrm_w = vec3(0.0, 1.0, 0.0);
        float t_wave = s.t;
        s.wave_ok = WaveSurfaceHit(cam_wave, s.rd, uWaterLevelY, s.footprint,
                                   t_wave, pos_w, nrm_w);
        s.t = s.wave_ok ? t_wave : s.t;
        if (s.wave_ok) {
            s.pos_xz = pos_w.xz;      // 真交点（含高度置换）：采样以它为原点
            s.N = nrm_w;
        }
    }
    s.cos_i = abs(dot(s.rd, s.N));

    // ── 导数项：**必须在这里求**（ResolveSurfaceV2 没有任何 discard ⇒ 控制流一致）──
    // 与 V1 的 ResolveSurface 逐字同口径：M1 的 lobe 宽度 = 盘角 + 足迹带宽 + 像素内法线方差。
    // ⚠️ 为什么 V2 也要有这两个量：谱方差（64 条离散波求和）会在中距离给出**环带**
    //    （每条波跨过 3~8 px 线时跳一下，4~12%），而 dFdx 是图像上的连续量。
    //    V1 的做法一直是对的，照抄。
    vec3 Vw = -s.rd;
    s.H = Vw + uSunToward;
    float hlen = length(s.H);
    s.H = (hlen > 1.0e-6) ? (s.H / hlen) : vec3(0.0, 1.0, 0.0);
    vec3 dHdx = dFdx(s.H);
    vec3 dHdy = dFdy(s.H);
    s.footprint_a2 = 0.25 * (dot(dHdx, dHdx) + dot(dHdy, dHdy));
    // 只用横向差分：水面/天空的边界是水平的，那一行的 2×2 quad 上半是天空（N 无意义）。
    vec3 dNdx = dFdx(s.N);
    s.normal_var_px = 0.5 * dot(dNdx, dNdx);
}

// 唯一 discard 点：命中/求交失败 + 场景深度拒绝。
// skip_depth = true ⇒ 跳过深度拒绝（调试 uWaveDebug==3 的 A/B 对照）。
void RejectOccludedV2(WaterSurfaceV2 s, bool skip_depth) {
    if (!s.hit) {
        discard;   // 交点在相机后方
    }
    if (!s.wave_ok) {
        discard;   // 求交失败 / 交点跑到相机后方
    }
    if (skip_depth) {
        return;
    }
    float scene_ndc = texture(uSceneDepth, gl_FragCoord.xy / uViewport).r;
    if (s.horizon_clamped) {
        // 钳位像素的交点在"无穷远" ⇒ **任何不透明几何都挡在它前面**。
        // ⚠️ 不能拿 view_z 去比（钳位后是数十 km，浮点残差会把整行剔掉 ⇒ 反而露出地色），
        //    也不能整条跳过（那会把天际线那 1~2 行的近处物体一起盖掉 ——
        //    2026-11-19 报的「box 上沿被水皮锯 3 行」就是这么来的）。
        //    判据只有一句：这一像素有没有几何。（V1 的最终口径，逐字照抄。）
        if (scene_ndc < kBackgroundDepth) {
            discard;
        }
        return;
    }
    // 用**真交点** s.t：与表面位置 / query 深度 / SSR 射线起点同口径。
    // 平面交点只是代理 —— 掠射时波面可比平面交点远 0.3~2.5 m，会把"真实水面已被
    // 不透明几何挡住"的像素判成水（水皮画到 box 立面上、SSR 射线从 box 内部出发）。
    // 远场不受影响：谱被像素足迹截断后 WaveSurfaceHit 直接返回平面交点（t 即平面解）。
    float view_z = s.t * dot(s.rd, uCamFwd);
    if (scene_ndc < kBackgroundDepth) {
        float scene_z = LinearizeDepthNdc(scene_ndc, uNear, uFar);
        if (view_z > scene_z + uDepthBiasM) {
            discard;   // 不透明场景挡在水面前
        }
    }
}

// ── 采样：Hammersley 低差异序列（**静态**：不闪、确定性、可复现）──
//
// radical inverse（base 2）：把 i 的二进制位反过来当小数位。
float SkinV2RadicalInverse(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

// 第 i 个样本相对中心交点的世界偏移（xz，米）：**椭圆足迹内均匀**。
//   · 长**半**轴 = footprint/2：footprint 是**一个整像素**沿地面径向的世界宽度
//     （WaveFootprint = t·pixel_angle/|rd.y|，pixel_angle 是整像素角），所以像素覆盖
//     ±footprint/2。用整值当半径会让采样盘变成 2×2 像素（面积 4×）⇒ 白送一级 mip，
//     并把「噪声起点距离」系统性拉近 ~2 倍（那正是 V3 定分工线要用的表）。
//   · 短**半**轴 = footprint·graze/2：横向方向本身就在水面内，宽度 = t·pixel_angle
//     = footprint·|rd.y|（graze 是同一道除零护栏）。
//   · 圆盘映射 r = sqrt(u) 保证面积均匀（不是半径均匀）。
// S = 1 ⇒ 偏移恒 0（退化成「只取中心法线」，与 docs §5.1 一致）。
vec2 SkinV2SampleOffset(int i, int sample_count, vec3 rd, float footprint, float graze) {
    if (sample_count <= 1 || !(footprint > 0.0)) {
        return vec2(0.0);
    }
    float u = (float(i) + 0.5) / float(sample_count);
    float v = SkinV2RadicalInverse(uint(i));
    float r = sqrt(u);
    float a = 6.283185307179586 * v;
    vec2 disk = vec2(r * cos(a), r * sin(a));
    // 径向：视线在水平面的投影方向（正下看时退化 ⇒ 取 +x）。
    vec2 radial = rd.xz;
    float rlen = length(radial);
    radial = (rlen > 1.0e-6) ? radial / rlen : vec2(1.0, 0.0);
    vec2 lateral = vec2(-radial.y, radial.x);
    float long_half = 0.5 * footprint;
    float short_half = 0.5 * footprint * graze;
    return radial * (disk.x * long_half) + lateral * (disk.y * short_half);
}

// 本像素实际要跑的样本数（唯一口径）。
int SkinV2SampleCount() {
    return clamp(uSampleCount, 1, kMaxSkinSamples);
}

// ── 一个采样点的全部几何（两条图案的唯一汇合点）──
//
// ⭐ 纪律（2026-11-26 Danis 定，**不能破**）：
//   ① 采样点的世界 xz 一律用「海面是平的」推演（椭圆足迹以**中心交点**为锚点铺开）；
//   ② **绝不用中心像素的法线 N** 去把偏移"投影到切平面"上 —— 那会把中心法线自己的
//      噪声当成采样位置，再采回法线 ⇒ 正反馈，噪声彻底收不住。
// 法线仍然是对该 xz 的解析场求值（WaveNormalAtXZ）⇒ 波浪细节一个没丢，只是"位置"不跟着抖。
struct SkinV2SampleGeom {
    vec3  rd;          // 该样本的视线方向（当前只有一个方向；保留字段是为了将来接子像素）
    vec2  pos_xz;      // 波浪局部系 xz
    vec3  N;           // 该 xz 上的解析法线
    float footprint;   // 该样本的像素足迹（米）——谱截断用
};

SkinV2SampleGeom SkinV2SampleAt(WaterSurfaceV2 s, int i, int sample_count) {
    SkinV2SampleGeom g;
    g.rd = s.rd;
    g.footprint = s.footprint;
    g.pos_xz = s.pos_xz + SkinV2SampleOffset(i, sample_count, s.rd, s.footprint, s.graze);
    g.N = WaveNormalAtXZ(g.pos_xz, g.footprint);
    return g;
}

// ── 泡沫密度（白冠）—— **预实验 step 1**：只回答「哪里、多浓」，还没上外观 ──
//
// 物理口径（见 PR 讨论）：泡沫 = 破浪 = 波的陡度超过阈值。
//   · 位置：当地**总坡度**（主波 + 细节 chop，来自法线）。为什么不用分波段：
//     主波坡度太缓和且波长太长（λ 几十~百米），阈值化后得到的是**百米级大团/条带**，
//     不像泡沫；总坡度里细节 chop 是米级、有足够高频结构，看起来才像浪花。
//   · 量：风速经 Monahan(1971) 经验式给白冠覆盖率 W = 1.7e-6·U^3.75（U 为 10 m 风速）。
//   · 远场：白浪条带是 ~2.5 m 的特征尺度，亚像素即消失（尽情谱截断，比波本身更早没）。
//
// ⚠️ 本谱（BuildWater）是**自相似**的：幅值归一到 Hs、而 λp ∝ U²，于是陡度与风速/风区
//   **无关**（实测主波 RMS 坡度恒 ≈0.062、细节 64 条恒 0.40）。所以「风越大越破」只能靠
//   `wind_norm` 压低阈值 + 抬强度来模拟 —— 这是 step 1 的取舍，不是物理严格解。
//
// slope = |∇h|（无量纲，0=平静）。返回 0..1（0 = 无泡沫）。
float SkinV2SlopeFromNormal(vec3 N) {
    // 坡度 = 法线反解：N = normalize(−gx, 1, −gz) ⇒ |∇h| = sqrt(1/N.y² − 1)。
    // 零额外采样成本（法线本来就算好了）。N.y ≤ 0（理论不会）⇒ 返回 0。
    float ny = max(N.y, 1.0e-4);
    return sqrt(max(1.0 / (ny * ny) - 1.0, 0.0));
}

float FoamDensityV2(float slope, float footprint) {
    if (uWaveCount <= 0) {
        return 0.0;
    }
    float wind = max(uWindSpeedMs, 0.0);
    float wind_norm = smoothstep(4.0, 15.0, wind);   // 风速强度 0..1（<4 m/s 基本无白浪）

    // 破浪带：风越大阈值越低（更多波峰够陡）。阈值按总坡度 RMS（≈0.40）标定。
    float eps_lo = mix(0.80, 0.55, wind_norm);
    float eps_hi = mix(1.10, 0.85, wind_norm);
    float crest = smoothstep(eps_lo, eps_hi, slope);

    // 远场截断：白浪条带特征 ~2.5 m；亚像素即消失（比波本身更早截断 ⇒ 远海无泡沫）。
    const float kFoamFeatureM = 2.5;
    float far = smoothstep(0.5, 2.0, kFoamFeatureM / max(footprint, 1.0e-6));

    // 量：白冠覆盖率做强度（U≈12 m/s 时 W≈2% 封顶；step 1 不追求精确面积）。
    float coverage = 1.7e-6 * pow(wind, 3.75);
    float amount = clamp(coverage / 0.02, 0.0, 1.0);

    return crest * far * mix(0.25, 1.0, wind_norm) * amount;
}

)glsl";

// ───────────── WBO 输出声明（只给水上/水下着色趟用）─────────────
//
// **不能**放进 kWaterSkinV2CommonGlsl：SSR 的 query 趟也复用 Common 里的几何函数，
// 但 query 自己声明 location 0/1/2（oQueryDepth/oQueryNormal/oQueryRough）。
// 两边都声明 location 0/1 ⇒ NVIDIA 驱动直接报
//   error C7599: (location = 0) already used
// （Mesa/llvmpipe 宽容，曾在 Linux 上一直没暴露）。
// 因此把 WBO 输出抽成单独片段，只由 above/below（及其 debug）拼装。
inline constexpr const char* kWaterSkinV2WboOutputsGlsl = R"glsl(
layout(location = 0) out vec4  oAccum;    // (C, α)：C 为预乘色（S 个样本的平均）
layout(location = 1) out float oReveal;   // α 本身
layout(location = 3) out float oDepth;    // t · α（**射线距离**，不是视轴深度）
layout(location = 4) out vec4  oRefraction;  // xy = 背景采样像素偏移，z = 有效（0/1）

// WBO 发射（生产程序唯一出口）。att3 必须是**射线距离** t（见 water_skin_shader.h 顶部）。
// 与输出声明一起放在本片段：query 趟不引用 EmitWBO，也就不需要这些 out 变量。
void EmitWBO(vec3 C, float alpha, float t) {
    oAccum  = vec4(C, alpha);
    oReveal = alpha;
    oDepth  = t * alpha;
}
)glsl";

// ───────────────────────── 水上着色（S 个样本 → 平均）─────────────────────────
// 反射 + 太阳的像 + F + 透射率。需要 kGgxSpecularGlsl（太阳 GGX）与 uEnv*（探针）。
inline constexpr const char* kWaterSkinV2AboveGlsl = R"glsl(
uniform float uEnvScale;       // 天光反射消费量 [0,1]（= EnvSpecular::sky_scale）
uniform samplerCube uEnvCube;  // 天光探针（大气色，不含日月盘）
// 泡沫外观开关（WaterWaves::foam）：1 = 在水上着色趟里把白色白冠叠加（白冠密度见 FoamDensityV2）。
uniform int uFoamOn;

// ── 背景折射：水面法线扰动的一阶导数 ─────────────────────────────────────
//
// 基准：水面平整（N = +Y）⇒ 不做采样偏移；N 有扰动 ε = N − (0,1,0) 时，
// 背景采样 uv 偏移 = (∂uv/∂N)·ε。导数展开成闭式，推导见下面 ①~④。
//
// ① a = c_i/n − c_t，T0 = rd/n + a·N0（平整水面的折射方向）
// ② dT = a·[ ε + (ε·rd)/(n·c_t)·N0 ]
// ③ s0 = 水下折射光程 = L_view·(c_i/c_t)，L_view = 视轴水下段长
//    dQ = s0·[ dT + (dT·N0)/c_t·T0 ]      ← 第二项是沿水平池底的滑移（不是小量）
//    ⚠️ 这是「背景按水平面」的固有限制：背景面是斜壁/竖壁时偏差约 18%/38%。
// ④ 雅可比取在背景点 B（不是当前像素！透视缩短项与 B 偏离画面中心成正比）
//    Δpx = f_px·[ dQ·axis − ndc_B·(tan_h·[aspect,1])·(dQ·fwd) ] / z_q
//
// uRefrScale：整体强度旋钮（1 = 物理量，0 = 关）。
// 返回：(offset_px.xy, valid)。valid = 0 ⇒ 本像素不偏移（天空 / 无水下实心 / 掠射）。
uniform float uRefrScale;
// 折射光程上限（米）：水皮交点 → 背景点的距离 clamp 到此值；**0 = 不限制**。
// 用光程而不是像素：像素上限与相机距离耦合（拉远时世界尺度扭曲巨大），
// 光程是场景尺度量。推荐 10 m（潜水范围足够）；远平面背景也按此值计。
uniform float uRefrMaxPathM;
// 位移像素上限（像素；0 = 不限制）：兜住远平面 / 极端斜率导致的几十像素离群值。
// 推荐 32 px。
uniform float uRefrMaxOffsetPx;

vec3 RefractionOffsetPx(WaterSurfaceV2 s) {
    if (!(uRefrScale != 0.0) || !(uWaterIor > 1.0)) {
        return vec3(0.0);
    }
    vec3 up = vec3(0.0, 1.0, 0.0);
    float c_i = -dot(s.rd, up);
    if (!(c_i > 1.0e-4)) {
        return vec3(0.0);
    }
    float n2 = uWaterIor * uWaterIor;
    float k = 1.0 - (1.0 - c_i * c_i) / n2;
    if (!(k > 1.0e-6)) {
        return vec3(0.0);
    }
    float c_t = sqrt(k);
    float a = c_i / uWaterIor - c_t;
    vec3 T0 = s.rd / uWaterIor + up * a;
    vec3 eps = s.N - up;   // 一阶切向扰动（N 已归一化）
    vec3 dT = a * (eps + up * (dot(eps, s.rd) / (uWaterIor * c_t)));

    float fwd_dot = dot(s.rd, uCamFwd);
    if (!(fwd_dot > 1.0e-4)) {
        return vec3(0.0);
    }
    // 背景深度：far（天空/远平面）也参与折射，按 uFar 代入。深水像素的位移
    // 因此不会恒为 0；位移由 uRefrMaxOffsetPx 夹住，不会真的跨到几十像素外。
    float scene_ndc = texture(uSceneDepth, gl_FragCoord.xy / uViewport).r;
    float solid_z = (scene_ndc >= kBackgroundDepth)
                        ? uFar
                        : LinearizeDepthNdc(scene_ndc, uNear, uFar);
    float water_z = s.t * fwd_dot;
    if (!(solid_z > water_z)) {
        return vec3(0.0);
    }
    // 光程上限：背景点到水皮的距离（沿视线）。far 背景（z=uFar）也走这里 ⇒
    // 远背景按「最多 10 m 的水下路径」处理，位移不会随相机拉远而变大。
    // uRefrMaxPathM 的契约是「0 = 不限制」，所以必须先判 > 0 再夹。
    float l_view = (solid_z - water_z) / fwd_dot;
    if (uRefrMaxPathM > 0.0) {
        l_view = min(l_view, uRefrMaxPathM);
    }

    // 背景按**水平面**处理。背景面是 30° 斜壁 / 竖壁时位移误差约 18% / 38%，
    // 这是本模型的固有限制（屏幕空间的法线在物体轮廓上不可信，换不来净收益）。
    float s0 = l_view * (c_i / c_t);
    vec3 dQ = (dT + T0 * (dot(dT, up) / c_t)) * s0;

    // 雅可比在背景点 B 处（X_B = 相机 → B）。
    vec3 Xb = s.rd * s.t + T0 * s0;
    float z_q = dot(Xb, uCamFwd);
    if (!(z_q > 1.0e-3)) {
        return vec3(0.0);
    }
    float tan_h = uTanHalfFov;
    float ndc_x = dot(Xb, uCamRight) / (z_q * tan_h * uAspect);
    float ndc_y = dot(Xb, uCamUp) / (z_q * tan_h);
    float f_px = 0.5 * uViewport.y / max(tan_h, 1.0e-4);
    float dQf = dot(dQ, uCamFwd);
    vec2 off = vec2(
        f_px * (dot(dQ, uCamRight) - ndc_x * tan_h * uAspect * dQf) / z_q,
        f_px * (dot(dQ, uCamUp) - ndc_y * tan_h * dQf) / z_q);
    off *= uRefrScale;
    // 像素上限：长度 clamp、方向不变（0/负值 = 不限制）。
    float m = length(off);
    if (uRefrMaxOffsetPx > 0.0 && m > uRefrMaxOffsetPx) {
        off *= uRefrMaxOffsetPx / m;
    }
    return vec3(off, 1.0);
}

// ── SSR（水皮镜面项的"替换估计器"，2026-11-27）──
// 全分辨率 RGBA32F：rgb = 命中辐亮度 L（纯辐亮度，未乘 F/未加雾），a = 覆盖率 A。
// 语义（逐样本，因为 F 逐样本）：refl_i = mix(env_i, L, A)。
//   A = 0 ⇒ 逐字节等于纯探针（旧行为）；A = 1 ⇒ 纯 SSR。
// ⚠️ 必须先判 A > 0 再 mix：A = 0 的像素 rgb 无意义（升采样残留可能是 NaN/Inf），
//    乘 0 会把 env 一起污染成 NaN。
uniform sampler2D uSsrReflection;
uniform int uSsrOn;

// ── SSR 采样位置的横向拉丝（2026-11-30；第二版 = per-S）──
// uSsrStreakNrm：query 趟的**法线**纹理（全分辨率 RGBA16F，视空间法线 + a = 有水面）。
//   它是"装置真正 marched 的那条射线"：R_trunc = reflect(rd, N_query)。query 已把法线钳到
//   地平线 ⇒ 由此得到的反射方向就是钳位后的那个方向（与 ClampReflectionAboveHorizon 同口径）。
// 样本 i 的位移 d_i = f_px·(R_i − R_trunc)·û / (R_trunc·F̂)，
//   R_i = R(g_trunc + Δg_i)，Δg_i = **该样本位置上主波**被谱截断丢掉的那部分斜率。
// ⇒ SSR 与 env 一样是"S 个方向各自采样、再按 α 合成"，残差不再由中心像素的一个值代表。
uniform sampler2D uSsrStreakNrm;
uniform int uSsrStreakOn;
// query 趟的主波谱截断乘数（= WaterCommand::ssr_normal_truncate_main_px）。必须与 query
// 同值，否则"被截掉的那部分"不是同一个场；T = 0 ⇒ 残差恒 0 ⇒ 拉丝自然关闭。
uniform float uSsrStreakTruncateMainPx;

// 覆盖率加权双线性（预乘 lerp）。L 是**未预乘**的辐亮度、A 是覆盖率：
// 直接 lerp L 会把"未覆盖 texel 的 L = 0"混进来 ⇒ 覆盖率边界一圈发黑
//（与 2026-11-28 的"3-tap 展宽漏光"同源）。这里按 A 加权：
//     L = Σ(Lᵢ·Aᵢ·wᵢ) / Σ(Aᵢ·wᵢ)、A = Σ(Aᵢ·wᵢ)
// 四个 texel 全未覆盖 ⇒ A = 0 ⇒ 调用方照旧退回探针（逐字节）。
// ⚠️ A = 0 的 texel 的 L 可能是 NaN/Inf（升采样残留）⇒ 必须**跳过**而不是乘 0
//    （NaN × 0 仍是 NaN，会把相邻的合法像素一起污染）。
vec4 SsrSampleWeighted(vec2 px) {
    vec2 p = px - 0.5;               // texel 中心在 +0.5
    vec2 base = floor(p);
    vec2 f = p - base;
    vec2 hi = uViewport - 1.0;
    ivec2 i0 = ivec2(clamp(base, vec2(0.0), hi));
    ivec2 i1 = ivec2(clamp(base + 1.0, vec2(0.0), hi));
    vec4 s00 = texelFetch(uSsrReflection, ivec2(i0.x, i0.y), 0);
    vec4 s10 = texelFetch(uSsrReflection, ivec2(i1.x, i0.y), 0);
    vec4 s01 = texelFetch(uSsrReflection, ivec2(i0.x, i1.y), 0);
    vec4 s11 = texelFetch(uSsrReflection, ivec2(i1.x, i1.y), 0);
    float w00 = (1.0 - f.x) * (1.0 - f.y);
    float w10 = f.x * (1.0 - f.y);
    float w01 = (1.0 - f.x) * f.y;
    float w11 = f.x * f.y;
    float a00 = s00.a * w00;
    float a10 = s10.a * w10;
    float a01 = s01.a * w01;
    float a11 = s11.a * w11;
    float a = a00 + a10 + a01 + a11;
    if (!(a > 1.0e-6)) {
        return vec4(0.0);
    }
    vec3 l = vec3(0.0);
    if (a00 > 0.0) {
        l += s00.rgb * a00;
    }
    if (a10 > 0.0) {
        l += s10.rgb * a10;
    }
    if (a01 > 0.0) {
        l += s01.rgb * a01;
    }
    if (a11 > 0.0) {
        l += s11.rgb * a11;
    }
    return vec4(l / a, a);
}

// 横向拉丝的"逐像素常量"（S 个样本共享：同一个视线、同一个 û、同一条基准射线）。
struct SsrStreakFrame {
    vec3 rd;       // 视线方向（本 pass 所有样本相同）
    vec3 u_hat;    // 横向轴（世界 = 水平面内、垂直视线）
    vec3 r_trunc;  // query 法线对应的反射方向（已钳位）
    vec2 g_trunc;  // query 法线的梯度（xz）
    vec2 uv_dir;   // û 在像素坐标里的单位图像方向（含相机 roll）
    float f_px;    // 像素焦距
    float denom;   // R_trunc·F̂（夹到 ≥ 0.5）
    bool valid;    // false ⇒ 这一像素不挪（没有 query / 正天顶）
};

// 兜底（valid = false）：只在 uSsrStreakOn = 0 时用于初始化，不读任何纹理。
SsrStreakFrame SsrStreakNoFrame(vec3 rd) {
    SsrStreakFrame fr;
    fr.rd = rd;
    fr.u_hat = vec3(1.0, 0.0, 0.0);
    fr.r_trunc = reflect(rd, vec3(0.0, 1.0, 0.0));
    fr.g_trunc = vec2(0.0);
    fr.uv_dir = vec2(1.0, 0.0);
    fr.f_px = 0.0;
    fr.denom = 1.0;
    fr.valid = false;
    return fr;
}

// 由本像素的 query 法线建 frame。
// 不挪的两种情形：① 法线纹理 a < 0.25（这一像素没有 query ⇒ 装置覆盖率必然 0，挪了也白挪）；
// ② |V_h| ≈ 0（正天顶的一个像素，û 未定义；那片像素的反射射线在相机背后、覆盖率也是 0）。
SsrStreakFrame SsrStreakMakeFrame(vec3 rd) {
    SsrStreakFrame fr = SsrStreakNoFrame(rd);
    vec2 vh = vec2(rd.x, rd.z);
    float vh_len = length(vh);
    vec4 nq = texelFetch(uSsrStreakNrm, ivec2(gl_FragCoord.xy), 0);
    if (nq.a < 0.25 || !(vh_len > 1.0e-4)) {
        return fr;
    }
    // 视空间法线 → 世界（与 query 写入时同一套基：行 = right / up / −fwd）。
    vec3 n_q = nq.x * uCamRight + nq.y * uCamUp - nq.z * uCamFwd;
    fr.g_trunc = -n_q.xz / max(n_q.y, 1.0e-3);
    fr.u_hat = vec3(-vh.y, 0.0, vh.x) * (1.0 / vh_len);
    fr.r_trunc = reflect(rd, n_q);
    vec2 dir_px = vec2(dot(fr.u_hat, uCamRight), dot(fr.u_hat, uCamUp));
    float dl = length(dir_px);
    fr.uv_dir = (dl > 1.0e-6) ? dir_px / dl : vec2(1.0, 0.0);
    fr.f_px = 0.5 * uViewport.y / uTanHalfFov;
    fr.denom = max(dot(fr.r_trunc, uCamFwd), 0.5);
    fr.valid = true;
    return fr;
}

// 某个样本（自己的 xz + 足迹）的采样点像素偏移：沿 û 的**图像方向**走 d_px 像素。
vec2 SsrStreakOffset(SsrStreakFrame fr, vec2 pos_xz, float footprint) {
    if (!fr.valid) {
        return vec2(0.0);
    }
    vec2 dg = WaveMainUnresolvedGradAt(pos_xz, uWaveTime, footprint,
                                       uSsrStreakTruncateMainPx);
    if (dg.x == 0.0 && dg.y == 0.0) {
        return vec2(0.0);
    }
    vec2 g = fr.g_trunc + dg;
    vec3 n_t = normalize(vec3(-g.x, 1.0, -g.y));
    vec3 r_t = ClampReflectionAboveHorizon(reflect(fr.rd, n_t));
    float d_px = fr.f_px * dot(r_t - fr.r_trunc, fr.u_hat) / fr.denom;
    // ① 绝对值限幅：纯数值防御。有覆盖率的像素上分母 ≥ cos(视锥半对角)（射线留在屏幕内
    //    才有命中）⇒ 本来就有界，这里不会咬到正常值。
    d_px = clamp(d_px, -64.0, 64.0);
    // ② **不许把采样点推出屏幕**：位移只会沿 û 的图像方向（含 roll 时是斜的），越界后
    //    SsrSampleWeighted 会把 texel 索引夹到边界 ⇒ 采到边缘那一列的颜色（"边缘重复"），
    //    在贴边的反射带上会看到一条横向的假色带。这里按比例**缩回**（保持方向、只缩长度），
    //    于是贴边时位移自然收敛到 0，不会读屏外。
    vec2 off = fr.uv_dir * d_px;
    vec2 lo = vec2(0.5);
    vec2 hi = uViewport - 0.5;
    float scale = 1.0;
    if (off.x > 0.0) {
        scale = min(scale, (hi.x - gl_FragCoord.x) / off.x);
    } else if (off.x < 0.0) {
        scale = min(scale, (lo.x - gl_FragCoord.x) / off.x);
    }
    if (off.y > 0.0) {
        scale = min(scale, (hi.y - gl_FragCoord.y) / off.y);
    } else if (off.y < 0.0) {
        scale = min(scale, (lo.y - gl_FragCoord.y) / off.y);
    }
    return off * clamp(scale, 0.0, 1.0);
}

// 粗糙界面的**反射方向反照率**（角度平均菲涅尔）：与 V1 / water_optics.h 同源。
// ⚠️ 输入是**斜率方差 σ²**（不是 a2）：a2 = 2σ²（GGX 自身方差 = α²/2）。
float RoughFresnelAlbedo(float cos_i, float slope_var, float ior) {
    float a2 = 2.0 * max(slope_var, 0.0);
    float s = sqrt(a2);
    float shifted = FresnelDielectric(clamp(cos_i + 0.52 * pow(max(s, 1.0e-6), 0.72),
                                           1.0e-4, 0.999), 1.0, ior);
    float plain = FresnelDielectric(clamp(cos_i, 1.0e-4, 0.999), 1.0, ior);
    float w = smoothstep(0.05, 0.5, cos_i);
    return mix(shifted, plain, w);
}

// 单个样本的太阳的像（解析 GGX，盘状光源）。
//   N     该样本的法线
//   H     半向量（只依赖 rd 与太阳方向 ⇒ 每像素算一次，全样本共享）
//   F     该样本的反射率
//   sigma2 MSS 斜率方差（**唯一**的带宽来源；V2 没有 footprint/导数项）
// 带宽 a2 = min(盘角² + uSunFootprint·footprint_a2 + 2·normal_var_px, 0.25)（= V1 同式）。
// ── 镜面 lobe 的宽度：M1 ─────────────────────────────────────────────────
// **V1 口径**（2026-11-26 定，替换掉"谱方差"那一版）：
//   a2 = min(盘角² + uSunFootprint·footprint_a2 + 2·normal_var_px, 0.25)
// 两项增量都来自 dFdx/dFdy（在 ResolveSurfaceV2 里、discard 之前求），是**图像上的连续量**。
// ⚠️ 为什么不用谱方差 σ²（虽然它在物理上更"对"）：我们只有 **64 条离散细节波**，
//    它们逐条跨过 3~8 px 线 ⇒ σ² 一跳 ½(kA)²（在 σ²≈0.02~0.06 区间占 4~12%）⇒
//    画面上是**一圈一圈的带**；再往外撞 min(…,0.25) 又硬饱和 ⇒ "太平"。
//    要真走谱方差，得先把细节波换成**连续谱积分**（不是加条数），那是另一件事。
float SkinV2LobeA2(WaterSurfaceV2 s) {
    float a2 = GgxDiskBandwidthA2(uSunAngularRadius);
    if (uM1On != 0) {
        a2 = min(a2 + uSunFootprint * s.footprint_a2 + 2.0 * s.normal_var_px, 0.25);
    }
    return a2;
}

// ── M2：多散射能量对账 ────────────────────────────────────────────────────
// 单次散射的 GGX 在粗糙时会丢能量（微面元之间的二次反弹被 G 吃掉）。
// 形式取 Turquin 2019：`spec *= 1 + F̄·(1−E_ss)/E_ss`；
// `E_ss(NoV, α)` 用 Karis 的解析 DFG 拟合（`EnvBRDFApprox(f0=1)` 的 A+B），
// 不是 Kulla–Conty 32×32 LUT —— 口径记在 render_command.h 的 TODO 里。
float SkinV2SingleScatterAlbedo(float NoV, float a2) {
    // roughness 用 α（= √a2），与 GGX 的 α 口径一致。
    float roughness = sqrt(max(a2, 0.0));
    vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
    vec4 c1 = vec4(1.0, 0.0425, 1.04, -0.04);
    vec4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * clamp(NoV, 1.0e-4, 1.0))) * r.x + r.y;
    vec2 ab = vec2(-1.04, 1.04) * a004 + r.zw;
    // f0 = 1 ⇒ A·1 + B
    return clamp(ab.x + ab.y, 1.0e-3, 1.0);
}

float SkinV2MultiScatterGain(float NoV, float a2, float F) {
    if (uM2On == 0) {
        return 1.0;
    }
    float e = SkinV2SingleScatterAlbedo(NoV, a2);   // 已夹到 >= 1e-3
    // F̄：把 F 当成单值（掠射时 F→1，法向时 F→0.02），乘在"丢失的那部分能量"上。
    // ⚠️ 安全夹：`e` 的下界 1e-3 意味着 (1−e)/e 可达 999；不夹的话极端粗糙/掠射会爆亮。
    //    物理上增益不该超过 ~2（α≤0.5 时实测 ≈1.1~1.35），这里给 3 倍余量。
    return min(1.0 + F * (1.0 - e) / e, 3.0);
}

// ── M3：glints（各向异性 lobe + 静态颗粒）────────────────────────────────
// 说明：这是 **Yan et al. 2017 position-free glints 的近似**，不是完整实现。
//   ① 各向异性：主轴 = 风向，along:cross 取 MSS 的 2.7:1（Cox–Munk 实测比）。
//   ② 颗粒：亚像素面元是离散的 ⇒ 高光强度有**空间方差**。这里用静态 hash 调制，
//      幅度随 lobe 宽度增长（lobe 越宽 ⇒ 最近一次"对齐"的面元越少 ⇒ 颗粒越显眼）。
//      静态（不依赖时间）⇒ 与 gold 兼容；真做闪烁要配 TAA，那是后话。
float SkinV2Hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

// 各向异性 GGX 的 D（Burley/Filament 形式）。
float SkinV2GgxAnisoD(float NoH, float ToH, float BoH, float at, float ab) {
    float a2 = at * ab;
    vec3 v = vec3(ab * ToH, at * BoH, a2 * NoH);
    float v2 = dot(v, v);
    float w2 = a2 / max(v2, 1.0e-12);
    return a2 * w2 * w2 / 3.141592653589793;
}

// 单个样本的太阳的像。M1/M2/M3 全部从这里进出。
vec3 SkinV2SunSpecular(vec3 N, vec3 rd, vec3 H, float F, float a2, float sparkle) {
    if (uHasSun == 0) {
        return vec3(0.0);
    }
    float NoV = dot(-rd, N);
    float NoL = dot(uSunToward, N);
    if (!(NoV > 0.0) || !(NoL > 0.0)) {
        return vec3(0.0);
    }
    float NoH = max(dot(H, N), 0.0);

    float D;
    if (uM3On != 0) {
        // 各向异性：主轴 = 风向在水面切平面内的投影；along:cross = 2.7:1。
        vec2 wd = uShortWaveDir;
        vec3 T = vec3(wd.x, 0.0, wd.y);
        T = T - N * dot(N, T);
        float tl = length(T);
        T = (tl > 1.0e-5) ? T / tl : vec3(1.0, 0.0, 0.0);
        vec3 B = cross(N, T);
        // 方差按两轴分：along 拿 2.7/3.7，cross 拿 1.0/3.7（张量迹不变）。
        float at = sqrt(max(a2 * 2.7 / 3.7, 1.0e-8));
        float ab = sqrt(max(a2 * 1.0 / 3.7, 1.0e-8));
        D = SkinV2GgxAnisoD(NoH, dot(T, H), dot(B, H), at, ab);
    } else {
        D = GgxDistribution(NoH, a2);
    }
    float G = GgxSmithG1(NoV, a2) * GgxSmithG1(NoL, a2);
    vec3 spec = uSunIrradiance * (F * D * G / max(4.0 * NoV * NoL, 1.0e-6)) * NoL;

    // M2：能量对账（与 M1 配套；单独开 M2 就是"在窄 lobe 上凭空加能量"，只作对照）。
    spec *= SkinV2MultiScatterGain(NoV, a2, F);

    // M3 的静态颗粒由调用方算好传入（hash(gl_FragCoord) 与样本无关）。
    return spec * sparkle;
}

// ── 泡沫外观（step 2：A 多尺度程序化纹理 + B 厚度→不透明度/颜色）──────────────
// 便宜的 2D 值噪声（hash + 双线性 smoothstep）。世界 xz 锢定，不采样纹理。
float FoamHash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}
float FoamValueNoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = FoamHash12(i);
    float b = FoamHash12(i + vec2(1.0, 0.0));
    float c = FoamHash12(i + vec2(0.0, 1.0));
    float d = FoamHash12(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// 把密度场变成“有厚薄/孔洞/丝缕”的泡沫层，输出混合用的不透明度 + 泡沫辐射度。
// 每像素调一次（S 个样本在亚像素内，共用一份纹理，省 S−1 倍噪声成本）。
// Pre-condition: uFoamOn != 0（调用方保证）；density<=0 时直接返回 alpha=0。
void FoamAppearanceV2(vec2 pos_xz, vec3 N, float footprint, float sun_shadow,
                      vec3 foam_sky, out float foam_alpha, out vec3 foam_lit) {
    foam_alpha = 0.0;
    foam_lit = vec3(0.0);
    float density = FoamDensityV2(SkinV2SlopeFromNormal(N), footprint);
    if (!(density > 0.0)) {
        return;
    }
    // 纹理锢在世界 xz（随波面一起动）；加一点沿风向随时间的漂移，避免“刻死在波上”。
    vec2 drift = uShortWaveDir * (uWaveTime * 0.08);
    vec2 p = pos_xz + drift;
    // 按像素足迹做 LOD：细小尺度一旦亚像素就淡出，否则远处会变成“盐粒噪点”（静止像高光、动起来闪）。
    // 团块 ~1.25 m、细泡 ~0.15 m 分别自己的 Nyquist 门槛；淡出时混到 0.5（中性）不丢覆盖。
    float patch_fade  = 1.0 - smoothstep(0.30, 0.90, footprint);
    float bubble_fade = 1.0 - smoothstep(0.03, 0.09, footprint);
    float n_patch  = mix(0.5, FoamValueNoise(p * 0.8), patch_fade);
    float n_bubble = mix(0.5, FoamValueNoise(p * 6.5 + vec2(11.7, 4.3)), bubble_fade);
    // A：纹理低于阈值的区域直接掉成 0（真孔洞/丝缕），高处铺满。
    // B：再阈值化成“厚度”（团内浓→淡渐变，不再是团与团的二值差异）。
    float tex = mix(n_patch, n_bubble, 0.45);
    float cov = density * smoothstep(0.25, 0.75, tex);
    float thick = smoothstep(0.10, 0.85, cov);
    // B：厚度 = 不透明度（薄 ⇒ 半透明，透出下面的水色/倒影；厚 ⇒ 实心白）。
    foam_alpha = thick;
    // 自身明暗：用细泡噪声去相关地压出“凹缝变暗”（不和覆盖同相，避免糊成一片）。
    float cavity = mix(0.45, 1.0, smoothstep(0.15, 0.85, n_bubble));
    // 光照：太阳漫反射（wrap diffuse，背光也不黑，× CSM 阴影）+ 天穹环境，与物体 PBR 同口径。
    float ndl = max(dot(N, uSunToward), 0.0);
    float wrap = clamp(ndl * 0.6 + 0.4, 0.0, 1.0);
    foam_lit = vec3(0.75) * cavity *
               (uSunIrradiance * wrap * sun_shadow * 0.31830988618 + foam_sky * 0.8);
}

void ShadeAboveV2(WaterSurfaceV2 s, out WaterShadeV2 o) {
    // 一次张量，两个消费者（与 V1 的分工逐条对齐）：
    //   sigma2（各向同性迹/2）→ F_eff（⇒ α / 透射率）
    //   var_p （**按视线方位投影**）→ env_lod —— 反射方向在该方位内摆动，各向同性平均会低估
    //   （2026-11-26 补：V1 一直这么做，V2 之前用了各向同性，侧风时差 2~4×）
    float sxx, sxz, szz;
    WaveSlopeTensor(s.footprint, sxx, sxz, szz);
    float sigma2 = 0.5 * max(sxx + szz, 0.0);
    // ── 探针 LOD（V1 口径）──
    // 模糊角 ≈ 2σ（镜面反射把斜率放大 2×）；σ 取「视线投影方差 + 像素内法线方差」，
    // 128² 探针的 texel 角 = (π/2)/128 · 2^lod。
    // 上限**随反射方向仰角放开**（1.5 → 3.0）：越接近天顶，探针越不可能卷进下半球的地色。
    vec2 td = s.rd.xz;
    float tdl = length(td);
    td = (tdl > 1.0e-6) ? (td / tdl) : vec2(1.0, 0.0);
    float var_p = td.x * td.x * sxx + 2.0 * td.x * td.y * sxz + td.y * td.y * szz;
    const float kEnvTexelAngle = 1.5707963268 / 128.0;
    float refl_sigma = sqrt(max(var_p, 0.0) + max(s.normal_var_px, 0.0));
    float env_lod_need = log2(max(2.0 * refl_sigma, 1.0e-6) / kEnvTexelAngle);
    float env_rdir_y = reflect(s.rd, s.N).y;
    float env_lod_cap = mix(1.5, 3.0, smoothstep(0.05, 0.35, env_rdir_y));
    float env_lod = clamp(env_lod_need, 0.0, env_lod_cap);
    if (uEnvLodOn == 0) {
        env_lod = 0.0;   // 调优开关：关掉 = 探针不模糊（纯采样靠自己平均）
    }

    // lobe 宽度 / CSM / M3 颗粒都是**逐像素**量（与样本无关）⇒ 循环外算一次：
    //   · CSM：4 个样本的水面点相差亚像素级，级联/纹素都不会变 ⇒ 1 次 trace 而不是 S 次；
    //   · M3 颗粒：hash(gl_FragCoord) 对所有样本相同 ⇒ 1 次。
    float lobe_a2 = SkinV2LobeA2(s);
    // M2 的单次散射反照率只依赖 (cos_i, a2)；a2 逐像素固定 ⇒ 把 e 也算一次，
    // 但 cos_i 逐样本变 ⇒ 只能算增益里的 e(cos_i)（保留在循环内）。
    // CSM：水面点换回世界系再查（pos_xz 是波浪局部系；y 用 level_y —— 波高 ≤ ΣA 米级，
    // 对级联选择没有影响）。
    vec3 csm_wp = vec3(s.pos_xz.x + uWaveOriginXZ.x, uWaterLevelY,
                       s.pos_xz.y + uWaveOriginXZ.y);
    float sun_shadow = CsmShadow(csm_wp, s.t, uHasCsm);
    float sparkle = 1.0;
    if (uM3On != 0) {
        float amp = clamp(1.6 * sqrt(max(lobe_a2, 0.0)), 0.0, 0.8);
        float n = SkinV2Hash12(gl_FragCoord.xy);
        sparkle = 1.0 + amp * (2.0 * n - 1.0);
    }
    // ── SSR 的采样位置（2026-11-30：per-S 横向拉丝）──
    // 每个样本 i 用**它自己的**主波残差把采样位置沿 û 的图像方向挪开，再各自取 (L, A)
    // ⇒ SSR 与 env 一样是"S 个方向各自采样、按 α 合成"，残差不再由中心像素一个值代表。
    // 只沿**水平**方向挪：竖直挪会把船那格的事实搬到没打到的像素上（幽灵倒影，11-28 已踩）。
    // 偏移恒 0（无波浪 / T = 0 / 开关关）⇒ 采样点仍在像素中心 ⇒ 逐字节等于旧 texelFetch。
    //
    // ⚠️ 这里不做别的事：不展宽、不抖射线、不改射线本身（射线只由解析法线决定）。
    // 逐样本（**固定**走这条）：每个样本一条位移，各自取 (L, A) 再按 α 合成。
    // Danis 2026-11-30 实测：S 越大越好，S=8 已经很顶；单采样（共用中心那条）明显更碎。
    SsrStreakFrame streak_frame = SsrStreakNoFrame(s.rd);
    bool streak_on = false;
    if (uSsrOn != 0 && uSsrStreakOn != 0) {
        streak_frame = SsrStreakMakeFrame(s.rd);
        streak_on = true;
    }
    // 关掉拉丝时**逐像素只取一次**（与旧实现同路径，省 S−1 次四纹素采样）。
    vec4 ssr_fixed = vec4(0.0);
    if (uSsrOn != 0 && !streak_on) {
        ssr_fixed = SsrSampleWeighted(gl_FragCoord.xy);
    }
    // 泡沫外观的天空环境色（每像素一次，高度模糊 = 整个天穹的平均辐射）：白浪是强散射漫射体，
    // 即使背光/阴影里也应是亮白（否则会变成"脏蓝黑洞"）。只在开泡沫时采；关中零开销。
    vec3 foam_sky = vec3(0.0);
    if (uFoamOn != 0) {
        foam_sky = textureLod(uEnvCube, vec3(0.0, 1.0, 0.0), 5.0).rgb * uEnvScale;
    }
    // 泡沫外观（A+B）逐像素算一次（与样本无关；亚像素样本共用一份纹理）。
    float foam_alpha = 0.0;
    vec3 foam_lit = vec3(0.0);
    if (uFoamOn != 0) {
        FoamAppearanceV2(s.pos_xz, s.N, s.footprint, sun_shadow, foam_sky, foam_alpha, foam_lit);
    }
    int S = SkinV2SampleCount();
    vec3 sum_c = vec3(0.0);
    float sum_a = 0.0;
    for (int i = 0; i < kMaxSkinSamples; ++i) {
        if (i >= S) {
            break;
        }
        SkinV2SampleGeom g = SkinV2SampleAt(s, i, S);
        float cos_i = abs(dot(g.rd, g.N));
        // 反射率：**逐样本** F（掠射时跨度极大，不能平均后再乘）。
        float F = RoughFresnelAlbedo(cos_i, sigma2, uWaterIor);
        vec3 refl = textureLod(uEnvCube, ClampReflectionAboveHorizon(reflect(g.rd, g.N)),
                              env_lod).rgb * uEnvScale;
        // SSR 替换（不叠加）：A 是装置给的覆盖率，A = 0 的行**逐字节**退回探针。
        // 这个样本用自己的残差位移取 (L, A) —— 位移为 0 时退化成单 texel（逐字节等于旧版）。
        // clamp 是防御：装置理论上给 [0,1]，但升采样权重和可能带一点浮点越界；
        // mix 的外插会把倒影提亮，属于"不该有但也不该信"的输入。
        vec4 ssr_i = ssr_fixed;
        if (streak_on) {
            ssr_i = SsrSampleWeighted(gl_FragCoord.xy +
                                      SsrStreakOffset(streak_frame, g.pos_xz, g.footprint));
        }
        if (uSsrOn != 0 && ssr_i.a > 0.0) {
            refl = mix(refl, ssr_i.rgb, clamp(ssr_i.a, 0.0, 1.0));
        }
        // 半向量随 rd 变（将来接子像素射线时每个样本一条）⇒ 逐样本算，别提到循环外。
        vec3 H = uSunToward - g.rd;
        float hlen = length(H);
        H = (hlen > 1.0e-6) ? H / hlen : vec3(0.0, 1.0, 0.0);
        // M2：多散射对账必须作用在**整条 specular BRDF** 上（环境反射 + 太阳），
        // 否则两块 specular 的能量口径不一致（2026-11-26 补的漏项）。
        float ms_gain = SkinV2MultiScatterGain(cos_i, lobe_a2, F);
        // 预乘后累加：mean(F_i·E_i) ≠ mean(E_i)·mean(F_i)。
        vec3 water_layer = F * refl * ms_gain +
                           sun_shadow * SkinV2SunSpecular(g.N, g.rd, H, F, lobe_a2, sparkle);
        float water_alpha = 1.0 - (1.0 - F) / (uWaterIor * uWaterIor);
        // ── 泡沫外观（step 2）：用逐像素算好的 (alpha, lit) 混合；白浪不透明处替掉镜面。──
        if (foam_alpha > 0.0) {
            water_layer = mix(water_layer, foam_lit, foam_alpha);
            water_alpha = mix(water_alpha, 1.0, foam_alpha);
        }
        sum_c += water_layer;
        sum_a += water_alpha;
        if (i == 0) {
            o.fresnel_debug = F;
            o.refl_debug = refl;
            o.a2_debug = lobe_a2;
        }
    }
    o.C = sum_c / float(S);
    // 透射率对样本是线性的 ⇒ alpha 平均是**正确的**（1 − mean(T_i) = mean(α_i)）。
    o.alpha = sum_a / float(S);
    o.env_lod_debug = env_lod;
}
)glsl";

// ─────────────────── 水皮 SSR 的 Query 准备趟（2026-11-27）───────────────────
//
// 只做几何：不采探针、不采 CSM、不算太阳 —— 纯粹给 SSR 装置产三张 Query 纹理。
// 输出（全分辨率三附件）：
//   0 R32F    ：水面窗口深度（与 gl_FragCoord.z 同口径；1.0 = 这一像素不查询）
//   1 RGBA16F ：**视空间**中心法线（与属性纹理同一套约定），a = 1 表示有水面
//   2 RGBA16F ：.a = roughness（装置的模糊量 + 发射线截止）；rgb 恒 0
//               （装置只读 .a，见 ssr_chain.cc 的 CHECK）。
//
// 为什么要单开一趟：装置必须在**着色之前**读到 Query（水面位置/法线），而水皮是解析
// 求交、没有 G-buffer；它自己 WBO 里那条深度是着色之后才有的，时序上用不了。
// 成本口径：一次求交 + 一次法线求值，**不跑 S 个样本、不算着色**（大约水皮 pass 的 1/3）。
inline constexpr const char* kWaterSkinV2QueryGlsl = R"glsl(
layout(location = 0) out vec4 oQueryDepth;    // R32F
layout(location = 1) out vec4 oQueryNormal;   // RGBA16F（视空间法线 + 有数据掩码）
layout(location = 2) out vec4 oQueryRough;    // RGBA16F（只读 .a = roughness）

uniform int uSsrClampNormal;         // 1 = 把 query 法线魔改到"反射方向不低于地平线"
uniform float uSsrResolutionScale;   // 1/N（与装置同值）
uniform float uSsrRoughnessToLod;    // SsrConfig::roughness_to_lod（SSR 像素 → mip 级）
uniform float uSsrRoughMax;          // rough 上限（0.35 ≈ 环境探针的 LOD cap）

void main() {
    // 默认 = 不查询（深度 1 / 无数据 / 粗糙度 0）：装置只认 a ≥ 0.25 的像素。
    oQueryDepth = vec4(1.0, 0.0, 0.0, 0.0);
    oQueryNormal = vec4(0.0, 0.0, 1.0, 0.0);
    oQueryRough = vec4(0.0, 0.0, 0.0, 0.0);

    WaterSurfaceV2 s;
    ResolveSurfaceV2(s);   // 永不 discard ⇒ 导数在这里已经求完（本 pass 之后才有分支出口）
    if (!s.hit || !s.wave_ok) {
        return;            // 水面之外（地平线以上）：这一像素不查询
    }

    // 深度拒绝：与 RejectOccludedV2 **同一口径**（这里不 discard，只标成"不查询"）。
    // 交点用 s.t（真交点）—— 与着色趟的表面位置、query 自己写出的深度同源。
    float scene_ndc = texture(uSceneDepth, gl_FragCoord.xy / uViewport).r;
    float view_z = s.t * dot(s.rd, uCamFwd);
    if (scene_ndc < kBackgroundDepth) {
        if (s.horizon_clamped) {
            return;        // 天际线钳位行：任何不透明几何都挡在它前面
        }
        float scene_z = LinearizeDepthNdc(scene_ndc, uNear, uFar);
        if (view_z > scene_z + uDepthBiasM) {
            return;        // 不透明场景挡在水面前（立柱/船体）：这一格没有水面
        }
    }

    // ① 窗口深度：与 MRT#1 同口径（1/z 线性映射；装置自己再换回 1/z）。
    //    用波浪求交的 s.t（真交点），不是平面解。
    float z_eye = max(s.t * dot(s.rd, uCamFwd), uNear);
    float ndc_z = (uFar + uNear - 2.0 * uFar * uNear / z_eye) / (uFar - uNear);
    oQueryDepth = vec4(clamp(0.5 * ndc_z + 0.5, 0.0, 1.0), 0.0, 0.0, 0.0);

    // ② query 法线（视空间）。先取中心法线，再按需要"魔改"到反射方向不低于地平线：
    //
    //    掠射水面（|rd.y| 很小）时，R.y = |rd.y| + 2·α（α = 波面朝相机的倾角）。
    //    α 为负的那一半波面会让 R 指到**水面以下** —— 物理上那是"反射到别处的水"，
    //    屏幕空间里既没有水面颜色也没有它的深度（源只有不透明几何），只能撞到海底或落空。
    //    着色趟的 env 路径对此的处理是 `ClampReflectionAboveHorizon`（把方向抬到 +1°）；
    //    SSR 这一侧必须**同口径**，否则两条路在同一像素上给的是两个不同的世界。
    //    钳位实现见 ClampNormalAboveHorizon（口径只有一份）。
    vec3 Nq = ClampNormalAboveHorizon(s.N, s.rd, uSsrClampNormal);
    // 行 = side / up / −fwd，与属性 pass 的 uWorldToView 完全同源
    // （Render 侧用的是同一个 BuildLookAt；uCamRight/uCamUp/uCamFwd 就是那三行）。
    oQueryNormal = vec4(dot(Nq, uCamRight), dot(Nq, uCamUp), -dot(Nq, uCamFwd), 1.0);

    // ③ rough：把"像素内法线方差"换算成装置的 mip 级（装置契约的既有输入，不是
    //    "未解析细节波"的补偿通道）：反射方向的抖动 2σ（镜面放大 2×）→ 屏幕像素 →
    //    SSR 像素 → mip 级（1 级 = 2 个 SSR 像素的方框平均）。
    //    上限 0.35 是刻意的：再高就已经等价于"交给探针"，而探针那条路已经更准。
    float pixel_angle = 2.0 * uTanHalfFov / uViewport.y;
    float refl_sigma = sqrt(max(s.normal_var_px, 0.0));
    float blur_screen_px = 2.0 * refl_sigma / max(pixel_angle, 1.0e-6);
    float blur_ssr_px = blur_screen_px / max(uSsrResolutionScale, 1.0e-6);
    float lod = log2(max(blur_ssr_px, 1.0));
    // uSsrRoughnessToLod = 0 的语义是"永远锐利"（与 SsrConfig 字段注释一致）：
    // 不能用 max(x, 1e-6) 除 —— 那会得到无穷大再夹到 rough_max，方向正好反了。
    float rough = (uSsrRoughnessToLod > 0.0)
                      ? clamp(lod / uSsrRoughnessToLod, 0.0, uSsrRoughMax)
                      : 0.0;

    oQueryRough = vec4(0.0, 0.0, 0.0, rough);
}
)glsl";

// ───────────────────────── 水下着色（S 个样本 → 平均）─────────────────────────
// 深海积分反射（MediumAt 到无穷远）+ F + α。需要 kWaterMediumGlsl（MediumAt）。
inline constexpr const char* kWaterSkinV2BelowGlsl = R"glsl(
// “无穷远”的射线参数（均质介质下 τ 早已饱和）。
const float kSkinV2DeepSeaRayT = 1.0e6;

void ShadeBelowV2(WaterSurfaceV2 s, out WaterShadeV2 o) {
    int S = SkinV2SampleCount();
    vec3 sum_c = vec3(0.0);
    float sum_a = 0.0;
    for (int i = 0; i < kMaxSkinSamples; ++i) {
        if (i >= S) {
            break;
        }
        SkinV2SampleGeom g = SkinV2SampleAt(s, i, S);
        float cos_i = abs(dot(g.rd, g.N));
        // 水→空气菲涅尔（含全内反射）：逐样本（环内/环外的边界正是逐样本变的）。
        float F = FresnelDielectric(cos_i, uWaterIor, 1.0);

        // 采样点在水面下 1 mm：介质是 **level_y 的水平半空间**（波浪不改介质，见 known_issue
        // §11.5），所以这里用 level_y 而不是该样本自己的置换高度 —— 与介质的几何口径一致。
        vec3 P = vec3(g.pos_xz.x, uWaterLevelY - 1.0e-3, g.pos_xz.y);
        vec3 mirror = reflect(g.rd, g.N);
        // 法线把镜像方向倾斜到水面之上时，半空间介质会立刻"出水" ⇒ S = 0 ⇒ 环内纯黑。
        // 钳到水面以下（极小负 y）：那片区域回到正常的水体自发光（与 V1 同一条）。
        if (mirror.y > -1.0e-3) {
            float xz = length(mirror.xz);
            mirror = (xz > 1.0e-6)
                         ? vec3(mirror.x * (1.0 / max(xz, 1.0e-6)), -1.0e-3,
                                mirror.z * (1.0 / max(xz, 1.0e-6)))
                         : vec3(0.0, -1.0, 0.0);
            mirror = normalize(mirror);
        }
        vec3 tau_deep;   // MediumAt 的 out 参数：深海反射只用 S，不需要 τ
        vec3 S_deep;
        MediumAt(P, mirror, kSkinV2DeepSeaRayT, tau_deep, S_deep);
        // 调试组合：相机在水下但 **medium 关闭** ⇒ 没有深海环境可反射（S_deep ≡ 0）。
        // 环外（F == 1 的精确 TIR 分支）如果仍按 α=1 覆盖会把画面盖成黑环 ⇒
        // 那里改成不覆盖（露出场景）；窗内保留 F（反射项 0、透射来自天球折射）。
        float a_i = (uHasWater == 0 && F >= 1.0) ? 0.0 : F;
        sum_c += a_i * S_deep;
        sum_a += a_i;    // 环外 Fresnel 已回到 1 ⇒ α = 1（整片替换）
    }
    o.C = sum_c / float(S);
    o.alpha = sum_a / float(S);
    o.refl_debug = vec3(0.0);   // 水下 V1 也不采集探针反射（调试模式不复用）
    o.fresnel_debug = 0.0;      // 水下 V1 也是 0（F 已折进 C/α）
    o.env_lod_debug = 0.0;
    o.a2_debug = 0.0;
}
)glsl";

// ───────────────────────── 调试 ─────────────────────────
// 只有调试 program 拼这个片段。V2 **没有** normal_var_px / var_p / footprint_a2，
// 所以 V1 的 2（像素内法线方差）退化成默认（法线色）；11/12/13 用中心样本 + MSS 口径。
inline constexpr const char* kWaterSkinV2DebugGlsl = R"glsl(
uniform int uWaveDebug;

void EmitDebugV2(WaterSurfaceV2 s, WaterShadeV2 o, int mode) {
    if (mode == 30) {
        // 泡沫密度（预实验 step 1）：红色叠加，**透明度 = 泡沫浓度**。
        // 预乘红（rgb = 红·density）+ alpha = density ⇒ 合成后 = 场景·(1−density) + 红·density。
        // 0 = 完全透明（无泡沫），1 = 实心红（泡沫最浓）。只回答「哪里、多浓」。
        float foam = FoamDensityV2(SkinV2SlopeFromNormal(s.N), s.footprint);
        oAccum  = vec4(vec3(1.0, 0.0, 0.0) * foam, foam);
        oReveal = foam;
        oDepth  = 1.0;
        return;
    }
    if (mode == 7) {
        // α（S 个样本的平均）：0.02~0.06 = 窗内，1.0 = 环外 TIR。
        oAccum  = vec4(vec3(o.alpha), 1.0);
        oReveal = 1.0;
        oDepth  = 1.0;
        return;
    }
    if (mode == 8) {
        // 中心求交是否成功（1 = ok，0 = 退化/回退平面法线）
        oAccum  = vec4(s.wave_ok ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0), 1.0);
        oReveal = 1.0;
        oDepth  = 1.0;
        return;
    }
    if (mode == 9) {
        // 中心样本的 cos_i（临界角 0.661 附近就是窗缘）
        oAccum  = vec4(vec3(s.cos_i), 1.0);
        oReveal = 1.0;
        oDepth  = 1.0;
        return;
    }
    if (mode == 6) {
        // 纯红不透明：只回答「这一像素有没有水面覆盖」
        oAccum  = vec4(1.0, 0.0, 0.0, 1.0);
        oReveal = 1.0;
        oDepth  = 1.0;
        return;
    }
    if (mode == 12) {
        // 中心样本的探针反射色（未乘 F）
        oAccum  = vec4(o.refl_debug, 1.0);
        oReveal = 1.0;
        oDepth  = 1.0;
        return;
    }
    if (mode == 13) {
        // 中心样本的反射率 F
        oAccum  = vec4(vec3(o.fresnel_debug), 1.0);
        oReveal = 1.0;
        oDepth  = 1.0;
        return;
    }
    if (mode == 14) {
        // 太阳 lobe 的 a2（满量程 0.25 ⇒ α ≤ 0.5）。用来盯「lobe 该不该在这个距离张开」。
        float v = clamp(o.a2_debug / 0.25, 0.0, 1.0);
        oAccum  = vec4(v, v, v, 1.0);
        oReveal = 1.0;
        oDepth  = 1.0;
        return;
    }
    if (mode == 11) {
        // 探针 LOD（全像素常量；上限随仰角 1.5→3.0）：0 = 不模糊，1 = LOD1.5，2 = LOD3.0
        float v = o.env_lod_debug / 1.5;
        oAccum  = vec4(v, v, v, 1.0);
        oReveal = 1.0;
        oDepth  = 1.0;
        return;
    }
    // 默认（含 2/3/4/5/10…）：中心法线可视化（N*0.5+0.5）
    oAccum  = vec4(s.N * 0.5 + 0.5, 1.0);
    oReveal = 1.0;
    oDepth  = 1.0;
}
)glsl";

// ───────────────────────── 4 个 main ─────────────────────────
inline constexpr const char* kWaterSkinV2AboveMainGlsl = R"glsl(
void main() {
    WaterSurfaceV2 s;
    ResolveSurfaceV2(s);
    RejectOccludedV2(s, false);
    WaterShadeV2 o;
    ShadeAboveV2(s, o);
    EmitWBO(o.C, o.alpha, s.t);
    // 背景折射：把**像素偏移**写进 att4（warp 趟消费）。
    // ⚠️ 存偏移而不是绝对 uv：att4 是 RGBA16F，绝对 uv≈0.5 处的 ulp ≈ 0.3 px
    //    —— 低于我们关心的 1~20 px 扰动，会把整个效果量化掉。
    //    偏移以像素为单位时 ulp 是 1e-4~1e-2 px，完全够用。
    vec3 refr = RefractionOffsetPx(s);
    oRefraction = (refr.z > 0.0) ? vec4(refr.xy, 1.0, 0.0) : vec4(0.0);
}
)glsl";

inline constexpr const char* kWaterSkinV2BelowMainGlsl = R"glsl(
void main() {
    WaterSurfaceV2 s;
    ResolveSurfaceV2(s);
    RejectOccludedV2(s, false);
    WaterShadeV2 o;
    ShadeBelowV2(s, o);
    EmitWBO(o.C, o.alpha, s.t);
    oRefraction = vec4(0.0);   // 水下机位不写折射查找（窗内是 Snell 折射天球，不是背景 HDR）
}
)glsl";

// SSR 的两个调试档（20 = 覆盖率 A，21 = 命中辐亮度 L）。**只拼进水上调试 program**
// （水下/生产的 program 里没有 uSsrReflection，拼进去会编译失败）。
// 用途：判"SSR 到底有没有在这片水面生效" —— A 全黑 = 射线没发出/没命中/被淡出吃光。
inline constexpr const char* kWaterSkinV2SsrDebugGlsl = R"glsl(
bool EmitSsrDebugV2(WaterSurfaceV2 s, int mode) {
    if (mode == 22) {
        // 反射方向的仰角符号：红 = 指向水面以下（物理上是"反射到别处的水"，
        // 屏幕空间里既不是天空也不是水面 ⇒ 只能靠 env 兜底），绿 = 指向天上。
        vec3 R = reflect(s.rd, s.N);
        oAccum = vec4(max(-R.y, 0.0) * 6.0, max(R.y, 0.0) * 6.0, 0.02, 1.0);
        oReveal = 1.0;
        oDepth = 1.0;
        return true;
    }
    if (mode != 20 && mode != 21) {
        return false;
    }
    // SSR 关闭时不要采未绑定的 sampler（GL 未定义行为）；直接给黑。
    vec4 ssr = (uSsrOn != 0) ? texelFetch(uSsrReflection, ivec2(gl_FragCoord.xy), 0)
                             : vec4(0.0);
    vec3 c = (mode == 20) ? vec3(ssr.a) : ssr.rgb;
    oAccum = vec4(c, 1.0);
    oReveal = 1.0;
    oDepth = 1.0;
    return true;
}
)glsl";

inline constexpr const char* kWaterSkinV2AboveDebugMainGlsl = R"glsl(
void main() {
    WaterSurfaceV2 s;
    ResolveSurfaceV2(s);
    RejectOccludedV2(s, uWaveDebug == 3);
    WaterShadeV2 o;
    ShadeAboveV2(s, o);
    if (!EmitSsrDebugV2(s, uWaveDebug)) {
        EmitDebugV2(s, o, uWaveDebug);
    }
    oRefraction = vec4(0.0);   // 调试档不写折射查找
}
)glsl";

inline constexpr const char* kWaterSkinV2BelowDebugMainGlsl = R"glsl(
void main() {
    WaterSurfaceV2 s;
    ResolveSurfaceV2(s);
    RejectOccludedV2(s, uWaveDebug == 3);
    WaterShadeV2 o;
    ShadeBelowV2(s, o);
    EmitDebugV2(s, o, uWaveDebug);
    oRefraction = vec4(0.0);
}
)glsl";

}  // namespace water
}  // namespace jpov

#endif  // JPOV_SRC_WATER_WATER_SKIN_V2_SHADER_H_
