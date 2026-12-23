// JPOV Renderer — OpenGL 复杂度消化器
#ifndef JPOV_RENDERER_H_
#define JPOV_RENDERER_H_

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "tools/jpov/interface/render_command.h"
#include "tools/jpov/interface/camera.h"
#include "tools/jpov/interface/frame_timing.h"
#include "tools/jpov/interface/gltf_object.h"
#include "tools/jpov/interface/window_info.h"
#include "tools/jpov/src/fog/fog_composite_renderer.h"
#include "tools/jpov/src/fog/fog_renderer.h"
#include "tools/jpov/src/water/water_skin_renderer.h"
#include "tools/jpov/src/water/water_skin_v2_renderer.h"
#include "tools/jpov/src/water/water_refraction_warp.h"
#include "tools/jpov/src/water/water_refraction_warp_mask.h"
#include "tools/jpov/src/particles/particle_renderer.h"
#include "tools/jpov/src/strip/strip_renderer.h"
#include "tools/jpov/src/smaa/smaa_renderer.h"
#include "tools/jpov/src/ao/ao_renderer.h"
#include "tools/jpov/src/csm_v2/csm_v2.h"
#include "tools/jpov/src/outlier_lut/outlier_lut_renderer.h"
#include "tools/jpov/src/ssr/ssr_opaque_reflection.h"
#include "tools/jpov/src/font2d/font_renderer.h"
#include "tools/jpov/src/debug_overlay/debug_overlay_renderer.h"
#include "tools/jpov/src/instance_buffer.h"
#include "tools/jpov/src/instanced/instanced_object_attrs.h"
#include "tools/jpov/src/instanced/instanced_object_renderer.h"
#include "tools/jpov/src/gltf_loader.h"
#include "tools/jpov/src/mesh_manager.h"
#include "tools/jpov/src/object3d/object3d_renderer.h"
#include "tools/jpov/src/primitives2d/primitives2d_renderer.h"
#include "tools/jpov/src/primitives3d/primitives3d_renderer.h"
#include "tools/jpov/src/skeleton/skeleton_renderer.h"
#include "tools/jpov/src/shader_manager.h"
#include "tools/jpov/src/skydome/sky_renderer.h"
#include "tools/jpov/src/skeleton/skeleton_manager.h"
#include "tools/jpov/src/skeleton/skinning_shader.h"
#include "tools/jpov/src/texture_manager.h"
#include <glog/logging.h>

struct GLFWwindow;

namespace jpov {

// 3D 渲染目标全部为单采样（1×）：曾用 4× MSAA（仅 Linux），2026-10-14 起完整移除
//（MSAA 的非颜色附件 resolve 在拾取 id / 场景深度 / 玻璃上引入过多坑）。当前不做
// 任何抗锯齿；后续如需 AA 走纯后处理（如 SMAA），不侵入渲染目标。
struct Renderer {
    static constexpr int kMaxFboDim = 4096;
    static constexpr int kMaxStreamVertices = 120000;

    Renderer();
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    void Init(const std::vector<std::tuple<const char*, int, const char*>>& font_entries,
              const std::vector<std::tuple<const char*, int, const char*>>& default_fonts,
              const ShadowConfig& shadow_cfg);
    void BeginFrame(int render_w, int render_h);
    void Render(const RenderCommandList& cmds, const WindowInfo& winfo);

    // 把 debug HUD 文本画到**主 FBO 的最上层**（必须在 Render() 之后调用）。
    //
    // 用内置 8x8 点阵字体（不依赖 app 注册的 TTF），纯白色，左上角起排、'\n' 换行。
    // 之所以单独一个方法而不是一条渲染指令：debug HUD 是引擎自身状态的可视化，
    // 不该混进用户的 RenderCommandList（见 interface/debug_info.h 的说明）。
    // 画在 Render() 之后 ⇒ 落在 fbo_ 上 ⇒ Present / SaveScreenshot 都会带上它。
    //
    // Pre-condition: Init() 已调用；当前绑定的是主 FBO（Render() 返回后的状态）
    void DrawDebugOverlay(std::string_view text, int glyph_scale);

    void Present(GLFWwindow* window, int window_width, int window_height);
    void SaveScreenshot(int win_w, int win_h, const char* path);
    void SaveScreenshotToBuffer(int win_w, int win_h, std::vector<uint8_t>* out_pixels);

    // ---- per-pass 耗时统计（见 interface/frame_timing.h + docs/jpov_pass_timing_design.md）----
    // Render() 里每个 pass 前后打点（CPU steady_clock + GPU timer query），每帧更新
    // frame_timing_。RunOnceInternal 读走快照填 DebugInfo。
    // TimePassBegin/End 公开是为了让 renderer.cc 里（匿名命名空间的）RAII 守卫能调用；
    // 用户不应直接调它们。
    const FrameTiming& frame_timing() const { return frame_timing_; }
    void TimePassBegin(PassId id);
    void TimePassEnd(PassId id);

    TextureManager& GetTextureManager() { return texture_mgr_; }

    ShaderManager& GetShaderManager() { return shader_mgr_; }

    MeshManager& GetMeshManager() { return mesh_mgr_; }

    // 上一次拾取查询的结果（方法甲：渲染时填入 last_pick_，下帧读取）。
    const PickResult& last_pick() const { return last_pick_; }

    // 测量文本以指定字号的绘制宽度（像素），语义与 DrawText2D 的布局推进
    // 完全一致（pen 水平终点 = 光标 X）。alias 空串 → 首个注册字体；
    // 未知别名 → crash（与 DrawText2D 的字体查找一致）。
    // 供交互层（如 UI 输入框光标）用真实字体进宽定位，避免单一字符常数
    // 对混合 Latin/CJK 文本失效（Latin≈0.4em / CJK≈0.69em，0.6em 偏宽）。
    // Pre-condition: font_size > 0
    float MeasureTextWidth(const std::string& alias, const std::string& text,
                           float font_size);

    // ========== glTF 模型加载（用户可见入口） ==========
    //
    // LoadGltf: 从 .gltf/.glb 文件加载整个模型并上传 GPU 资源。
    //   - 内部调用纯净 loader（tinygltf → MeshData/材质路径，无 GL）
    //   - 用 MeshManager 上传几何、TextureManager 上传贴图
    //   - 多 mesh / 共享贴图自动去重
    //   - ORM (metallicRoughnessTexture) 自动拆分为 AO/Roughness/Metallic
    //   - 返回 GltfObject（资源独占，见 gltf_object.h）
    //
    // 返回的 GltfObject 用 RenderCommandList::DrawGltfObject() 渲染，
    // 用 ReleaseGltf() 释放。
    //
    // Pre-condition: GL context 已激活（Init 之后）
    // 失败: 返回空 GltfObject（empty()）。
    // options.unit_meters：源文件长度单位 → 米（<=0 = 按文件自述 / 规范默认米）。
    // 2026-10-22：进 JPOV 一律米，详见 gltf_loader.h 的「单位铁律」。
    GltfObject LoadGltf(const std::string& path, const GltfLoadOptions& options = {});

    // ReleaseGltf: 释放一个 GltfObject 占用的全部 GPU 资源。
    //
    // 仅释放本 gltf 加载时创建的资源（独享约定，见 gltf_object.h）。
    // 同一 gltf 重复调用安全（Manager Release 幂等）。
    // Pre-condition: GL context 已激活（或正在析构）
    void ReleaseGltf(const GltfObject& gltf);

private:
    unsigned int fbo_ = 0, color_tex_ = 0, stream_vbo_ = 0;
    // Strip3D 专用 VBO（见 CreateStreamVBO）。
    unsigned int strip_vbo_ = 0;
    // 流式绘制 VAO（GL_POINTS 高亮回填等）：core profile 下顶点属性需绑定 VAO
    // 才合法。与 stream_vbo_ 一起 CreateStreamVBO 生成、Finalize 销毁。
    unsigned int stream_vao_ = 0;
    int fbo_w_ = 0, fbo_h_ = 0;

    unsigned int tile_index_tex_ = 0;
    int tile_grid_w_ = 0, tile_grid_h_ = 0, tile_tex_w_ = 0, tile_tex_h_ = 0;

    // 点光源数据纹理（RGBA32F，255 列 × 3 行；见 src/lights_texture.h）。
    // 首次用到时建（EnsureLightDataTexture），析构时销毁。
    unsigned int light_data_tex_ = 0;

    // ---- per-pass 耗时累计器（见 interface/frame_timing.h）----
    // frame_timing_：EMA 后的耗时快照 + active/has_gpu 标志（每帧 Render 更新）。
    // gpu_timer_：每 pass 3 槽的 GL timer query 环形池（读回落后写 2 帧）。
    // timing_frame_：Render() 调用计数（query 环形下标）。pass_cpu_start_：当前 pass 的 CPU 起点。
    FrameTiming frame_timing_;
    struct GpuTimerPool {
        unsigned int query[3] = {0, 0, 0};
        bool issued[3] = {false, false, false};
    };
    std::array<GpuTimerPool, kNumPasses> gpu_timer_;
    int timing_frame_ = 0;
    std::chrono::steady_clock::time_point pass_cpu_start_;
    // 每帧开始读回 2 帧前的 GPU query 结果（不阻塞）。
    void TimingReadback();

    unsigned int out_fbo_ = 0, out_color_tex_ = 0;
    int out_w_ = 0, out_h_ = 0;

    unsigned int fbo_3d_ = 0, color_tex_3d_ = 0, depth_tex_3d_ = 0;
    int fbo_3d_w_ = 0, fbo_3d_h_ = 0;

    // HDR 3D FBO（MRT：颜色 RGBA16F + 场景深度 R32F，另挂 depth buffer）：3D 内容
    // （天空 + object3d + primitives3d + 蒙皮 + 3D 文本）统一渲染目标，可存 >1.0 的
    // HDR 亮度。渲染完成后由统一后处理 pass（tone map）压缩到 LDR。
    //
    // ⭐ 第二颜色附件（COLOR_ATTACHMENT1，R32F）= 「场景深度」：值 = gl_FragCoord.z
    //   （窗口空间 NDC 深度 ∈ [0,1]，reversed-Z：0=远平面/背景；需线性深度用相机 near/far 反算）。
    //   动机（2026-09-30）：llvmpipe 下 shader 采 depth texture 不可靠（见
    //   EnsureShadowFBO 的 2026-08-17 踩坑注释）——直接把场景深度当普通颜色附件写出，
    //   供后续 pass（体积雾深度裁剪 / 软粒子 / DOF）用普通 texture() 采样，绕开该坑。
    //   每个写入本 FBO 的 3D shader 都必须写该附件（否则其像素深度未定义）。
    // SSR 的属性目标（全分辨率 RGBA16F：.xy 视空间法线，.a mask）。只在开了 SSR 时才建；
    // 深度附件**复用 HDR FBO 的 depth 纹理**（只读它做 LEQUAL 测试，不写）。
    unsigned int ssr_attr_fbo_ = 0, ssr_attr_tex_ = 0;
    // 属性目标附件 1（RGBA16F）：rgb = F0，a = roughness —— 逐像素材质（2026-11-02）。
    unsigned int ssr_attr_mat_tex_ = 0;
    int ssr_attr_w_ = 0, ssr_attr_h_ = 0;
    unsigned int ssr_attr_depth_tex_ = 0;   // 缓存当时挂的深度纹理句柄（变了要重建 FBO）
    SsrOpaqueReflection ssr_opaque_reflection_;
    // 水皮自己的 SSR 装置实例（2026-11-27）。**刻意不复用上面那个**：
    //   · 装置内部缓冲（降采样/柱体/mip/反射图）每份 ~20 MB，两个消费者各自一份更干净；
    //   · 复用同一个实例能跑（结果在用完就消费），但那等于引入"必须先合成实心、再跑水皮"
    //     的隐式调用顺序 —— 谁把两段调换一下就会静默拿到别人的反射图。
    SsrChain water_ssr_chain_;
    SsrV3Renderer water_ssr_v3_;   // 水皮 SSR 的 V3（纯 DDA）装置

    unsigned int fbo_hdr_ = 0, color_tex_hdr_ = 0, depth_tex_hdr_ = 0;
    unsigned int scene_depth_tex_hdr_ = 0;   // MRT #1（普通单采样 R32F 纹理）
    // MRT #2：ambient/间接光项（RGBA16F）。实心 pass 把 ambient 单独写这里，
    // AO 合成时只乘这一项（other + ambient×AO），避免 AO 压到直光/高光。
    unsigned int color_ambient_tex_hdr_ = 0;
    int fbo_hdr_w_ = 0, fbo_hdr_h_ = 0;

    // 折射 mask：水皮 pass 之后、合成之前算；同一帧供 warp 做源/命中判定。
    unsigned int fbo_refr_warp_mask_ = 0, refr_warp_mask_tex_ = 0;
    int fbo_refr_warp_mask_w_ = 0, fbo_refr_warp_mask_h_ = 0;

    // 折射 warp：背景拷贝（输入）+ 输出（color0 = 原 HDR 颜色纹理，
    // color1 = 折射后的场景深度）。尺寸变化才重建。
    unsigned int fbo_hdr_bgcopy_ = 0, color_tex_hdr_bgcopy_ = 0;
    unsigned int color_tex_hdr_ambient_bgcopy_ = 0;   // bgcopy FBO 附件1（MRT#2 ambient 副本）
    int fbo_hdr_bgcopy_w_ = 0, fbo_hdr_bgcopy_h_ = 0;
    unsigned int fbo_refr_warp_ = 0, refr_depth_tex_ = 0;
    int fbo_refr_warp_w_ = 0, fbo_refr_warp_h_ = 0;

    // ── 透明累积缓冲（TAB, Transparency Accumulation Buffer）──
    // 「TAB」= 一次 OIT 用的多附件透明累积缓冲（accum/reveal/additive），被粒子 / 体积火 /
    // 条带共用同一套代数（命名与各环节合法性见 docs/jpov_volumetric_fire_design.md §11–§12）。
    // ⚠️ `Renderer` **不再持有** TAB：原来的玻璃那一份（`glass_fbo_` + accum/reveal/depth）
    //   随 object3d 玻璃 pass 一起于 2026-10-27 移除；现在每个使用方（粒子 / 体积火 / 条带）
    //   自己持有一份 `WboTarget`（见 src/wbo/wbo_target.h），尺寸与附件按需申请。

    // 太阳正交阴影 pass 的级联 FBO + 深度贴图（RenderCommandList.sun 有值时创建）。
    // 每一级联独立 FBO/深度纹理/尺寸，数量 = ShadowConfig::cascade_count。
    // tex 实为 RGBA32F 颜色纹理（存光空间 ndc.z），rb 为配套 depth renderbuffer
    //（仅遮挡测试用，见 EnsureShadowFBO）。
    std::vector<CascadeFBO> shadow_fbos_;   // 长度 = cascade_count（每帧按配置重建）
    float shadow_vp_[ShadowConfig::kMaxCascades][16]; // 各级联光空间 ViewProj
    // 各级联光空间“线性深度矩阵”（DepthProj*view）：DepthProj = diag(1,1,-1,1)+z平移(+d_center)
    // 使 (DepthProj*view*worldPos).z = fwd·(pos-target) = 沿光轴以主视锥中心为 0 的线性深度（米），
    // “越大=越深（远离光）”。depth 0 点在主视锥中心；depth pass 存这个 z，主 pass 用同一 z 比较，
    // 两端一致且不经 near/far 归一化。
    float shadow_depth_vp_[ShadowConfig::kMaxCascades][16];
    // 各级联「单纹素世界边长」（米）= max(正交盒 x 跨度, y 跨度) / cascade_sizes[c]。
    // DrawShadowPass 每帧算，供 shader 算逐 tap 接收面深度梯度（receiver-plane bias）。
    float shadow_texel_world_[ShadowConfig::kMaxCascades] = {0.0f};
    ShadowConfig shadow_cfg_;               // 当前生效的阴影配置（Init 传入）

    // CSM V2（RenderCommandList::use_csm_v2 为真时使用；懒初始化，与 v1 互斥）。
    // 旧 shadow_fbos_/shadow_vp_/... 在 V2 生效时一律不参与；消费端读 csm_v2_data_。
    std::unique_ptr<CsmV2> csm_v2_;
    CsmV2ShadowData csm_v2_data_;           // 本帧快照（valid=false ⇒ 消费端走旧路径）
    // 逐级联剔除的命中下标表（跨帧复用，只存下标、不复制命令）。
    std::vector<uint32_t> shadow_caster_object_idx_;
    std::vector<uint32_t> shadow_caster_instanced_idx_;
    std::vector<uint32_t> shadow_caster_skinned_idx_;

    void EnsureFBO(int w, int h);
    void EnsureOutputFBO(int w, int h);
    void Ensure3DFBO(int w, int h);
    void EnsureHDRFBO(int w, int h);
    // 折射 mask：全分辨率 R16F，水皮覆盖 ∩ 水皮z < 实心z。尺寸变化才重建。
    void EnsureRefrWarpMask(int w, int h);
    void DestroyRefrWarpMask();
    // 折射 warp：背景 HDR 拷贝 + 输出目标（color0 就地写回、color1 折射后深度）。
    void EnsureHdrBgCopy(int w, int h);
    void DestroyHdrBgCopy();
    void EnsureRefrWarp(int w, int h);
    void DestroyRefrWarp();
    // SSR 属性 pass 的目标（全分辨率 + 复用 HDR 的深度附件）。尺寸/深度句柄变化时重建。
    void EnsureSsrAttrFBO(int w, int h);
    // 把所有 object3d（+ 蒙皮反射体）再画一遍，写视空间法线 + reflector mask
    // （LEQUAL 深度测试）。返回 false = 本帧**一个反射体都没有**且 `need_for_source=false`
    // （连 FBO 都没建）⇒ 调用方必须把整条 SSR 链路跳过，见函数注释。
    // need_for_source：本帧没有 `ssr_reflector` 时仍需这份属性纹理（水皮 SSR 拿它当
    // **源法线**：射线会不会扎进某张面，靠的是所有遮挡物的视空间法线）。
    bool DrawSsrAttrPass(const RenderCommandList& cmds, int w, int h, bool need_for_source);
    void EnsureShadowFBO(const ShadowConfig& cfg);
    void DestroyFBO();
    void DestroyOutputFBO();
    void Destroy3DFBO();
    void DestroyHDRFBO();
    void DestroyShadowFBO();
    void CompileShaders();
    void CreateStreamVBO();
    void Draw3DCommands(const RenderCommandList& cmds, int fbo_w, int fbo_h);
    void DrawShadowPass(const RenderCommandList& cmds, const DirectionalLight& sun);
    // CSM V2 的 shadow pass（独立路径；与 DrawShadowPass 二选一，见 Render）。
    void DrawShadowPassV2(const RenderCommandList& cmds, const DirectionalLight& sun);

    // 拾取：color-ID pass。cmds.pick.enabled 时，把 picking_id>0 的物体用
    // 纯色 ID shader 画进离屏 pick FBO，glReadPixels 解码光标像素 → last_pick_。
    // fbo_w/fbo_h 为 3D FBO 尺寸；vp_x/y/w/h 为当前生效的 viewport（窗口坐标）。
    void DrawPickingPass(const RenderCommandList& cmds, int fbo_w, int fbo_h,
                         float vp_x, float vp_y, float vp_w, float vp_h);

    // 高亮 pass：3D 内容全部画完后统一执行的一个独立子步骤（与 shadow pass / tone map pass 并列）。
    // 三大 renderer 的「highlight」命令（per-command 整批高亮）画进独立单采样 R8 mask
    // （关深度 → 含遮挡的总外包络），blit 场景 color 到 color-only 单采样 hl FBO，
    // 再用**一个全屏 GPU pass** 做“掩膜方形膨胀 ⊖ 自身 = 边缘环”，把边框色混合叠回
    // （hl_color_tex_）。返回叠加了高亮的纹理，供 tone map pass 作为输入。
    // 调用前提：use_hdr=true（HDR 3D FBO 已存在），且 cmds.highlight_style 有值。
    unsigned int DrawHighlightPass(const RenderCommandList& cmds,
                                   int fbo_w, int fbo_h);
    void EnsureHighlightFBO(int w, int h);
    void DestroyHighlightFBO();
    void EnsureHighlightMaskFBO(int w, int h);
    void DestroyHighlightMaskFBO();
    // 可分离膨胀的水平中间结果（R8，与 mask 同尺寸）；垂直趟在 composite 里完成。
    void EnsureHighlightDilateFBO(int w, int h);
    void DestroyHighlightDilateFBO();

    // Bloom（辉光）pass：HDR 高亮提取→多级半分辨率降采样模糊→上采样叠加
    // →加回 HDR 原图。确定性后处理，在 tone map **之前**工作。
    // 输入 hdr_input_tex（单采样浮点 HDR 纹理），返回加回辉光后的 HDR 纹理
    //（同输入尺寸的 bloom_work_tex_，供 tone map pass 采样）。
    // 调用前提：use_hdr=true，且 cmds.bloom 有值且 enabled。
    // 无 bloom 时返回原 hdr_input_tex（零开销零回归）。
    unsigned int DrawBloomPass(const RenderCommandList& cmds,
                               const BloomConfig& cfg,
                               unsigned int hdr_input_tex,
                               int hdr_w, int hdr_h);
    void EnsureBloomChain(int full_w, int full_h, int levels);
    void DestroyBloomChain();

    // ---- 环境镜面（IBL specular）的天空 cubemap ----
    // Renderer 每帧在 cmds.env_specular 有值时把天空渲成一张 size²的 cubemap
    //（6 个面，只含大气色，下半球用地色），三份 PBR 着色器按 reflect(-V,N) 采样。
    // 尺寸固定不随窗口变，故不参与分辨率重建，只在首次使用时建一次。
    void EnsureSkyEnvCube(int size);
    void DestroySkyEnvCube();

    float mvp_[16];
    ShaderManager shader_mgr_;

    // 拾取查询结果（上一次 DrawPickingPass 的 outcome）。
    // 每帧在 DrawPickingPass 中覆盖；未发起查询时保持 hit=false。
    PickResult last_pick_;

    // 拾取离屏 FBO（RGBA8 颜色 + depth renderbuffer），尺寸 = 3D FBO。
    unsigned int pick_fbo_ = 0, pick_tex_ = 0, pick_depth_rb_ = 0;
    int pick_fbo_w_ = 0, pick_fbo_h_ = 0;

    // 拾取 internal id → 用户 picking_id 的映射表（三大 renderer 分区分表，见
    // render_command.h 的 kPickIdBase*）。每帧 DrawPickingPass 重建；不开 pick 时保持空。
    std::vector<uint32_t> pick_table_object3d_;
    std::vector<uint32_t> pick_table_skinned_;
    std::vector<uint32_t> pick_table_instanced_;

    // 高亮叠加 FBO：color-only 单采样（RGBA16F）。blit 场景 color 到此处后，
    // 在此用全屏 GPU pass 叠加恒定像素宽边框（掩膜膨胀求边缘环）。
    // 完成后其颜色纹理作为 tone map 的输入。
    unsigned int hl_fbo_ = 0, hl_color_tex_ = 0;
    int hl_fbo_w_ = 0, hl_fbo_h_ = 0;

    // 高亮剪影 mask：单色（R8）纹理 + 独立 FBO（color-only），存被高亮物体的
    // 不扩张剪影（白=物体，黑=背景）。供随后的可分离膨胀 pass 采样。
    unsigned int hl_mask_tex_ = 0, hl_mask_fbo_ = 0;
    int hl_mask_w_ = 0, hl_mask_h_ = 0;

    // 高亮膨胀的水平中间结果（R8）：horizontal dilation 写这里，
    // composite 趟再做垂直方向并合成边框。两张同尺寸纹理 ≈ 2×W×H 字节。
    unsigned int hl_dilate_tex_ = 0, hl_dilate_fbo_ = 0;
    int hl_dilate_w_ = 0, hl_dilate_h_ = 0;

    // Bloom（辉光）链：levels 级半分辨率 FBO + 纹理（大小 1/2, 1/4, 1/8, ...）。
    //   bloom_texs_[0] = 半分辨率：prefilter 高亮提取 + 上采样累加终点。
    //   bloom_texs_[1..] = 逐级减半的降采样/模糊级。
    //   bloom_work_tex_ = 与 HDR 同尺寸的临时纹理，存放加回辉光后的结果，
    //                    作为 tone map 的输入。
    // 生命周期随渲染尺寸变化（EnsureBloomChain 按需重建）。
    std::vector<unsigned int> bloom_texs_;
    std::vector<unsigned int> bloom_fbos_;
    std::vector<int> bloom_level_w_;
    std::vector<int> bloom_level_h_;
    unsigned int bloom_work_fbo_ = 0, bloom_work_tex_ = 0;
    int bloom_work_w_ = 0, bloom_work_h_ = 0;

    // 环境镜面的天空 cubemap（RGBA16F + mip 链）+ 只挂一个颜色附件的逐面 FBO。
    // 生命周期：首次用到时建（EnsureSkyEnvCube），Finalize 时销毁；不随窗口尺寸重建。
    unsigned int blue_noise_tex_ = 0;   // 128×128 R8 蓝噪声（tonemap dither）
    unsigned int sky_env_tex_ = 0, sky_env_fbo_ = 0;
    int sky_env_size_ = 0;
    // 上采样累加后，最终辉光所在的 acc 纹理（L0 分辨率），供 composite 采样。
    unsigned int bloom_final_tex_ = 0;
    // 上采样累加用的乒乓缓冲（acc_a/acc_b 各半分辨率，随链一起分配）。

    unsigned int SolidProg();
    unsigned int TextProg();
    unsigned int ImageProg();
    // 2D 板材（SDF 圆角矩形 + 边框剖面 + 材质平铺/翻书，见 src/plate2d）。
    unsigned int PlateProg();
    unsigned int Solid3DProg();
    unsigned int Text3DProg();
    unsigned int DrawObject3DProg();
    unsigned int DrawObject3DProgFull();
    // alpha-test（cutout）变体：与上面两同源，仅多一个 JPOV_ALPHA_CUTOUT 宏（含 discard）。
    unsigned int DrawObject3DProgCutout();
    unsigned int DrawObject3DProgFullCutout();
    // 静态批量实例 program（InstancedObjectRenderer::kMeshVs3dPBR*Instanced + 同模块 kMeshFs3dPBR）。
    unsigned int DrawInstancedObjectProg();
    unsigned int DrawInstancedObjectProgFull();
    // alpha-test（cutout）实例变体：同源，仅多一个 JPOV_ALPHA_CUTOUT 宏（含 discard）。
    unsigned int DrawInstancedObjectProgCutout();
    unsigned int DrawInstancedObjectProgFullCutout();
    unsigned int ShadowProg();
    // alpha-test（cutout）阴影变体：同源，仅多一个 JPOV_ALPHA_CUTOUT 宏（含 discard）。
    unsigned int ShadowProgCutout();
    unsigned int TonemapProg();
    unsigned int PickProg();
    unsigned int BloomPrefilterProg();
    unsigned int BloomDownsampleProg();
    unsigned int BloomUpsampleProg();
    unsigned int BloomCompositeProg();
    // 蒙皮渲染 program（kSkinnedVs + SkeletonRenderer::kMeshFs3dPBR）。
    unsigned int SkinnedMeshProg();
    // alpha-test（cutout）蒙皮变体：同源，仅多一个 JPOV_ALPHA_CUTOUT 宏（含 discard）。
    unsigned int SkinnedMeshProgCutout();
    // 蒙皮阴影 program（kSkinnedShadowVs + SkeletonRenderer::kShadowFs，深度专用）。
    unsigned int SkinnedShadowProg();
    // alpha-test（cutout）蒙皮阴影变体：同源，仅多一个 JPOV_ALPHA_CUTOUT 宏（含 discard）。
    unsigned int SkinnedShadowProgCutout();
    // 实例版阴影 program（InstancedObjectRenderer::kShadowVsInstanced + 同模块 kShadowFs，深度专用）。
    unsigned int InstancedShadowProg();
    // alpha-test（cutout）实例阴影变体：同源，仅多一个 JPOV_ALPHA_CUTOUT 宏（含 discard）。
    unsigned int InstancedShadowProgCutout();
    // 拾取 program：各 renderer 主 VS（定义 JPOV_PICK → 输出 render_internal_id）+ 共享 kPickIdFs。
    //   三大 renderer 各一对（opaque / cutout）；cutout 追加 JPOV_ALPHA_CUTOUT（镂空 discard）。
    unsigned int PickObject3DProg();
    unsigned int PickObject3DCutoutProg();
    unsigned int PickInstancedProg();
    unsigned int PickInstancedCutoutProg();
    unsigned int PickSkinnedProg();
    unsigned int PickSkinnedCutoutProg();
    // 高亮掩膜 program：各 renderer 主 VS（不带 JPOV_PICK）+ 共享 kHighlightFs；各一对（opaque/cutout）。
    unsigned int HighlightObject3DProg();
    unsigned int HighlightObject3DCutoutProg();
    unsigned int HighlightInstancedProg();
    unsigned int HighlightInstancedCutoutProg();
    unsigned int HighlightSkinnedProg();
    unsigned int HighlightSkinnedCutoutProg();
    // 高亮膨胀+合成（全屏三角形）。
    unsigned int HighlightCompositeProg();
    unsigned int HighlightDilateHProg();

    // 独立蒙皮子渲染器：蒙皮主 pass / 蒙皮阴影 pass 均委托给它，
    // 与 Object3DRenderer 在 renderer 层面平级（互不依赖）。
    SkeletonRenderer skeleton_renderer_;

    // 雾场烘焙子渲染器（点状雾体；froxel 屏幕空间摊销）。单一自包含，与 object3d 平级。
    // 见 src/fog/。
    FogRenderer fog_renderer_;
    // 雾的合成趟（雾场 + 0..N 个透明层交替积分）。与「烘场」分开两个类，
    // 见 src/fog/fog_composite_renderer.h。
    FogCompositeRenderer fog_composite_;
    // 水皮（界面层）：只产层，合成交给 fog_composite_ 的「场段 ↔ 层」交替积分。
    // V1 / V2 是**两份独立的 pass**，由 `WaterWaves::v2` 二选一（docs/jpov_water_skin_v2_design.md）。
    WaterSkinRenderer water_skin_renderer_;
    WaterSkinV2Renderer water_skin_v2_renderer_;
    // 折射的两个全屏 pass（产 mask / 重采样背景）。
    WaterRefractionWarpMask water_refraction_warp_mask_;
    WaterRefractionWarp water_refraction_warp_;
    ParticleRenderer particle_renderer_;
    // 半透明条带（effect pass，与粒子平级）。
    StripRenderer strip_renderer_;
    // SMAA 后处理抗锯齿子渲染器（tone map 之后、2D 之前的最后一站）。见 src/smaa/。
    SmaaRenderer smaa_renderer_;
    // 离群点（坏点）修复子渲染器：与 SMAA 同一张桌子，**排在 SMAA 之前**（先修坏点
    // 再抗锯齿；反过来 AA 会把单点坏点摊成灰斑，判据失效）。见 src/outlier_lut/。
    OutlierLutRenderer outlier_lut_renderer_;
    // 屏幕空间 AO（GTAO + 同面降噪）：不透明 3D（含 SSR）之后、透明层/雾之前。
    // 见 src/ao/。
    AoRenderer ao_renderer_;

public:
    // ---- 骨架（SkeletonManager）注册 / 取用 ----
    // 注册一种骨架（流式）：只申请显存 + 记 pose 总数，不接收 poses。
    //   之后按 SkeletonUploadSliceCount() 逐片调 FillSkeletonManagerSlice；
    //   未完整前引用它的 draw 被跳过（不报错、不 crash）。
    //   thickness_scaling_config / partial_rotation_config 同旧 RegisterSkeleton。
    // Pre-condition: Init() 已调用（GL context 激活）；type.Validate() 通过；pose_count > 0。
    uint32_t RegisterUnfilledSkeletonManager(
        const SkeletonType& type, int pose_count,
        std::array<std::vector<int>, kNumThicknessGroup> thickness_scaling_config = {},
        std::array<std::string, kNumPartialRotation> partial_rotation_config = {});
    // FillSkeletonManagerSlice: 烘焙并上传第 slice_index 片（行带）。
    //   poses 为全量 poses（size 必须 == 注册时 pose_count；只读本片 pose 区间）。
    //   允许乱序、重复填；完整之后不能再填。
    // Pre-condition: Init() 已调用；skeleton_id 为 RegisterUnfilledSkeletonManager 返回且未完整。
    void FillSkeletonManagerSlice(uint32_t skeleton_id, int slice_index,
                                  const std::vector<SkeletonPose>& poses);

    // RegisterSkeleton: 一次性注册（SkeletonType + 一整包 pose）。
    //   【安全检查附件】旧路径，新代码请用 RegisterUnfilledSkeletonManager + 逐片 Fill。
    //   内部持 skeleton_id → SkeletonManager（唯一针，资源在注册时构造/上传 GL）。
    //   thickness_scaling_config: 骨架级「部位粗细」全局配置（至多 8 个关节组，每组一串关节
    //     index；空 = 该骨架不做粗细）。校验在 SkeletonManager ctor 里立即做（越界/一骨两组
    //     → FATAL）。几何表由 SkeletonManager 自己从骨架导出，不走本接口。
    //   partial_rotation_config: 骨架级「部位额外旋转」全局配置（至多 2 个关节名，每名一条
    //     旋转通道；空 = 该骨架不做额外旋转）。校验同样在 SkeletonManager ctor 里立即做。
    // Pre-condition: Init() 已调用（GL context 激活）；type.Validate() 通过；poses 非空。
    uint32_t RegisterSkeleton(
        const SkeletonType& type, std::vector<SkeletonPose> poses,
        std::array<std::vector<int>, kNumThicknessGroup> thickness_scaling_config = {},
        std::array<std::string, kNumPartialRotation> partial_rotation_config = {});
    // 取 skeleton_id 对应的 SkeletonManager（无则 nullptr）。
    SkeletonManager* GetSkeleton(uint32_t skeleton_id);

    // 释放骨架（析构 SkeletonManager，回收纹理；槽位回收复用）。
    // 未注册 / id 非法 → 静默忽略。释放后该 id 上再 DrawMeshWithSkeleton 会 LOG(FATAL)
    // （找不到 manager），故调用方需保证不再引用。
    void ReleaseSkeleton(uint32_t skeleton_id);

    // 主 pass 执行一条蒙皮指令（Draw3DCommands 的 kSkinnedMesh case 调用）。
    void DrawSkinnedMeshCommand(const SkinnedMeshCommand& cmd,
                                const RenderCommandList& cmds,
                                int fbo_w, int fbo_h);

    TextureManager texture_mgr_;
    FontRenderer font_renderer_;
    // debug HUD 的内置点阵字体渲染器（自带 128x48 GL_R8 图集，与 FontRenderer 无关）。
    DebugOverlayRenderer debug_overlay_renderer_;
    MeshManager mesh_mgr_;

    // per-instance 数据缓冲（Instanced draw 用）。分两组、互不复用：
    //   ★ 由**渲染器持有、跨 draw 复用** —— 实例数据属于「这次 draw」，不属于任何 mesh
    //     （见 src/instance_buffer.h 顶部为何不能挂在 GPUMesh 上）。
    //   同一 buffer 在主 pass / shadow pass / pick / highlight 间复用：GL draw 同步提交，
    //   每个 draw 前紧接一次 Upload，故各 pass 不会互相踩。
    //
    // —— 蒙皮（skeleton）路径：spec 见 src/instance_buffer.h 的 kInstance*AttrSpec ——
    InstanceBuffer instance_model_buf_{kInstanceModelAttrSpec};             // loc7..10 = mat4
    InstanceBuffer instance_pose_ids_buf_{kInstancePoseIdsAttrSpec};        // loc11    = vec4(4 float)
    InstanceBuffer instance_misc_buf_{kInstanceMiscAttrSpec};               // loc12    = uvec4(uint8 视图)
    InstanceBuffer instance_partial_buf_{kInstancePartialAttrSpec};         // loc13    = uvec4(8 half)
    InstanceBuffer instance_partial_lag_buf_{kInstancePartialLagAttrSpec};  // loc14    = uvec4(8 half)
    InstanceBuffer instance_pos_lag_buf_{kInstancePosLagAttrSpec};          // loc15    = uvec4(8 half)
    //
    // —— 静态实例（InstancedObjectRenderer）路径：spec 见 src/instanced/instanced_object_attrs.h ——
    //   与蒙皮路径**彻底解耦**（各自的 buffer + 各自的 spec），使其布局可独立演进
    //   （如植被的 per-instance 颜色 / 摆动相位），不被蒙皮布局重排拖累。
    InstanceBuffer instanced_object_model_buf_{instanced_object::kModelAttrSpec};  // loc7..10 = mat4
    // 逐实例风：loc11 = (风向.xyz, 吹倒比例)、loc15 = (相位, 摆幅倍数, 频率倍数, 阵风相位)。
    InstanceBuffer instanced_object_wind_dir_blow_buf_{
        instanced_object::kWindDirBlowAttrSpec};
    InstanceBuffer instanced_object_wind_params_buf_{instanced_object::kWindParamsAttrSpec};
    // 逐实例 tint 调色板（loc12/13 = vec3 颜色，loc14 = 0/1 开关）；全批关闭时不挂载。
    InstanceBuffer instanced_object_tint0_buf_{instanced_object::kTint0AttrSpec};
    InstanceBuffer instanced_object_tint1_buf_{instanced_object::kTint1AttrSpec};
    InstanceBuffer instanced_object_tint_enabled_buf_{instanced_object::kTintEnabledAttrSpec};
    // 骨架注册表：skeleton_id = vector 下标（M1 单骨架/无释放够用；后续再上 IdAllocator 复用）。
    std::vector<std::unique_ptr<SkeletonManager>> skeleton_managers_;

private:
    // 把已构造的 SkeletonManager 放入骨架槽（优先复用空槽）；返回 skeleton_id（≥1）。
    uint32_t AddSkeletonManager(std::unique_ptr<SkeletonManager> mgr);
};

}  // namespace jpov

#endif
