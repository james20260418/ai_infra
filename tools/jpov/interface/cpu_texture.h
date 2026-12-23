// JPOV CPUTexture / CPUTextureF32 —— CPU 侧纹理（纯 CPU、GL-free）
//
// 定位：纹理的「CPU 真相」。可解码图片、程序生成、长期持有备份；不碰 GL，
// 可以放在 worker 线程里准备数据，再交给主线程按切片上传。
//
// 切片约定（规则唯一真值在 upload_unit.h）：
//   - CPUTexture = RGBA8（4 字节/像素），行紧凑（stride = width * 4）。
//   - CPUTextureF32 = RGBA32F（16 字节/像素，见下文），共用同一行带规则。
//   - JPOV 全局统一一个纹理上传最小单元 kUploadSliceBytes（512 KiB）。
//   - 纹理按**行带**切分：每片 rows = max(1, kUploadSliceBytes / (width * 4)) 行
//     （一行就超过单元时，一片 = 1 行），最后一片可能不满。
//   - 切片按行序覆盖整张纹理，互不重叠：slice(i).y 依次递增。
//     TextureManager 的 FillSubTexture 只按切片编号取 region，不再自行计算切法。
//
// 行序约定：row 0 = 图片顶行（与 stb_image / 现有上传路径一致）。

#ifndef JPOV_INTERFACE_CPU_TEXTURE_H_
#define JPOV_INTERFACE_CPU_TEXTURE_H_

#include <cstddef>
#include <string>
#include <vector>

#include "tools/jpov/interface/upload_unit.h"

namespace jpov {

class CPUTexture {
public:
    // JPOV 全局统一的纹理上传最小单元（字节，见 upload_unit.h）。切法见文件头说明。
    static constexpr int kUploadSliceBytes = kGpuUploadSliceBytes;

    // 一个上传切片：纹理中的一块矩形 + 指向该块第一行像素的指针。
    //
    // 字段语义：
    //   x, y       — 切片左上角在纹理中的像素坐标（y 为行号，row 0 = 图片顶行）
    //   width      — 切片宽度（当前恒等于纹理宽度）
    //   height     — 切片行数
    //   rgba       — 指向切片第一行像素（tight rows，stride = width * 4 字节）
    struct Slice {
        int x = 0;
        int y = 0;
        int width = 0;
        int height = 0;
        const unsigned char* rgba = nullptr;
    };

    CPUTexture() = default;
    // 拷贝拥有内存的 CPUTexture 会复制全部像素；拷贝 View 仍是共享借用（不拷贝）。
    CPUTexture(const CPUTexture&) = default;
    CPUTexture& operator=(const CPUTexture&) = default;
    // 被移走的对象恢复为空 CPUTexture（width/height=0），避免「有尺寸但缓冲已空」的悬空状态。
    CPUTexture(CPUTexture&& other) noexcept;
    CPUTexture& operator=(CPUTexture&& other) noexcept;

    // DecodeFile: 从图片文件（PNG/JPEG…）解码为 RGBA8。
    // 文件不存在 / 解码失败 → crash。
    // Pre-condition: path 非空。
    static CPUTexture DecodeFile(const std::string& path);

    // Decode: 从内存里的编码图片字节（PNG/JPEG…）解码为 RGBA8。
    // 解码失败 → crash。
    // Pre-condition: encoded != nullptr；size > 0。
    static CPUTexture Decode(const unsigned char* encoded, size_t size);

    // Create: 新建一张全 0 的 RGBA8 纹理。
    // Pre-condition: width > 0；height > 0。
    static CPUTexture Create(int width, int height);

    // View: 借用调用方的 RGBA8 像素内存（不拷贝、不拥有）。
    // 借用期间调用方必须保持 rgba 所指向的内存有效且不被修改；
    // View 出来的 CPUTexture 是只读的（非 const data() 会 crash）。
    // Pre-condition: rgba != nullptr；width > 0；height > 0。
    static CPUTexture View(const unsigned char* rgba, int width, int height);

    int width() const { return width_; }
    int height() const { return height_; }

    // data: 指向整张纹理的 RGBA8 像素（tight rows，stride = width * 4）。
    // 非 const 版本只对拥有内存的 CPUTexture 有效（View 会 crash）。
    const unsigned char* data() const;
    unsigned char* data();

    // slice_count: 按 JPOV 全局上传单元切出的切片数（恒 >= 1）。
    int slice_count() const;

    // slice: 取第 index 个切片。
    // Pre-condition: 0 <= index < slice_count()。
    Slice slice(int index) const;

    // SavePng: 把像素编码为 PNG 写入文件。
    // 写失败 → crash。
    // Pre-condition: path 非空。
    void SavePng(const std::string& path) const;

private:
    std::vector<unsigned char> owned_;
    const unsigned char* view_ = nullptr;  // 非空 = View（不拥有内存）
    int width_ = 0;
    int height_ = 0;
};

// CPUTextureF32 —— CPU 侧的 RGBA32F 纹理（4 float/像素 = 16 字节/像素）。
//
// 切片规则与 CPUTexture 完全一致（同一 kGpuUploadSliceBytes 行带；见 upload_unit.h），
// 只是 bytes_per_pixel = 16。供需要 CPU 准备 float 像素、再按片上传的纹理使用。
class CPUTextureF32 {
public:
    static constexpr int kUploadSliceBytes = kGpuUploadSliceBytes;

    struct Slice {
        int x = 0;
        int y = 0;
        int width = 0;
        int height = 0;
        const float* rgba = nullptr;  // 指向第一行像素（tight rows，stride = width * 4）
    };

    CPUTextureF32() = default;
    CPUTextureF32(const CPUTextureF32&) = default;
    CPUTextureF32& operator=(const CPUTextureF32&) = default;
    CPUTextureF32(CPUTextureF32&& other) noexcept;
    CPUTextureF32& operator=(CPUTextureF32&& other) noexcept;

    // Create: 新建一张全 0 的 RGBA32F 纹理。
    // Pre-condition: width > 0；height > 0。
    static CPUTextureF32 Create(int width, int height);

    // View: 借用调用方的 RGBA32F 像素内存（不拷贝、不拥有；只读）。
    // Pre-condition: rgba != nullptr；width > 0；height > 0。
    static CPUTextureF32 View(const float* rgba, int width, int height);

    int width() const { return width_; }
    int height() const { return height_; }

    const float* data() const;
    float* data();

    int slice_count() const;
    // Pre-condition: 0 <= index < slice_count()。
    Slice slice(int index) const;

private:
    std::vector<float> owned_;
    const float* view_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

}  // namespace jpov

#endif  // JPOV_INTERFACE_CPU_TEXTURE_H_
