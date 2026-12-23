// JPOV TextureManager 实现
//
// GPU 纹理管理：RGBA8 纹理申请/切片上传/mip 生成/去重缓存/释放。

// 需要 glGenerateMipmap 等 GL 扩展函数原型，必须在任何 GL 头 include 之前定义。
// MinGW 路径：原型经 gl_loader.h 的别名宏替换为运行时加载函数指针。
#define GL_GLEXT_PROTOTYPES

#include "tools/jpov/src/texture_manager.h"

// GL 头文件必须最先 include（在 MinGW #define 宏替换之前），
// 否则 GL 常量（GL_TEXTURE_2D 等）在 MinGW 路径下不可见。
// 顺序：GL 常量声明 → 再 #define 函数名映射
#include <GL/gl.h>
#include <GL/glext.h>

#ifdef _WIN32
// MinGW: windows.h 定义 ERROR 宏与 glog 冲突，必须在 glog 之前 suppress
#ifndef GLOG_NO_ABBREVIATED_SEVERITIES
#define GLOG_NO_ABBREVIATED_SEVERITIES
#endif
#include "third_party/gl_loader-mingw/gl_loader.h"

// 宏别名：替换代码中的 GL 函数名为 gl_loader 函数指针
// 注意：#define 必须在 #include <GL/gl.h> 之后，
// 否则会影响 gl.h 中的函数声明。
#define glGenTextures    gl_GenTextures
#define glDeleteTextures gl_DeleteTextures
#define glBindTexture    gl_BindTexture
#define glTexImage2D     gl_TexImage2D
#define glTexSubImage2D  gl_TexSubImage2D
#define glTexParameteri  gl_TexParameteri
#define glGenerateMipmap gl_GenerateMipmap

// MinGW 的 GL/gl.h 可能缺少这些 GL 常量（旧版 OpenGL 1.1）
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_REPEAT
#define GL_REPEAT 0x2901
#endif
#ifndef GL_LINEAR_MIPMAP_LINEAR
#define GL_LINEAR_MIPMAP_LINEAR 0x2703
#endif
#endif

#include <glog/logging.h>

#include <algorithm>
#include <cstdio>
#include <vector>

#include "tools/jpov/src/coverage_mipmap.h"

namespace jpov {

namespace {

// RegisterUnfilledTexture 清零用的零块上限（字节，与上传单元同尺寸）。
// 切片划分（512 KiB 行带）只由 CPUTexture 决定；这里只是写零的 IO 分块大小，
// 不构成第二个切片契约。
constexpr int kZeroChunkBytes = CPUTexture::kUploadSliceBytes;

struct GlFormatInfo {
    GLint internal_format = 0;
    GLenum format = 0;
    GLenum type = 0;
    int bytes_per_pixel = 0;
};

GlFormatInfo ResolveGlFormat(TextureFormat format) {
    switch (format) {
        case TextureFormat::kR8:
            return {GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1};
        case TextureFormat::kRG8:
            return {GL_RG8, GL_RG, GL_UNSIGNED_BYTE, 2};
        case TextureFormat::kRGBA16F:
            return {GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, 8};
        case TextureFormat::kRGBA32F:
            return {GL_RGBA32F, GL_RGBA, GL_FLOAT, 16};
        case TextureFormat::kRGBA8:
            return {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4};
    }
    CHECK(false) << "TextureManager: 未知 TextureFormat";
    return {};
}

// alpha_coverage 的前置条件（与历史行为保持一致）。
void ValidateTextureOptions(const TextureOptions& opts) {
    if (opts.alpha_coverage.enabled) {
        // 覆盖率保持是 mip 生成策略，必须与 mipmap 同时开（否则无 mip 链可保）。
        CHECK(opts.mipmap) << "TextureManager: alpha_coverage 需 mipmap=true";
        CHECK_GT(opts.alpha_coverage.cutoff, 0.0f)
            << "TextureManager: alpha_coverage.cutoff 必须 > 0";
        CHECK_LT(opts.alpha_coverage.cutoff, 1.0f)
            << "TextureManager: alpha_coverage.cutoff 必须 < 1";
    }
}

}  // namespace

TextureManager::~TextureManager() {
    for (auto& [id, entry] : entries_) {
        if (entry.owned && entry.gl_tex) {
            glDeleteTextures(1, &entry.gl_tex);
        }
    }
    entries_.clear();
    dedup_to_id_.clear();
    gl_tex_to_id_.clear();
}

std::string TextureManager::MakeDedupKey(const char* kind, const std::string& name,
                                         const TextureOptions& opts) {
    CHECK(kind != nullptr);
    // 同一「来源 + 名称」不同选项 → 不同纹理，key 附 mip / repeat / 覆盖率位。
    std::string key = std::string(kind) + ":" + name + "#mip=" +
                      (opts.mipmap ? "1" : "0") +
                      ";rep=" + (opts.repeat ? "1" : "0");
    if (opts.alpha_coverage.enabled) {
        // 覆盖率 cutoff 进 key（不同 cutoff = 不同 mip 链 = 不同纹理）。
        char buf[32];
        std::snprintf(buf, sizeof(buf), ";cov=%.4f", opts.alpha_coverage.cutoff);
        key += buf;
    }
    return key;
}

uint32_t TextureManager::RegisterUnfilledTexture(int width, int height,
                                                 const TextureOptions& opts) {
    return RegisterUnfilledTexture(width, height, TextureFormat::kRGBA8, opts);
}

uint32_t TextureManager::RegisterUnfilledTexture(int width, int height,
                                                 TextureFormat format,
                                                 const TextureOptions& opts) {
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    CHECK(format == TextureFormat::kRGBA8 || format == TextureFormat::kRGBA16F ||
          format == TextureFormat::kRGBA32F)
        << "RegisterUnfilledTexture: 只支持 2D 格式 kRGBA8 / kRGBA16F / kRGBA32F";
    ValidateTextureOptions(opts);
    CHECK(!opts.alpha_coverage.enabled || format == TextureFormat::kRGBA8)
        << "RegisterUnfilledTexture: alpha_coverage 仅支持 kRGBA8";
    const GlFormatInfo info = ResolveGlFormat(format);

    GLuint gl_tex = 0;
    glGenTextures(1, &gl_tex);
    CHECK_NE(gl_tex, 0u);
    glBindTexture(GL_TEXTURE_2D, gl_tex);

    // level 0 先分配显存（内容未定义，下面立刻清零）。
    // 注意：kRGBA8 沿用历史未定尺寸内部格式 GL_RGBA（既有渲染链路 gold 以此为准）；
    // 只有浮点格式用定尺寸内部格式（RGBA16F/32F）。
    const GLint internal_format =
        (format == TextureFormat::kRGBA8) ? GL_RGBA : info.internal_format;
    glTexImage2D(GL_TEXTURE_2D, 0, internal_format, width, height, 0,
                 info.format, info.type, nullptr);
    {
        // 立即检查分配是否成功（尺寸超上限 / 显存不足）——否则下面的清零循环
        // 会拿一个非法/巨大尺寸继续走，问题被推迟成难查的 crash。
        GLenum alloc_err = glGetError();
        CHECK_EQ(alloc_err, GL_NO_ERROR)
            << "TextureManager: glTexImage2D failed in RegisterUnfilledTexture, "
               "size=" << width << "x" << height << ", code=" << alloc_err;
    }

    // 采样过滤器：mipmap 开 → 三线性（大透视平铺面防摩尔纹/闪烁）；否则单 mip。
    const GLint min_filter = opts.mipmap ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    // 包裹模式：repeat 开 → GL_REPEAT（UV>1 周期重复平铺）；否则 CLAMP_TO_EDGE。
    const GLint wrap = opts.repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);

    // 清零：glTexImage2D(..., nullptr) 的内容按 GL 规范是未定义的，不能把旧显存
    // 内容漏给用户。——用一块固定大小的零缓冲按行带覆盖整张纹理。
    {
        const int row_bytes = width * info.bytes_per_pixel;
        const int rows = std::max(1, kZeroChunkBytes / row_bytes);
        const std::vector<unsigned char> zeros(static_cast<size_t>(rows) * row_bytes, 0);
        for (int y = 0; y < height; y += rows) {
            const int chunk_height = std::min(rows, height - y);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y, width, chunk_height,
                            info.format, info.type, zeros.data());
        }
    }

    glBindTexture(GL_TEXTURE_2D, 0);

    GLenum err = glGetError();
    CHECK_EQ(err, GL_NO_ERROR)
        << "TextureManager: GL error after RegisterUnfilledTexture, code=" << err;

    const uint32_t id = id_alloc_.Acquire();
    Entry entry;
    entry.gl_tex = gl_tex;
    entry.width = width;
    entry.height = height;
    entry.depth = 1;
    entry.is_3d = false;
    entry.format = format;
    entry.owned = true;
    entry.opts = opts;
    entries_[id] = entry;
    return id;
}

uint32_t TextureManager::CreateRenderTarget2D(int width, int height, TextureFormat format) {
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    CHECK(format == TextureFormat::kRGBA16F || format == TextureFormat::kRGBA32F)
        << "CreateRenderTarget2D: 只支持 kRGBA16F / kRGBA32F";
    const GlFormatInfo info = ResolveGlFormat(format);

    GLuint gl_tex = 0;
    glGenTextures(1, &gl_tex);
    CHECK_NE(gl_tex, 0u);
    glBindTexture(GL_TEXTURE_2D, gl_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, info.internal_format, width, height, 0,
                 info.format, info.type, nullptr);
    GLenum alloc_err = glGetError();
    CHECK_EQ(alloc_err, GL_NO_ERROR)
        << "TextureManager: CreateRenderTarget2D glTexImage2D failed, size=" << width
        << "x" << height << ", code=" << alloc_err;

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    GLenum err = glGetError();
    CHECK_EQ(err, GL_NO_ERROR)
        << "TextureManager: GL error after CreateRenderTarget2D, code=" << err;

    const uint32_t id = id_alloc_.Acquire();
    Entry entry;
    entry.gl_tex = gl_tex;
    entry.width = width;
    entry.height = height;
    entry.depth = 1;
    entry.is_3d = false;
    entry.format = format;
    entry.owned = true;
    entries_[id] = entry;
    return id;
}

uint32_t TextureManager::CreateTexture3D(int width, int height, int depth,
                                         TextureFormat format, TextureWrap wrap) {
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    CHECK_GT(depth, 0);
    CHECK(format == TextureFormat::kR8 || format == TextureFormat::kRG8 ||
          format == TextureFormat::kRGBA8 || format == TextureFormat::kRGBA16F ||
          format == TextureFormat::kRGBA32F)
        << "CreateTexture3D: 只支持 kR8 / kRG8 / kRGBA8 / kRGBA16F / kRGBA32F";
    const GlFormatInfo info = ResolveGlFormat(format);

    GLuint gl_tex = 0;
    glGenTextures(1, &gl_tex);
    CHECK_NE(gl_tex, 0u);
    glBindTexture(GL_TEXTURE_3D, gl_tex);
    glTexImage3D(GL_TEXTURE_3D, 0, info.internal_format, width, height, depth, 0,
                 info.format, info.type, nullptr);
    GLenum alloc_err = glGetError();
    CHECK_EQ(alloc_err, GL_NO_ERROR)
        << "TextureManager: CreateTexture3D glTexImage3D failed, size=" << width << "x"
        << height << "x" << depth << ", code=" << alloc_err;

    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    const GLint gl_wrap = (wrap == TextureWrap::kRepeat) ? GL_REPEAT : GL_CLAMP_TO_EDGE;
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, gl_wrap);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, gl_wrap);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, gl_wrap);
    glBindTexture(GL_TEXTURE_3D, 0);

    GLenum err = glGetError();
    CHECK_EQ(err, GL_NO_ERROR)
        << "TextureManager: GL error after CreateTexture3D, code=" << err;

    const uint32_t id = id_alloc_.Acquire();
    Entry entry;
    entry.gl_tex = gl_tex;
    entry.width = width;
    entry.height = height;
    entry.depth = depth;
    entry.is_3d = true;
    entry.format = format;
    entry.owned = true;
    entries_[id] = entry;
    return id;
}

void TextureManager::UploadTexture3DRegion(uint32_t id, int z_begin, int z_end,
                                           const unsigned char* data) {
    CHECK(data != nullptr) << "UploadTexture3DRegion: data 为空";
    auto it = entries_.find(id);
    CHECK(it != entries_.end()) << "UploadTexture3DRegion: 纹理 id 不存在: " << id;
    Entry& entry = it->second;
    CHECK(entry.is_3d) << "UploadTexture3DRegion: 不是 3D 纹理: id=" << id;
    CHECK(entry.owned) << "UploadTexture3DRegion: 外部注册纹理不可填充: id=" << id;
    CHECK(entry.format == TextureFormat::kR8 || entry.format == TextureFormat::kRG8 ||
          entry.format == TextureFormat::kRGBA8)
        << "UploadTexture3DRegion: 仅支持 kR8 / kRG8 / kRGBA8";
    CHECK_GE(z_begin, 0) << "UploadTexture3DRegion: z_begin 越界: " << z_begin;
    CHECK_GT(z_end, z_begin) << "UploadTexture3DRegion: z 区间为空";
    CHECK_LE(z_end, entry.depth) << "UploadTexture3DRegion: z_end 越界: " << z_end;

    const GlFormatInfo info = ResolveGlFormat(entry.format);
    glBindTexture(GL_TEXTURE_3D, entry.gl_tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, z_begin, entry.width, entry.height,
                    z_end - z_begin, info.format, info.type, data);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_3D, 0);

    GLenum err = glGetError();
    CHECK_EQ(err, GL_NO_ERROR)
        << "TextureManager: GL error after UploadTexture3DRegion, code=" << err;
}

void TextureManager::UploadTextureSubRect(uint32_t id, int x, int y, int width, int height,
                                          const void* pixels) {
    CHECK(pixels != nullptr) << "UploadTextureSubRect: pixels 为空";
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    auto it = entries_.find(id);
    CHECK(it != entries_.end()) << "UploadTextureSubRect: 纹理 id 不存在: " << id;
    Entry& entry = it->second;
    CHECK(entry.owned) << "UploadTextureSubRect: 外部注册纹理不可填充: id=" << id;
    CHECK(!entry.is_3d) << "UploadTextureSubRect: 不是 2D 纹理: id=" << id;
    CHECK_GE(x, 0);
    CHECK_GE(y, 0);
    CHECK_LE(x, entry.width) << "UploadTextureSubRect: 子矩形越界（x）";
    CHECK_LE(y, entry.height) << "UploadTextureSubRect: 子矩形越界（y）";
    CHECK_LE(width, entry.width - x) << "UploadTextureSubRect: 子矩形越界（x+width）";
    CHECK_LE(height, entry.height - y) << "UploadTextureSubRect: 子矩形越界（y+height）";

    const GlFormatInfo info = ResolveGlFormat(entry.format);
    glBindTexture(GL_TEXTURE_2D, entry.gl_tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, width, height, info.format, info.type, pixels);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_2D, 0);
    // 不逐片 glGetError（同 FillSubTexture）：逐片查可能强制同步。
}

void TextureManager::FillSubTexture(uint32_t id, int slice_index, const CPUTexture& src) {
    auto it = entries_.find(id);
    CHECK(it != entries_.end()) << "FillSubTexture: 纹理 id 不存在: " << id;
    Entry& entry = it->second;
    CHECK(entry.owned) << "FillSubTexture: 外部注册纹理不可填充: id=" << id;
    CHECK(entry.format == TextureFormat::kRGBA8)
        << "FillSubTexture(CPUTexture): 纹理格式不是 kRGBA8（RGBA32F 用 CPUTextureF32 重载）";
    CHECK_EQ(src.width(), entry.width) << "FillSubTexture: 源宽与纹理不一致";
    CHECK_EQ(src.height(), entry.height) << "FillSubTexture: 源高与纹理不一致";
    CHECK_GE(slice_index, 0) << "FillSubTexture: slice_index 越界: " << slice_index;
    CHECK_LT(slice_index, src.slice_count())
        << "FillSubTexture: slice_index 越界: " << slice_index;

    const CPUTexture::Slice slice = src.slice(slice_index);
    glBindTexture(GL_TEXTURE_2D, entry.gl_tex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, slice.x, slice.y, slice.width, slice.height,
                    GL_RGBA, GL_UNSIGNED_BYTE, slice.rgba);
    glBindTexture(GL_TEXTURE_2D, 0);
    // 不逐片 glGetError：一次上传要调 N 片，逐片查可能强制同步且拖慢加载；
    // 纹理/参数级错误在 RegisterUnfilledTexture / GenerateMipMap 侧检查。
}

void TextureManager::FillSubTexture(uint32_t id, int slice_index,
                                    const CPUTextureF32& src) {
    auto it = entries_.find(id);
    CHECK(it != entries_.end()) << "FillSubTextureF32: 纹理 id 不存在: " << id;
    Entry& entry = it->second;
    CHECK(entry.owned) << "FillSubTextureF32: 外部注册纹理不可填充: id=" << id;
    CHECK(entry.format == TextureFormat::kRGBA32F)
        << "FillSubTextureF32: 纹理格式不是 kRGBA32F: id=" << id;
    CHECK_EQ(src.width(), entry.width) << "FillSubTextureF32: 源宽与纹理不一致";
    CHECK_EQ(src.height(), entry.height) << "FillSubTextureF32: 源高与纹理不一致";
    CHECK_GE(slice_index, 0) << "FillSubTextureF32: slice_index 越界: " << slice_index;
    CHECK_LT(slice_index, src.slice_count())
        << "FillSubTextureF32: slice_index 越界: " << slice_index;

    const CPUTextureF32::Slice slice = src.slice(slice_index);
    glBindTexture(GL_TEXTURE_2D, entry.gl_tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, slice.x, slice.y, slice.width, slice.height,
                    GL_RGBA, GL_FLOAT, slice.rgba);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void TextureManager::GenerateMipMap(uint32_t id) {
    auto it = entries_.find(id);
    CHECK(it != entries_.end()) << "GenerateMipMap: 纹理 id 不存在: " << id;
    const Entry& entry = it->second;
    CHECK(entry.owned) << "GenerateMipMap: 外部注册纹理不可生成 mip: id=" << id;
    CHECK(entry.opts.mipmap)
        << "GenerateMipMap: 纹理注册时 opts.mipmap=false（采样器不做 mip 过滤）";
    CHECK(!entry.opts.alpha_coverage.enabled)
        << "GenerateMipMap: alpha_coverage 的 mip 链需要 CPU 源（走 RegisterTexture/FromMemory）";

    glBindTexture(GL_TEXTURE_2D, entry.gl_tex);
    glGenerateMipmap(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);

    GLenum err = glGetError();
    CHECK_EQ(err, GL_NO_ERROR)
        << "TextureManager: GL error after GenerateMipMap, code=" << err;
}

void TextureManager::UploadCoverageMipChain(uint32_t id, const CPUTexture& src) {
    auto it = entries_.find(id);
    CHECK(it != entries_.end()) << "UploadCoverageMipChain: 纹理 id 不存在: " << id;
    const Entry& entry = it->second;
    CHECK(entry.opts.alpha_coverage.enabled);

    // 覆盖率保持 mip 链：CPU 手写每级（颜色盒式平均 + alpha 按覆盖率二值化），逐级上传。
    // 不调 glGenerateMipmap（那正是会被把 alpha 平均到 cutoff 以下的那条路）。
    const std::vector<MipLevel> chain = BuildCoverageMipChain(
        src.data(), src.width(), src.height(), entry.opts.alpha_coverage.cutoff);
    glBindTexture(GL_TEXTURE_2D, entry.gl_tex);
    for (size_t level = 1; level < chain.size(); ++level) {
        glTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(level), GL_RGBA,
                     chain[level].width, chain[level].height, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, chain[level].rgba.data());
    }
    glBindTexture(GL_TEXTURE_2D, 0);

    GLenum err = glGetError();
    CHECK_EQ(err, GL_NO_ERROR)
        << "TextureManager: GL error after coverage mip upload, code=" << err;
}

uint32_t TextureManager::UploadCpuTexture(const CPUTexture& cpu,
                                          const TextureOptions& opts,
                                          const std::string& dedup_key,
                                          const std::string& log_name) {
    // 组合路径：申请空纹理 → 按 CPUTexture 切片逐片填 → mip 链。
    const uint32_t id = RegisterUnfilledTexture(cpu.width(), cpu.height(), opts);
    const int slices = cpu.slice_count();
    for (int i = 0; i < slices; ++i) {
        FillSubTexture(id, i, cpu);
    }
    if (opts.alpha_coverage.enabled) {
        UploadCoverageMipChain(id, cpu);
    } else if (opts.mipmap) {
        GenerateMipMap(id);
    }

    if (!dedup_key.empty()) {
        dedup_to_id_[dedup_key] = id;
    }

    const Entry& entry = entries_.at(id);
    LOG(INFO) << "TextureManager: loaded " << log_name << " " << entry.width << "x"
              << entry.height << " → id=" << id << " gl_tex=" << entry.gl_tex
              << " (mipmap=" << (opts.mipmap ? "on" : "off")
              << ", repeat=" << (opts.repeat ? "on" : "off")
              << (opts.alpha_coverage.enabled ? ", alpha_coverage" : "")
              << ")";
    return id;
}

uint32_t TextureManager::LoadFromFile(const std::string& path,
                                      const TextureOptions& opts) {
    CHECK(!path.empty()) << "TextureManager::LoadFromFile: path is empty";

    // 去重：同一「路径+选项」已加载过
    const std::string key = MakeDedupKey("file", path, opts);
    auto it = dedup_to_id_.find(key);
    if (it != dedup_to_id_.end()) {
        return it->second;
    }

    const CPUTexture cpu = CPUTexture::DecodeFile(path);
    return UploadCpuTexture(cpu, opts, key, "\"" + path + "\"");
}

uint32_t TextureManager::FromMemory(const std::vector<unsigned char>& encoded,
                                    const std::string& key,
                                    const TextureOptions& opts) {
    CHECK(!encoded.empty()) << "TextureManager::FromMemory: encoded 为空";
    CHECK(!key.empty()) << "TextureManager::FromMemory: key 为空";

    const std::string dkey = MakeDedupKey("mem", key, opts);
    auto it = dedup_to_id_.find(dkey);
    if (it != dedup_to_id_.end()) {
        return it->second;
    }

    const CPUTexture cpu = CPUTexture::Decode(encoded.data(), encoded.size());
    return UploadCpuTexture(cpu, opts, dkey, "mem:" + key);
}

uint32_t TextureManager::FromPixels(const unsigned char* rgba, int width, int height,
                                    const std::string& key,
                                    const TextureOptions& opts) {
    CHECK(rgba != nullptr) << "TextureManager::FromPixels: rgba 为空";
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);
    CHECK(!key.empty()) << "TextureManager::FromPixels: key 为空";

    const std::string dkey = MakeDedupKey("px", key, opts);
    auto it = dedup_to_id_.find(dkey);
    if (it != dedup_to_id_.end()) {
        return it->second;
    }

    // 借用调用方像素内存（不拷贝），按切片路径上传。
    const CPUTexture view = CPUTexture::View(rgba, width, height);
    return UploadCpuTexture(view, opts, dkey, "pixels:" + key);
}

uint32_t TextureManager::Register(uint32_t gl_tex, int width, int height) {
    CHECK_NE(gl_tex, 0u);
    CHECK_GT(width, 0);
    CHECK_GT(height, 0);

    // 去重：同一 gl_tex 已注册过
    auto it = gl_tex_to_id_.find(gl_tex);
    if (it != gl_tex_to_id_.end()) {
        return it->second;
    }

    uint32_t id = id_alloc_.Acquire();  // 复用释放的纹理 id 或开新号（见 id_allocator.h）
    Entry entry;
    entry.gl_tex = gl_tex;
    entry.width = width;
    entry.height = height;
    entry.depth = 1;
    entry.is_3d = false;
    entry.format = TextureFormat::kRGBA8;
    entry.owned = false;
    entries_[id] = entry;
    gl_tex_to_id_[gl_tex] = id;

    return id;
}

bool TextureManager::GetSize(uint32_t id, int* width, int* height) const {
    auto it = entries_.find(id);
    if (it == entries_.end()) {
        return false;
    }
    if (width) {
        *width = it->second.width;
    }
    if (height) {
        *height = it->second.height;
    }
    return true;
}

uint32_t TextureManager::GetGLTexture(uint32_t id) const {
    auto it = entries_.find(id);
    if (it == entries_.end()) {
        return 0;
    }
    return it->second.gl_tex;
}

void TextureManager::Release(uint32_t id) {
    auto it = entries_.find(id);
    if (it == entries_.end()) {
        return;
    }

    Entry& entry = it->second;

    // 如果是 owned 纹理，删除 GL 资源
    if (entry.owned && entry.gl_tex) {
        glDeleteTextures(1, &entry.gl_tex);
    }

    // 清理反向索引（去重表按值扫描）
    for (auto pi = dedup_to_id_.begin(); pi != dedup_to_id_.end(); ++pi) {
        if (pi->second == id) {
            dedup_to_id_.erase(pi);
            break;
        }
    }
    if (entry.gl_tex) {
        gl_tex_to_id_.erase(entry.gl_tex);
    }

    entries_.erase(it);
    id_alloc_.Release(id);  // 纹理 ID 空号回池，供后续 load/register 立即复用。
}

}  // namespace jpov
