// JPOV CloudServer —— C2 体积云海的切片计算服务（用户可见接口）
//
// 定位：把「C1 体积云海」拆成固定步数额度的增量任务，持续产出一张**视图无关**的
// equirect 云纹理，供天球 pass 采样。所有节奏都以 Step 次数计，不以墙钟计：
//   · 宿主在 OneIteration 里高频调用 Step(input)，传太阳 / 天色 / 地色 / 地理坐标 / 时间；
//   · 每 B = steps_per_key 步推进一个 key；用户不需要关心某一步是不是边界；
//   · Output() 返回 std::optional<uint32_t>（纹理 id）：nullopt = 暂时没有可用输出
//     （尚未完成启动 / 已 Invalidate / 已 Finalize / 未初始化）；
//   · 输出延迟 [B, 2B] 步，输出永远内部一致（LUT 与积分同一 snapshot）。
//   · 输入跳变（拨时间 / 传送 / 换天气）走显式 Invalidate()，回到启动起点重跑。
//
// 用户通过 JPOV::CreateCloudServer(config) 创建（见 include/jpov/jpov.h）；
// 返回的对象由调用方以 unique_ptr 持有，析构时自动 Finalize（归还自有纹理）。
// GPU 实现细节、资源清单与切片公式见 docs/jpov_cloud_server_design.md。

#ifndef JPOV_INTERFACE_CLOUD_SERVER_H_
#define JPOV_INTERFACE_CLOUD_SERVER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

#include "tools/jpov/interface/geom.h"

class JPOV;

namespace jpov {

// 仅用于 CloudServer 私有 Init 的签名（由 JPOV 友元调用）；用户 API 不会出现这些类型。
class TextureManager;
class ShaderManager;

// CloudServer 构造期锁定的配置（此后不可变）。
//
// 数值默认值取自 C1 预实验配置（世界 xz 周期 48 km、云底 3 km、云顶 5 km、
// 96 步上限、LUT 256x256x32 / Tsun 16 tap x 400 m），仅供省略时使用；
// 真正要跑 C2 时建议显式填写。
struct CloudServerConfig {
    // ---- 输出 equirect（必须 2:1；纹理坐标 v=0 = 天顶，u=0.5 → +X）----
    int equirect_width = 2048;
    int equirect_height = 1024;

    // ---- step 域契约（整数 work unit；1 unit = 1 次等效 3D 密度采样）----
    // 一个稳态 key 固定占用的步数 B（输出延迟上限 = 2B 步、恒定输入 settle = 3B 步）。
    // 必须 >= 2：dirty key 至少要 1 步烘 LUT + 1 步积分。
    // 步切分（见设计文档 §7.4）：dirty key 先在 [1, B-1] 里选使单步峰值工作量最小的
    // b_lut（前 b_lut 步烘 LUT、后 B-b_lut 步积分）；clean key 全 B 步积分。
    // 每步预算由 Server 从「最坏 key 工作量 / steps_per_key」确定性导出；
    // 不接受耗时阈值（跳帧时 Step 次数才是可靠时钟）。
    //
    // 配参指南（估算，只用于相对配比；实际每 unit 成本不完全相同）：
    //   W_march ≈ equirect_w × equirect_h × max_march_steps
    //   W_lut   ≈ lut_w × lut_h × lut_d × (1 + sun_taps)
    //   默认 2048×1024 / 96 步 / 256×256×32×16 tap：W_march ≈ 201M，W_lut ≈ 35.7M。
    //   每步成本 ≈ (W_march + W_lut) / B；B=10 → ≈ 23.7M 采样/步（2K）。
    //   想要更轻的每帧成本就调大 B（B=30 → ≈ 7.8M/步，延迟上限随之变 60 步）；
    //   健康 60fps 且每帧调 1 次 Step 时，一个 key 的墙钟间隔 = B/60 秒。
    int steps_per_key = 10;

    // 初始构造期在多少步内完成（噪声上传 + 初始 LUT 烘焙 + 首个 key）。
    // 必须 >= 3：噪声上传 / 初始 LUT / 首个 key 三个阶段各至少 1 步，按比例分配步数。
    // 用户用它控制启动阶段每帧成本（W_boot = W_upload + W_lut + W_march）：
    //   每步成本 ≈ W_boot / boot_up_steps。
    //   · boot_up_steps = steps_per_key（默认）：启动每帧成本 ≈ 稳态每帧成本；
    //   · 不想启动卡 / 进度条要顺滑 → 调大（如 2×~6×B；60fps 下 boot 0.33~1s，
    //     2K 档约 4M~12M 采样/步）；
    //   · 想秒开 → 调小（如 B/2；最低 3），单帧更重。
    //   只读 Step 次数，不读墙钟；跳帧时 boot 的墙钟时间按比例变长。
    int boot_up_steps = 10;

    // ---- 借用的输入资源 ----
    // 2D 天气图纹理 id：RG8（或 RGBA8，只采样 .rg；R = cover，G = type）。由调用方通过 JPOV::RegisterTexture
    // 注册（需周期平铺：TextureOptions.repeat = true）；Server 只借用，不在 Finalize 里释放。
    // 0 = 未提供（创建时 CHECK 失败）。
    uint32_t weather_tex_id = 0;

    // ---- 密度场 ----
    int noise_resolution = 128;             // 3D 噪声立方边长（周期 RGBA8；C2 对比用 256）
    // C2 预实验 3D 噪声体数据（RGBA8：R=LF Perlin-Worley, G=HF Perlin-Worley,
    // B=LF Worley, A=HF Worley；周期）。分辨率 noise_resolution^3，布局与
    // UploadTexture3DRegion 一致（z 切片连续，每片 y 行 × x 列 × RGBA）。
    // 由调用方提供；Server 在 Init 拷贝一份（256³ 约 64 MiB），boot 期间按 z 层带上传。
    // 参考素材：tools/jpov/assets/cloud_server/（C1 预实验 tex_cover/tex_type + 噪声 atlas）。
    // Pre-condition: noise_voxels 非空且 noise_voxels_bytes == noise_resolution³ × 4
    //   （创建时 CHECK 失败）。
    const unsigned char* noise_voxels = nullptr;
    size_t noise_voxels_bytes = 0;
    float period_m = 48000.0f;              // 世界 xz 平铺周期（米）
    float cloud_base_m = 3000.0f;           // 云底高度（世界 y，米）
    float cloud_top_m = 5000.0f;            // 云顶高度（世界 y，米）
    float sigma_ext_per_m = 0.018f;         // 体消光系数（1/m）
    float max_dist_m = 60000.0f;            // 视线最远距离（米；超过截断，末 20% 渐隐）
    int max_march_steps = 96;               // 每输出 texel 沿视线的积分步数上限

    // ---- 3D LUT（RGBA32F：raw Tup / Tsun，采样后 **0.125）----
    int lut_width = 256;
    int lut_height = 256;
    int lut_depth = 32;
    int sun_taps = 16;                      // Tsun 沿太阳方向采样点数
    float sun_tap_step_m = 400.0f;          // Tsun 采样间距（米）
};

// 每步输入的高频光学 / 地理量。宿主每帧（每个 Step）传一次；只有 key 边界上的
// 那一次会被快照，其余只覆盖「最新输入」。
struct CloudInput {
    Vec3f sun_dir;          // 指向太阳的单位向量（世界空间，y 向上）
    Vec3f sun_color;        // 太阳辐亮度（线性 HDR RGB）
    Vec3f sky_amb_top;      // 天光天顶色（线性 HDR RGB）
    Vec3f sky_amb_horizon;  // 天光地平色（线性 HDR RGB）
    Vec3f sky_horizon;      // 天空地平线色（haze / 背景用；C1 scene sky_horizon）
    Vec3f ground_color;     // 地色 / 地面反弹色（线性 HDR RGB）
    Vec3f observer_pos;     // 观测点世界坐标（米，y 向上；云层按 xz 周期平铺）
    double time_s = 0.0;    // 云自身演化时间（秒；宿主授时，不是墙钟）

    // 着色常数也走 input（放这里 = 每步可调，代价可忽略，自由度更大；C1 scene 参数）：
    float amb_gain = 1.0f;        // 天光强度倍率（C1: amb_gain）
    float bounce_gain = 1.0f;     // 地面反弹倍率（C1: bounce_gain）
    float haze_scale_m = 0.0f;    // 距离雾尺度（米）；必须 > 0（0 = 未设置 → Step CHECK 失败）
};

// 构建进度（确定性 work unit；契约见 CloudServer::BuildProgress）。
struct CloudBuildProgress {
    uint64_t completed_units = 0;
    uint64_t total_units = 0;
};

// CloudServer：云海切片计算服务。由 JPOV::CreateCloudServer() 创建（unique_ptr 持有）。
//
// 线程 / GL 安全：Step / Output / BuildProgress / Invalidate / Finalize 必须在
// **同一个 GL context 的渲染线程**调用（不跨线程、不跨 context）；Step 只提交命令，
// 不读回、不 glFinish/sync；JPOV（及其 GL context）必须比本对象活得久。
//
// 实现进度：M2 纹理申请 / 噪声上传 / LUT 烘焙；M3 已落首个 key 积分、稳态 key 状态续算
// 与 b_out 插值（Output() 在 boot 完成后返回 RGBA32F equirect：RGB=S, A=T）。
class CloudServer {
public:
    using Config = CloudServerConfig;

    ~CloudServer();

    CloudServer(const CloudServer&) = delete;
    CloudServer& operator=(const CloudServer&) = delete;
    CloudServer(CloudServer&&) = delete;
    CloudServer& operator=(CloudServer&&) = delete;

    // Step：每帧调用（OneIteration 内），调用 0 / 1 / N 次都合法。
    //   - 初始构造期：推进噪声上传 / 初始 LUT 烘焙的切片；
    //   - 稳态期：推进当前 key 的工作清单（如需重建 LUT 则先 LUT 后积分），
    //     并在有 ready key 时更新 b_out 的插值输出。
    // 每次调用消费「当前最新 input」；Step 次数决定全部进度，Server 不读墙钟。
    // Pre-condition: 已创建；input.sun_dir 非零且 time_s 有限；haze_scale_m > 0。
    void Step(const CloudInput& input);

    // Output：当前可用输出 equirect 纹理 id（默认 RGBA32F；可被天球 pass 采样）。
    //   通道：RGB = 预乘内散射 S，A = transmittance T；天球用 `S + T * sky`。
    //   nullopt = 暂无可用输出（启动中 / 已 Invalidate / 已 Finalize）。
    // 一旦返回非空，在 Invalidate()/Finalize() 前保持非空；返回的 id 在此期间有效。
    // 输出可能略旧（延迟 [B, 2B] 步），但永远内部一致（LUT 与积分同一 snapshot）；
    // b_out 的跨 key 插值对 S、T 分别做线性 lerp（不是物理插值，先按此试）。
    std::optional<uint32_t> Output() const;

    // BuildProgress：当前「从无可用输出到首个可用输出」的构建进度（确定性 work unit）。
    // 用于启动画面 / 加载条：分母 = 噪声上传 + 初始 LUT 烘焙 + 首个 key 的总工作量
    // （1 unit = 1 次等效 3D 密度采样）。
    //   - total_units > 0；completed_units ∈ [0, total_units]；
    //   - completed_units == total_units ⇔ Output() 非空（同一步到达；共 boot_up_steps 步）；
    //   - 已 Finalize → {0, 0}；Invalidate() 后从 0 重新计到下一次可用输出；
    //   - 进度只随 Step 推进（每步固定预算），跳帧只会变慢，不会倒退或依赖墙钟。
    CloudBuildProgress BuildProgress() const;

    // Invalidate：把 Server 复位到初始状态（= boot 起点）。
    // 清掉所有 ready key / ping-pong 状态 / LUT / 上传进度；Output() 回 nullopt，
    // BuildProgress 回到 {0, W_boot}。之后需重新 Step 走完 boot（噪声→LUT→首个 key）。
    // 天气纹理/显存分配不动。用于参数跳变（拨时间 / 传送 / 换天气后的重启）。
    void Invalidate();

    // Finalize：归还本对象持有的全部自有纹理并复位状态；幂等。
    // 不释放借用的 weather 纹理。析构时自动调用，一般无需手动调。
    void Finalize();

private:
    friend class ::JPOV;

    // 私有：由 JPOV::CreateCloudServer() 调用。
    explicit CloudServer(const CloudServerConfig& config);
    void Init(TextureManager& texture_manager, ShaderManager& shader_manager);

    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace jpov

#endif  // JPOV_INTERFACE_CLOUD_SERVER_H_
