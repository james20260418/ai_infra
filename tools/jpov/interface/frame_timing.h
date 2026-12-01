// JPOV FrameTiming —— per-pass 的 CPU / GPU 耗时快照（GL-free）
//
// 定位：渲染器在 Render() 里打点累计每个 pass 的 CPU 提交耗时 + GPU timer query 耗时，
// 每帧产出一份快照（本文件定义的 FrameTiming），由 JPOV::RunOnceInternal 拷进 DebugInfo，
// 最后在 DebugString() 里拼成一张对齐表（见 docs/jpov_pass_timing_design.md）。
//
// 为什么单独一个 GL-free 头：PassId / 名字 / 快照结构本身不碰任何 GL 符号，
// 可以脱离 GL context 单测（表格式、pass 枚举完整性、EMA 收敛等）。

#ifndef JPOV_INTERFACE_FRAME_TIMING_H_
#define JPOV_INTERFACE_FRAME_TIMING_H_

#include <array>
#include <cstdint>

namespace jpov {

// 渲染 pass 的固定枚举（执行顺序）。顺序即表里从上到下的顺序。
//
// 「三实心」= kShadow / kObject3d / kSsrOpaque，各自独立统计（实现细节不同）。
// 水皮 SSR 并进水皮（kWaterSkin），不单列 —— GL_TIME_ELAPSED 的 query 不能嵌套，
// 而水皮 SSR 内嵌在水皮 V2 分支里（见设计文档 §5）。
enum class PassId : int {
    kShadow = 0,
    kSky,
    kObject3d,
    kSsrOpaque,
    kParticle,
    kStrip,
    kWaterSkin,
    kFogBuild,
    kComposite,
    kHighlight,
    kBloom,
    kToneMap,
    k2d,
    kNumPasses,
};

constexpr int kNumPasses = static_cast<int>(PassId::kNumPasses);

// 枚举 → 表里显示的名字（短名，<= 11 字符以对齐）。
constexpr const char* PassName(PassId id) {
    switch (id) {
        case PassId::kShadow:    return "shadow";
        case PassId::kSky:       return "sky";
        case PassId::kObject3d:  return "object3d";
        case PassId::kSsrOpaque: return "ssr_opaque";
        case PassId::kParticle:  return "particle";
        case PassId::kStrip:     return "strip";
        case PassId::kWaterSkin: return "water_skin";
        case PassId::kFogBuild:  return "fog_build";
        case PassId::kComposite: return "composite";
        case PassId::kHighlight: return "highlight";
        case PassId::kBloom:     return "bloom";
        case PassId::kToneMap:   return "tone_map";
        case PassId::k2d:        return "2d";
        case PassId::kNumPasses: break;
    }
    return "?";
}

// 单个 pass 的耗时快照。
struct PassTiming {
    // CPU 侧耗时（EMA，ms）。本帧没跑 = 保持旧值（不衰减）。
    double cpu_ms = 0.0;
    // GPU（设备）侧耗时（EMA，ms）。读回前（前 2 帧）为 0。
    double gpu_ms = 0.0;
    // 本帧这个 pass 是否真的执行了。false ⇒ 表里显示 '-'，且不更新 EMA。
    bool active = false;
    // 是否已经读到过至少一次 GPU 结果（决定显示数字还是 '-'）。
    bool has_gpu = false;
};

// 一帧的完整耗时快照（Renderer::Render 产出，DebugInfo 消费）。
struct FrameTiming {
    std::array<PassTiming, kNumPasses> pass{};
    // 一帧 JPOV 总墙钟耗时（ms，由 RunOnceInternal 填，不在 Render 里测）。
    double total_ms = 0.0;

    // 清空所有 active / has_gpu（换帧时用），保留 EMA（跨帧平滑）。
    void ClearFlags() {
        for (PassTiming& p : pass) {
            p.active = false;
        }
    }
};

}  // namespace jpov

#endif  // JPOV_INTERFACE_FRAME_TIMING_H_
