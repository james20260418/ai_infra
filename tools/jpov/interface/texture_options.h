// JPOV TextureOptions —— 纹理采样选项（公开类型）
//
// 出现在 JPOV::RegisterTexture / RegisterTextureFromMemory 的签名里，属于对外
// 交互类型，因此定义在 interface/（此前它藏在 src/texture_manager.h 里，
// 用户「能调用、却写不出参数类型」）。
//
// 字段语义与实现（GPU 采样状态、覆盖率保持 mipmap）都在 TextureManager 里，
// 本文件只负责把类型暴露出来。默认值 = 全部关闭 = 保持既有行为。

#ifndef JPOV_INTERFACE_TEXTURE_OPTIONS_H_
#define JPOV_INTERFACE_TEXTURE_OPTIONS_H_

namespace jpov {

// TextureManager 纹理采样选项（默认全关 = 保持既有行为）。
//   mipmap: true → 生成 mipmap 链 + MIN_FILTER=GL_LINEAR_MIPMAP_LINEAR
//                   （三线性），大透视平铺面（如地面）防摩尔纹/闪烁。
//                   切片 API 下由调用方填完切片后调 GenerateMipMap。
//   repeat: true → WRAP_S/T=GL_REPEAT，纹理平铺（UV 超 [0,1] 周期重复）；
//                   false → GL_CLAMP_TO_EDGE（默认，UV>1 拉边缘色）。
//   alpha_coverage: 覆盖率保持的 alpha mipmap（见下），专治 alpha cutout（MASK）贴图
//                   远景「变稀 / 整片消失」。
struct TextureOptions {
    // 覆盖率保持（coverage-preserving）alpha mipmap。
    //
    // 仅对 alpha cutout（glTF alphaMode=MASK）贴图有意义：这类贴图的片元保留判据是
    // 「采样 alpha >= 材质 alpha_cutoff」。GL 的 glGenerateMipmap 线性平均会把透明
    // 背景的 alpha 拉低 → 高层 mip 的覆盖率低于 mip0 → 远景叶卡变稀/消失。
    //
    // enabled: true → mip 链由 CPU 手写（见 coverage_mipmap.h）：颜色照常盒式平均，
    //   alpha 逐级按覆盖率反解阈值后二值化，令每级覆盖率恒等于 mip0。需 mipmap=true。
    // cutoff: 覆盖率反解阈值，**必须与材质的 alpha_cutoff 一致**（enabled 时 ∈(0,1)）。
    struct AlphaCoverage {
        bool enabled = false;
        float cutoff = 0.5f;
    };
    bool mipmap = false;
    bool repeat = false;
    AlphaCoverage alpha_coverage;
};

}  // namespace jpov

#endif  // JPOV_INTERFACE_TEXTURE_OPTIONS_H_
