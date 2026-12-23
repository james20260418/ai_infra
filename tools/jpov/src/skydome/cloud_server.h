// JPOV CloudServer 内部实现 —— CloudServerImpl（用户可见类见 interface/cloud_server.h）
// + CPU 调度器（M1，无 GL）+ 构造期 LUT 烘焙（M2）+ key 积分 / b_out 插值（M3）
//
// 定位：把「C1 体积云海」拆成固定步数额度的增量任务，持续产出一张**视图无关**的
// equirect 云纹理，供天球 pass 采样。C2 目标是「效果同 C1、每步开销固定、
// 总开销 ≤ 一个 SSR」。它不是现有 puff CloudRenderer（CloudCommand/WBO）那套。
//
// 与普通逐帧 pass 的差别 —— 所有节奏都以 Step 次数计，不以墙钟计：
//   · 宿主在 OneIteration 里高频调用 Step(input)，传「太阳/天色/地色/地理坐标/时间」；
//   · Server 每 B 步（Config::steps_per_key）推进一个 key；用户不知道某一步是不是
//     边界，边界上 Server 对最近一次 input 做快照；
//   · 输出通过 Output() 以 std::optional<uint32_t> 给出：nullopt = 目前没有可用输出
//     （尚未烘出第一个 key / 已 Invalidate / 已 Finalize）；
//   · 输出延迟在 [B, 2B] 步之间（插值一个旧 key），上限 2B；若输入恒定 3B 步，
//     输出必等于该输入构造的 key。跳帧只会按比例拉长墙钟延迟并放大插值误差；
//     这套契约本身不依赖 60Hz；
//   · 输入跳变（拨时间 / 传送 / 换天气）走显式 Invalidate()，丢弃 ready 状态。
//
// 对应性（LUT 与积分不错位）由结构保证，不靠时间同步：
//   每个 key 持有一份不可变 snapshot（太阳量化值 / 密度版本 / 内部 LUT 句柄），LUT 是
//   Server 内部资源、从不对外发布；积分的参数块只来自该 snapshot。对外只发布 equirect
//   结果。因此跨 snapshot 只呈现为「旧」（被允许的滞后），不会呈现为「错」。
//
// 资源（细节与显存账见 docs/jpov_cloud_server_design.md §5）：
//   Init() 向 TextureManager 一次性申请 7 张自有纹理（构造完成后显存不再变化）：
//     · 3D 噪声 RGBA8 noise_resolution³（C2 4 通道噪声体；数据来自 config.noise_voxels）
//     · 3D LUT   RGBA32F 256x256x32（raw Tup/Tsun；采样后 **0.125）
//     · equirect x5（2 ready + 2 ping-pong state = 4 ring 槽 + b_out 对外输出）
//       默认 RGBA32F（精度优先）；RGBA16F 省显存版留 TODO 对比（设计文档 §11）
//   另借用调用方的 2D 天气图（RG8: R=cover, G=type）纹理 id，不释放。
//   另有 2 张内部 carry scratch（256x256 RGBA32F，LUT 烘焙跨层 cumsum 乒乓），不计对外资源。
//
// Pre-condition（除特别标注外）：Init() 已调用且未 Finalize()；GL context 已激活。
//
// 线程 / GL 安全：Init/Step/Invalidate/Finalize 必须在**同一个 GL context 的渲染线程**
// 调用（不跨线程、不跨 context）；Step 只提交命令，不读回、不 glFinish/sync；
// context 必须比 CloudServer 活得久（析构/Finalize 时 GL 仍有效）。

#ifndef JPOV_SRC_SKYDOME_CLOUD_SERVER_H_
#define JPOV_SRC_SKYDOME_CLOUD_SERVER_H_

#include <cstdint>
#include <optional>
#include <vector>

#include "tools/jpov/interface/cloud_server.h"
#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/texture_manager.h"

namespace jpov {

// ---- CPU 调度（M1：纯整数 work-unit 计算；无 GL / 无 TM 依赖）----
//
// 对应设计文档 §7.1–§7.4。调度只决定「第几步跑哪一段子任务」，不碰 GL；
// CloudServer（M2/M3）用它的计划驱动 GPU 子任务，单测直接验证契约。
//
// 步数契约：
//   · boot 恰占 N = boot_up_steps 步：噪声上传 → 初始 LUT → 首个 key 的积分
//     （N >= 3，三个阶段各至少 1 步）；最后一步结束时 Output() 变非空。
//   · 稳态每个 key 恰占 B = steps_per_key 步（B >= 2）：
//       dirty key：前 b_lut 步烘 LUT，后 b_march 步积分；
//       clean key：b_lut = 0，b_march = B。
//   · 阶段内每条带按 floor(i * len / steps) 均分：无缺口、无重叠；
//     len < steps 时允许出现空带（该步仍计入步数）。

// 工作量估计（设计文档 §7.4）：1 unit = 1 次等效 3D 密度采样。
// 只由 Config 决定，与机器快慢、实测耗时无关。
struct CloudWorkUnits {
    uint64_t upload = 0;      // 噪声上传：noise_resolution^3
    uint64_t lut = 0;         // LUT 烘焙：lut_w * lut_h * lut_depth * (1 + sun_taps)
    uint64_t march = 0;       // 单个 key 的积分：equirect_w * equirect_h * max_march_steps
    uint64_t boot_total = 0;  // upload + lut + march（首个 key 也按最坏 key 计）
    uint64_t key_worst = 0;   // lut + march（含 LUT 重建的 key）
    uint64_t u_boot = 0;      // ceil(boot_total / boot_up_steps)
    uint64_t u_key = 0;       // ceil(key_worst / steps_per_key)
};

// 计算工作量估计（纯函数，无 GL）。
CloudWorkUnits ComputeCloudWorkUnits(const CloudServerConfig& config);

// 一个 Step 的计划：本步只做一段带（或空带）。
struct CloudStepPlan {
    enum class Task {
        kNone,         // 无任务（未产生计划的占位）
        kUploadNoise,  // 噪声 3D 上传：z 层 [band_begin, band_end)
        kBakeLut,      // LUT 3D 烘焙：z 层 [band_begin, band_end)
        kMarch,        // 视线积分：射线 [band_begin, band_end)
    };

    Task task = Task::kNone;
    int band_begin = 0;
    int band_end = 0;        // 半开区间 [band_begin, band_end)
    uint64_t work_units = 0; // 本步完成的 work unit（boot 期累加到 BuildProgress）

    bool is_boot = false;    // boot 期（含首个 key 的 LUT / 积分）
    bool key_begin = false;  // 本步是当前 key 的第 1 步（lut_dirty 在此步锁存）
    bool key_end = false;    // 本步是当前 key 的最后一步（key 结束、结果可发布）
    bool lut_dirty = false;  // 本步所属 key 是否重建 LUT
};

// 纯 CPU 调度器：按 Config 逐 Step 产出 CloudStepPlan。
// 生命周期：构造（配置校验 + Reset 到 boot 起点）→ 反复 Advance()。
class CloudScheduler {
public:
    // Pre-condition: equirect / noise / LUT / sun_taps / max_march_steps 为正；
    //   steps_per_key >= 2；boot_up_steps >= 3。
    explicit CloudScheduler(const CloudServerConfig& config);

    // 回到 boot 起点（Init / Invalidate 之后调用）：清空进度与 key 状态。
    void Reset();

    // 推进一个 Step，返回本步计划。
    // lut_dirty 只在本步开启新 key（key_begin == true）时读取；boot 期的首个 key
    // 固定为 dirty（需要初始 LUT）。非 key 首步忽略该参数。
    CloudStepPlan Advance(bool lut_dirty);

    // 是否已有可用输出（== boot 已完成；与 BuildProgress 完成同步）。
    bool OutputReady() const;

    // 构建进度（只覆盖 boot；进入稳态后保持 {total, total}）。
    CloudBuildProgress BuildProgress() const;

private:
    CloudServerConfig config_;
    CloudWorkUnits units_;

    // boot 三阶段的步数分配（构造时按工作量比例算好）。
    int boot_upload_steps_ = 0;
    int boot_lut_steps_ = 0;
    int boot_march_steps_ = 0;

    bool in_boot_ = true;
    int boot_step_ = 0;          // boot 期已走步数 [0, boot_up_steps)
    int key_step_ = 0;           // 稳态当前 key 已走步数 [0, steps_per_key)
    bool key_lut_dirty_ = false; // 当前 key 锁存的 LUT 脏标记
    int key_lut_steps_ = 0;      // 当前 key 的 LUT 步数
    int key_march_steps_ = 0;    // 当前 key 的积分步数
    bool output_ready_ = false;
    uint64_t completed_units_ = 0;
};

// 内部实现：由 JPOV::CreateCloudServer 构造并 Init(TextureManager&, ShaderManager&)。
// 用户只看到 interface/cloud_server.h 的 CloudServer（方法一一转发到这里）。
class CloudServerImpl {
public:
    using Config = CloudServerConfig;

    // 构造：只做配置校验并拷贝，**不碰 GL、不申请任何资源**。
    // 必填字段非法（尺寸非 2:1、步数 <= 0、云顶 <= 云底等）→ LOG(FATAL)。
    // 同时构造 CloudScheduler 并计算 work unit（M1）。
    explicit CloudServerImpl(const Config& config);
    ~CloudServerImpl();  // 调用 Finalize()（幂等）

    CloudServerImpl(const CloudServerImpl&) = delete;
    CloudServerImpl& operator=(const CloudServerImpl&) = delete;

    // Init：绑定 TextureManager 并**一次性**向它申请全部自有纹理（空存储，不含数据）：
    //   1x 3D RGBA8 噪声、1x 3D RGBA32F LUT、5x 2D equirect（2 ready + 2 ping-pong state + b_out；
    //   默认 RGBA32F，16F 待对比见设计文档 §11）。
    // 只调用一次；重复调用 → LOG(FATAL)。不在这里上传数据 / 烘焙 / 画任何东西——
    // 构造进度由 Step() 在每步工作量预算下推进（见设计文档 §6）。
    // 要求：weather_tex_id 非 0 且已在 texture_manager 中注册；GL context 已激活。
    // 生命周期要求：TextureManager 必须比本对象活得久（先 Finalize，再销毁 TM）。
    void Init(TextureManager& texture_manager, ShaderManager& shader_manager);

    // Step：每帧调用（OneIteration 内），调用 0 / 1 / N 次都合法。
    //   - 初始构造期：推进噪声上传 / 初始 LUT 烘焙的切片；
    //   - 稳态期：推进当前 key 的工作清单（如需重建 LUT 则先 LUT 后积分），
    //     并在有 ready key 时更新 b_out 的插值输出。
    // 每次调用消费「当前最新 input」；Step 次数决定全部进度，Server 不读墙钟。
    // Pre-condition: Init() 已调用；input.sun_dir 非零且 time_s 有限。
    void Step(const CloudInput& input);

    // Output：当前可用输出 equirect 纹理 id（默认 RGBA32F；可被天球 pass 采样）。
    //   通道：RGB = 预乘内散射 S，A = transmittance T；天球用 `S + T * sky`。
    //   nullopt = 暂无可用输出（初始构造中 / 已 Invalidate / 未 Init / 已 Finalize）。
    // 一旦返回非空，在 Invalidate()/Finalize() 前保持非空；返回的 id 在此期间有效。
    // 输出可能略旧（延迟 [B, 2B] 步），但永远内部一致（LUT 与积分同一 snapshot）；
    // b_out 的跨 key 插值对 S、T 分别做线性 lerp（不是物理插值，先按此试）。
    std::optional<uint32_t> Output() const;

    // BuildProgress：当前「从无可用输出到首个可用输出」的构建进度（确定性 work unit）。
    // 用于启动画面 / 加载条：分母 = 噪声上传 + 初始 LUT 烘培 + 首个 key 的总工作量
    // （与 Step 预算同一套整数 unit，1 unit = 1 次等效 3D 密度采样）。
    //   - total_units > 0；completed_units ∈ [0, total_units]；
    //   - completed_units == total_units ⇔ Output() 非空（同一步到达；共 boot_up_steps 步）；
    //   - 未 Init / 已 Finalize → {0, 0}；Invalidate() 后从 0 重新计到下一次可用输出；
    //   - 进度只随 Step 推进（每步固定预算），跳帧只会变慢，不会倒退或依赖墙钟。
    CloudBuildProgress BuildProgress() const;

    // Invalidate：把 Server 复位到「Init 刚完成」的初始状态（= boot 起点）。
    // 清掉所有 ready key / ping-pong 状态 / LUT / 上传进度；Output() 回 nullopt，
    // BuildProgress 回到 {0, W_boot}。之后需重新 Step 走完 boot（噪声→LUT→首个 key）。
    // 天气纹理/显存分配不动。用于参数跳变（拨时间 / 传送 / 换天气后的重启）。
    // Pre-condition: Init() 已调用。
    void Invalidate();

    // Finalize：把 Init() 申请的全部自有纹理归还给 TextureManager（tm.Release），
    // 并复位状态。幂等（可重复调用 / 可对未 Init 的对象调用）。
    // 不释放借用的 weather 纹理。
    void Finalize();

    // 内部/测试访问器：LUT / 噪声 / 输出纹理 id（M3 也要用；未 Init 时为 0）。
    uint32_t lut_texture_id() const { return lut_texture_id_; }
    uint32_t noise_texture_id() const { return noise_texture_id_; }
    uint32_t output_texture_id() const { return output_texture_id_; }

private:
    void ReleaseOwnedTextures();
    void UploadNoiseBand(int z_begin, int z_end);
    void BeginLutBake();
    void BakeLutBand(int z_begin, int z_end);
    void RenderMarchSlice(int ray_begin, int ray_end, bool init_state);
    void UpdateBlendOutput(float alpha, bool two_ready);
    void FinishKey();

    Config config_;

    // 归属关系：config_ 的拷贝归本对象；texture_manager_ / shader_manager_ 必须在
    // Finalize 前存活（ShaderManager 只在 Init 编译一次 LUT program，之后不再引用）。
    TextureManager* texture_manager_ = nullptr;
    ShaderManager* shader_manager_ = nullptr;
    bool initialized_ = false;

    // ---- M1 调度 ----
    CloudScheduler scheduler_;
    CloudWorkUnits units_;
    uint64_t build_completed_units_ = 0;  // 已实际执行（upload/LUT/march）的 work unit

    // C2 3D 噪声体数据（RGBA8，Init 从 config.noise_voxels 拷贝；boot 按 z 带上传）
    std::vector<unsigned char> noise_voxels_;

    // ---- 自有纹理（Init 申请、Finalize 释放）----
    uint32_t noise_texture_id_ = 0;
    uint32_t lut_texture_id_ = 0;
    uint32_t ready_texture_ids_[2] = {0, 0};
    uint32_t state_texture_ids_[2] = {0, 0};
    uint32_t output_texture_id_ = 0;
    // LUT 烘焙内部 scratch：2× RGBA32F 2D（乒乓 carry，存累积光深 τ）
    uint32_t carry_texture_ids_[2] = {0, 0};

    // ---- GL 资源（GL 名用 unsigned int，避免把 GL 头拖进本头文件）----
    unsigned int lut_program_ = 0;
    unsigned int march_program_ = 0;
    unsigned int blend_program_ = 0;
    unsigned int work_fbo_ = 0;   // LUT / 积分 / 混合共用（每次重挂附件）
    // uniform 位置（-1 = 未找到；GLSL 优化掉的变量不会上传）
    int u_weather_ = -1;
    int u_noise_ = -1;
    int u_carry_in_ = -1;
    int u_period_m_ = -1;
    int u_base_m_ = -1;
    int u_top_m_ = -1;
    int u_sigma_ext_ = -1;
    int u_inv_period_m_ = -1;
    int u_inv_cloud_height_ = -1;
    int u_sun_dir_ = -1;
    int u_sun_tap_step_ = -1;
    int u_sun_taps_ = -1;
    int u_lut_w_ = -1;
    int u_lut_h_ = -1;
    int u_lut_d_ = -1;
    int u_layer_ = -1;
    // LUT 烘焙状态：carry 乒乓源下标、是否正在烘焙、当前输入快照的太阳方向
    int carry_src_ = 0;
    bool lut_build_active_ = false;
    Vec3f sun_dir_{0.0f, 1.0f, 0.0f};

    // ---- M3 稳态状态机 ----
    CloudInput snapshot_{};        // key 边界锁存的输入（LUT + 积分都只读它）
    int ready_count_ = 0;          // 0/1/2 个已发布的 key
    int ready_oldest_ = 0;         // ready_ids_ 中较旧 key 的下标（count==2 时有效）
    int march_src_ = -1;           // 当前 key 状态所在 state 槽下标；-1 = 下一片为首片
    int key_steps_done_ = 0;       // 当前 key 已走步数（算 b_out alpha）
    bool output_ready_ = false;    // 首个 key 已完成（Output() 非空）
};

}  // namespace jpov

#endif  // JPOV_SRC_SKYDOME_CLOUD_SERVER_H_
