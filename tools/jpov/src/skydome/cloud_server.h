// JPOV CloudServer —— C2 体积云海的切片计算服务（头文件 / 框架，实现待后续 PR）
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
//     · 3D 噪声 R8   128x128x128
//     · 3D LUT   RG8 256x256x32（R = Tup，G = Tsun）
//     · equirect x5（2 ready + 2 ping-pong state = 4 ring 槽 + b_out 对外输出）
//       默认 RGBA32F（精度优先）；RGBA16F 省显存版留 TODO 对比（设计文档 §11）
//   另借用调用方的 2D 天气图（RG8: R=cover, G=type）纹理 id，不释放。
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

#include "tools/jpov/interface/geom.h"
#include "tools/jpov/src/texture_manager.h"

namespace jpov {

// CloudServer 构造期锁定的配置（此后不可变）。
//
// 数值默认值取自 C1 预实验配置（世界 xz 周期 48 km、云底 3 km、云顶 5 km、
// 96 步上限、LUT 256x256x32 / Tsun 16 tap x 400 m），仅供省略时使用；
// 真正要跑 C2 时建议显式填写。
struct CloudServerConfig {
    // ---- 输出 equirect（必须 2:1）----
    int equirect_width = 2048;
    int equirect_height = 1024;

    // ---- step 域契约（整数 work unit；1 unit = 1 次等效 3D 密度采样）----
    // 步切分不做「相位 ↔ 步」绑定：所有子任务（LUT cell / equirect texel / 上传片）
    // 按依赖顺序进同一个带权队列，每步取到预算 U 为止；相位边界可落在步中间。
    // 一个稳态 key 固定占用的步数 B（输出延迟上限 = 2B 步、恒定输入 settle = 3B 步）。
    // 每步预算由 Server 从「最坏 key 工作量 / steps_per_key」确定性导出；
    // 不接受耗时阈值（跳帧时 Step 次数才是可靠时钟）。
    //
    // 配参指南（估算，只用于相对配比；实际每 unit 成本不完全相同）：
    //   W_march ≈ equirect_w × equirect_h × max_march_steps
    //   W_lut   ≈ lut_w × lut_h × lut_d × sun_taps（Tsun；Tup 可忽略）
    //   默认 2048×1024 / 96 步 / 256×256×32×16 tap：W_march ≈ 201M，W_lut ≈ 34M。
    //   每步成本 ≈ (W_march + W_lut) / B；B=10 → ≈ 23.5M 采样/步（2K）。
    //   想要更轻的每帧成本就调大 B（B=30 → ≈ 7.8M/步，延迟上限随之变 60 步）；
    //   健康 60fps 且每帧调 1 次 Step 时，一个 key 的墙钟间隔 = B/60 秒。
    int steps_per_key = 10;

    // 初始构造期在多少步内完成（噪声上传 + 初始 LUT 烘焙 + 首个 key）。
    // 用户用它控制启动阶段每帧成本（W_boot ≈ W_march + W_lut）：
    //   每步成本 ≈ W_boot / boot_up_steps。
    //   · boot_up_steps = steps_per_key（默认）：启动每帧成本 ≈ 稳态每帧成本；
    //   · 不想启动卡 / 进度条要顺滑 → 调大（如 2×~6×B；60fps 下 boot 0.33~1s，
    //     2K 档约 4M~12M 采样/步）；
    //   · 想秒开 → 调小（如 B/2），单帧更重。
    //   只读 Step 次数，不读墙钟；跳帧时 boot 的墙钟时间按比例变长。
    int boot_up_steps = 10;

    // ---- 借用的输入资源 ----
    // 2D 天气图纹理 id：RG8（R = cover，G = type）。由调用方经 TextureManager 注册；
    // Server 只借用，不在 Finalize 里释放。0 = 未提供（Init() 会 FAIL）。
    uint32_t weather_tex_id = 0;

    // ---- 密度场 ----
    int noise_resolution = 128;             // 3D 噪声立方边长（周期 R8）
    float period_m = 48000.0f;              // 世界 xz 平铺周期（米）
    float cloud_base_m = 3000.0f;           // 云底高度（世界 y，米）
    float cloud_top_m = 5000.0f;            // 云顶高度（世界 y，米）
    float sigma_ext_per_m = 0.018f;         // 体消光系数（1/m）
    int max_march_steps = 96;               // 每输出 texel 沿视线的积分步数上限

    // ---- 3D LUT（RG8：R = Tup，G = Tsun）----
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
    Vec3f ground_color;     // 地色 / 地面反弹色（线性 HDR RGB）
    Vec3f observer_pos;     // 观测点世界坐标（米，y 向上；云层按 xz 周期平铺）
    double time_s = 0.0;    // 云自身演化时间（秒；宿主授时，不是墙钟）

    // 着色常数也走 input（放这里 = 每步可调，代价可忽略，自由度更大；C1 scene 参数）：
    float amb_gain = 1.0f;        // 天光强度倍率（C1: amb_gain）
    float bounce_gain = 1.0f;     // 地面反弹倍率（C1: bounce_gain）
    float haze_scale_m = 0.0f;    // 距离雾尺度（米）；必须 > 0（0 = 未设置 → Step CHECK 失败）
};

class CloudServer {
public:
    using Config = CloudServerConfig;

    // 构造：只做配置校验并拷贝，**不碰 GL、不申请任何资源**。
    // 必填字段非法（尺寸非 2:1、步数 <= 0、云顶 <= 云底等）→ LOG(FATAL)。
    explicit CloudServer(const Config& config);
    ~CloudServer();  // 调用 Finalize()（幂等）

    CloudServer(const CloudServer&) = delete;
    CloudServer& operator=(const CloudServer&) = delete;

    // Init：绑定 TextureManager 并**一次性**向它申请全部自有纹理（空存储，不含数据）：
    //   1x 3D R8 噪声、1x 3D RG8 LUT、5x 2D equirect（2 ready + 2 ping-pong state + b_out；
    //   默认 RGBA32F，16F 待对比见设计文档 §11）。
    // 只调用一次；重复调用 → LOG(FATAL)。不在这里上传数据 / 烘焙 / 画任何东西——
    // 构造进度由 Step() 在每步工作量预算下推进（见设计文档 §6）。
    // 要求：weather_tex_id 非 0 且已在 texture_manager 中注册；GL context 已激活。
    // 生命周期要求：TextureManager 必须比本对象活得久（先 Finalize，再销毁 TM）。
    void Init(TextureManager& texture_manager);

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
    struct Progress {
        uint64_t completed_units = 0;
        uint64_t total_units = 0;
    };
    Progress BuildProgress() const;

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

private:
    Config config_;

    // 归属关系：config_ 的拷贝归本对象；texture_manager_ 必须在 Finalize 前存活。
    TextureManager* texture_manager_ = nullptr;
    bool initialized_ = false;
};

}  // namespace jpov

#endif  // JPOV_SRC_SKYDOME_CLOUD_SERVER_H_
