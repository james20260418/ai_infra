// JPOV TextureManager — GPU 纹理生命周期管理
//
// 管理 2D RGBA8 纹理的内存申请 / 切片上传 / mip 生成 / 去重缓存 / 释放，
// 以及 C2 云服务需要的空渲染目标（RGBA16F/32F 2D）与 3D 纹理（R8/RG8）原语。
// 作为 Renderer 的内部组件，不直接暴露给用户。
// 用户通过 JPOV::RegisterTexture* / RegisterUnfilledTexture / FillSubTexture /
// GenerateMipMap / ReleaseTexture 间接使用。
//
// 纹理 ID:
//   - 外部纹理 ID 为 uint32_t，由 TextureManager 分配。
//   - 内部映射到 GL 纹理对象（GLuint）。
//   - 纹理 ID 在 TextureManager 析构时全部释放。
//
// 切片上传（所有上传路径的唯一底层实现）:
//   - RegisterUnfilledTexture 申请全 0 的 RGBA8 纹理（level 0）。
//   - FillSubTexture 按 CPUTexture 的切片编号逐片写 level 0。
//   - GenerateMipMap 由 level 0 生成完整 mip 链（alpha_coverage 由内部 CPU 链上传，
//     不走公开 GenerateMipMap）。
//   - LoadFromFile / FromMemory / FromPixels 全部组合自这三步。
//
// 去重:
//   - LoadFromFile 对同一绝对路径只加载一次，返回相同 ID。
//   - FromMemory / FromPixels 对同一 key 只上传一次（key 由调用方给，如内嵌图内容哈希）。
//   - Register 按 gl_tex 去重；RegisterUnfilledTexture 不查重。

#ifndef JPOV_TEXTURE_MANAGER_H_
#define JPOV_TEXTURE_MANAGER_H_

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "tools/jpov/interface/cpu_texture.h"
#include "tools/jpov/interface/id_allocator.h"
#include "tools/jpov/interface/texture_options.h"

namespace jpov {

// 纹理格式（C2 原语用；既有 2D 路径为 kRGBA8）。
enum class TextureFormat {
    kRGBA8,    // 2D 默认
    kR8,       // 3D 单通道（噪声）
    kRG8,      // 3D 双通道（LUT: R=Tup, G=Tsun）/ weather
    kRGBA16F,  // 2D 渲染目标（半精度）
    kRGBA32F,  // 2D 渲染目标（全精度，默认）
};

// 3D 纹理 wrap 模式（采样器固定 LINEAR、无 mip）。
enum class TextureWrap {
    kClampToEdge,
    kRepeat,
};

class TextureManager {
public:
    TextureManager() = default;
    ~TextureManager();

    TextureManager(const TextureManager&) = delete;
    TextureManager& operator=(const TextureManager&) = delete;

    // LoadFromFile: 从图片文件（PNG/JPEG…）加载纹理到 GPU。
    //
    // CPUTexture::DecodeFile（stb_image）解码后走切片组合路径：
    // RegisterUnfilledTexture → 逐片 FillSubTexture → mip 链。
    // 同一「路径 + 选项」组合只加载一次，后续调用返回相同 ID（去重）；
    // 同一路径以不同选项加载 → 视为不同纹理。
    // 加载失败（文件不存在 / 解码失败）→ crash。
    //
    // Pre-condition: GL context 已激活
    // Pre-condition: path 非空
    uint32_t LoadFromFile(const std::string& path,
                          const TextureOptions& opts = {});

    // FromMemory: 从**内存里的编码图片字节**（PNG/JPEG…）加载纹理到 GPU。
    //
    // 用于「本来就在内存里」的图（如 glb 内嵌贴图的 bufferView 字节）——**不再经临时文件**
    // （文件法不可靠：全局可写路径 + 同名覆盖）。内部走 CPUTexture::Decode
    // （stbi_load_from_memory）解码后与 LoadFromFile 走同一条切片上传路径。
    // key：去重身份（同一 key+opts 只加载一次、只上传一次）；调用方应给**内容相关**的键
    //   （如内容哈希或资产内 image 下标），不要用可能与别的图重名的东西。
    //
    // Pre-condition: GL context 已激活；encoded 非空；key 非空。
    uint32_t FromMemory(const std::vector<unsigned char>& encoded,
                        const std::string& key, const TextureOptions& opts = {});

    // FromPixels: 从**已解码的 RGBA 像素**直接上传（跳过图片编/解码）。
    //
    // 用于「本来就在内存里、且无需再编码」的图（如 ORM 拆包/occlusion 烘焙后的像素）。
    // 以 CPUTexture::View 借用像素内存（不拷贝），走同一条切片上传路径。
    //
    // Pre-condition: GL context 已激活；rgba 指向 width*height*4 字节；width>0；height>0；key 非空。
    uint32_t FromPixels(const unsigned char* rgba, int width, int height,
                        const std::string& key, const TextureOptions& opts = {});

    // RegisterUnfilledTexture: 申请一张全 0 的 RGBA8 纹理（显存已分配、内容清零）。
    //
    // 不参与去重，直接分配新 id。采样选项（mipmap / repeat）在这里就设好：
    //   - mipmap=true 时 MIN_FILTER 立刻设为三线性；在 GenerateMipMap 之前纹理
    //     mip 链不完整，GL 规范规定采样返回黑色（不会 crash）。
    //   - 未填区域恒为 0（Register 时清零，不是驱动未定义内容）。
    //
    // Pre-condition: GL context 已激活；width > 0；height > 0；
    //   alpha_coverage.enabled 时 mipmap 必须为 true 且 cutoff ∈ (0,1)。
    //   注意：公开的 JPOV::RegisterUnfilledTexture 拒绝 alpha_coverage；
    //   alpha_coverage 仅由本管理器的组合路径（RegisterTexture*/FromMemory）使用。
    uint32_t RegisterUnfilledTexture(int width, int height,
                                     const TextureOptions& opts = {});

    // RegisterUnfilledTexture（格式版本）：支持 2D 的 kRGBA8 / kRGBA16F / kRGBA32F。
    // 切片规则与 RGBA8 相同（512 KiB 行带；RGBA16F 8B/px、RGBA32F 16B/px）。
    // Pre-condition: GL context 已激活；width/height > 0；
    //   format ∈ {kRGBA8, kRGBA16F, kRGBA32F}；alpha_coverage 仅 kRGBA8。
    uint32_t RegisterUnfilledTexture(int width, int height, TextureFormat format,
                                     const TextureOptions& opts = {});

    // FillSubTexture: 按 CPUTexture 的切片编号，把一片行带写入纹理 level 0。
    //
    // 切片编号/region 完全由 src.slice(slice_index) 决定（512 KiB 行带，见 cpu_texture.h）。
    // 允许乱序、重复填同一片（后写覆盖先写）。
    //
    // Pre-condition: GL context 已激活；id 为本管理器拥有的纹理；
    //   src.width()/height() 与注册时一致；0 <= slice_index < src.slice_count()。
    void FillSubTexture(uint32_t id, int slice_index, const CPUTexture& src);

    // FillSubTexture（RGBA32F 版本）：按 CPUTextureF32 的切片编号写入 level 0 一片。
    // Pre-condition: id 为 RegisterUnfilledTexture(..., kRGBA32F) 返回的纹理；
    //   src.width()/height() 与注册一致；0 <= slice_index < src.slice_count()。
    void FillSubTexture(uint32_t id, int slice_index, const CPUTextureF32& src);

    // GenerateMipMap: 由 level 0 生成完整 mip 链（填完所有切片后再调）。
    //
    // 不适用于 alpha_coverage 纹理（其 mip 链要 CPU 源，走 RegisterTexture/FromMemory 组合路径）。
    //
    // Pre-condition: GL context 已激活；id 为本管理器拥有的纹理；
    //   注册时 opts.mipmap == true；opts.alpha_coverage.enabled == false。
    void GenerateMipMap(uint32_t id);

    // CreateRenderTarget2D: 申请一张空的 2D 渲染目标（RGBA16F / RGBA32F）。
    //
    // - owned=true（Release / 析构时 glDeleteTextures）
    // - 采样固定 LINEAR / CLAMP_TO_EDGE / 无 mip；内容未定义（不保证为 0）
    // - 渲染：用 GetGLTexture(id) 取 GL 名挂 FBO；写方自己保证覆盖
    //
    // Pre-condition: GL context 已激活；width/height > 0；
    //   format ∈ {kRGBA16F, kRGBA32F}。
    uint32_t CreateRenderTarget2D(int width, int height, TextureFormat format);

    // CreateTexture3D: 申请一张空的 3D 纹理（R8 / RG8 / RGBA8 / RGBA16F / RGBA32F）。
    //
    // - owned=true；采样固定 LINEAR / 无 mip；wrap 由 wrap 指定
    // - 内容未定义；用 UploadTexture3DRegion 按 z 层带填入（或作为渲染目标）
    //
    // Pre-condition: GL context 已激活；width/height/depth > 0；
    //   format ∈ {kR8, kRG8, kRGBA8, kRGBA16F, kRGBA32F}。
    uint32_t CreateTexture3D(int width, int height, int depth, TextureFormat format,
                             TextureWrap wrap);

    // UploadTexture3DRegion: 把 z 层带 [z_begin, z_end) 的连续数据写入 3D 纹理。
    //
    // 数据布局：连续 z 切片，每片 height 行 × width 体素（行主序、无 padding）；
    //   R8 = 1 字节/体素；RG8 = 2 字节/体素（R,G 交错）。
    // 允许乱序/重复写同一带（后写覆盖先写）。
    //
    // Pre-condition: GL context 已激活；id 为本管理器拥有的 3D 纹理；
    //   0 <= z_begin < z_end <= depth；data 非空。
    void UploadTexture3DRegion(uint32_t id, int z_begin, int z_end,
                               const unsigned char* data);

    // UploadTextureSubRect: 把一块 RGBA 子矩形写进 2D 纹理 level 0（已支持的 2D 格式）。
    //
    // 数据布局：每 texel 依 entry.format：kRGBA8 = 4 uchar；kRGBA16F = 4 half；
    //   kRGBA32F = 4 float（行紧凑，无 padding）。
    // 低层原语：供调用方按自己的切法（如骨架 pose atlas 的 512 KiB 行带）分段上传——
    //   不走 CPUTexture / CPUTextureF32 的整图切片编号（两者切片规则本等价：2048 宽=16 行/片）。
    // 允许乱序/重复写同一区域（后写覆盖先写）。
    //
    // Pre-condition: GL context 已激活；id 为本管理器拥有的 owned 2D 纹理；
    //   0 <= x、x + width <= 纹理宽、0 <= y、y + height <= 纹理高；width/height > 0；pixels 非空。
    void UploadTextureSubRect(uint32_t id, int x, int y, int width, int height,
                              const void* pixels);

    // Register: 直接注册已有 GL 纹理。
    //
    // 调用者自行管理 GL 纹理生命周期（创建/释放）。
    // TextureManager 只记录尺寸信息，析构时不 delete 此纹理。
    // 同一 gl_tex 重复注册 → 返回已有 ID（按 gl_tex 查重）。
    //
    // Pre-condition: gl_tex 非 0
    // Pre-condition: width > 0, height > 0
    uint32_t Register(uint32_t gl_tex, int width, int height);

    // GetSize: 查询纹理尺寸。
    //
    // 返回 true 表示纹理已注册，width/height 被填充。
    // 返回 false 表示纹理 ID 不存在。
    bool GetSize(uint32_t id, int* width, int* height) const;

    // GetGLTexture: 获取纹理 ID 对应的 GL 纹理对象。
    //
    // 返回 0 表示纹理 ID 不存在。
    uint32_t GetGLTexture(uint32_t id) const;

    // Release: 释放纹理。
    //
    // 对于 LoadFromFile 加载的纹理：glDeleteTextures + 移除缓存。
    // 对于 Register 注册的外部纹理：仅移除记录，不 delete GL 纹理。
    //
    // 纹理 ID 不存在 → 静默忽略（允许重复释放）。
    void Release(uint32_t id);

private:
    struct Entry {
        uint32_t gl_tex = 0;
        int width = 0;
        int height = 0;
        int depth = 1;                 // 3D 纹理的深度；2D = 1
        bool is_3d = false;            // true = 3D 纹理（绑定目标 GL_TEXTURE_3D）
        TextureFormat format = TextureFormat::kRGBA8;
        bool owned = false;            // true = TextureManager 负责 glDeleteTextures
        TextureOptions opts;           // 加载时的采样选项（mipmap / repeat / alpha_coverage）
    };

    // 纹理 ID 分配：IdAllocator（freelist/LIFO 复用 + live 集防回绕踩踏）。0 = 无效 id。
    //   原裸 uint32 next_id_++ 不回填空号、回绕会踩 live —— 换复用分配器;已释放 id 立即回到池。
    IdAllocator id_alloc_;

    // id → Entry
    std::unordered_map<uint32_t, Entry> entries_;

    // 去重键（带来源前缀）→ id。三类来源：file:/mem:/px:（见 MakeDedupKey），
    //   同一键 + 同一选项只分配一次；同键不同选项 = 不同纹理。
    std::unordered_map<std::string, uint32_t> dedup_to_id_;

    // gl_tex → id（Register 去重）
    std::unordered_map<uint32_t, uint32_t> gl_tex_to_id_;

    // 整张 CPUTexture 上传（组合路径）：RegisterUnfilledTexture → 逐片 FillSubTexture
    // → mip 链（alpha_coverage 走 CPU 链，否则 mipmap=true 时 glGenerateMipmap）。
    // dedup_key 非空时登记去重表；log_name 仅用于日志。返回分配的 id。
    uint32_t UploadCpuTexture(const CPUTexture& cpu, const TextureOptions& opts,
                              const std::string& dedup_key,
                              const std::string& log_name);

    // 覆盖率保持 mip 链（alpha_coverage 专用，内部私有）：CPU 算好后逐级上传
    // level >= 1（公开 FillSubTexture 只写 level 0）。
    void UploadCoverageMipChain(uint32_t id, const CPUTexture& src);

    // 由「来源前缀 + 名称 + 选项」生成去重键（追加 mip/repeat 位）。
    static std::string MakeDedupKey(const char* kind, const std::string& name,
                                    const TextureOptions& opts);
};

}  // namespace jpov

#endif  // JPOV_TEXTURE_MANAGER_H_
