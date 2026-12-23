// JPOV CPUTexture 实现 —— 纯 CPU、GL-free。

#include "tools/jpov/interface/cpu_texture.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <utility>

#include "third_party/stb/stb_image.h"
#include "third_party/stb/stb_image_write.h"
#include "tools/jpov/interface/log.h"

namespace jpov {

namespace {

// 切片行数：每片尽量不超过 kUploadSliceBytes；一行就超过时退化为 1 行/片。
int RowsPerSlice(int width) {
    JPOV_CHECK_GT(width, 0);
    return TextureUploadRowsPerSlice(width, 4);
}

void CheckDimensionsF32(int width, int height) {
    JPOV_CHECK_GT(width, 0);
    JPOV_CHECK_GT(height, 0);
    JPOV_CHECK_LE(static_cast<int64_t>(width) * 16,
                  static_cast<int64_t>(std::numeric_limits<int>::max()))
        << "CPUTextureF32: width too large";
    const int64_t pixels = static_cast<int64_t>(width) * height;
    JPOV_CHECK_LE(pixels, static_cast<int64_t>(std::numeric_limits<size_t>::max() / 16));
}

void CheckDimensions(int width, int height) {
    JPOV_CHECK_GT(width, 0);
    JPOV_CHECK_GT(height, 0);
    // 行字节数 stride = width * 4 以 int 传递（GL / stb 的宽度参数）。
    JPOV_CHECK_LE(static_cast<int64_t>(width) * 4,
                  static_cast<int64_t>(std::numeric_limits<int>::max()))
        << "CPUTexture: width too large";
    const int64_t pixels = static_cast<int64_t>(width) * height;
    JPOV_CHECK_LE(pixels, static_cast<int64_t>(std::numeric_limits<size_t>::max() / 4));
}

}  // namespace

CPUTexture::CPUTexture(CPUTexture&& other) noexcept
    : owned_(std::move(other.owned_)),
      view_(other.view_),
      width_(other.width_),
      height_(other.height_) {
    other.owned_.clear();
    other.view_ = nullptr;
    other.width_ = 0;
    other.height_ = 0;
}

CPUTexture& CPUTexture::operator=(CPUTexture&& other) noexcept {
    if (this != &other) {
        owned_ = std::move(other.owned_);
        view_ = other.view_;
        width_ = other.width_;
        height_ = other.height_;
        other.owned_.clear();
        other.view_ = nullptr;
        other.width_ = 0;
        other.height_ = 0;
    }
    return *this;
}

CPUTexture CPUTexture::DecodeFile(const std::string& path) {
    JPOV_CHECK(!path.empty()) << "CPUTexture::DecodeFile: path is empty";
    int width = 0;
    int height = 0;
    int channels = 0;
    unsigned char* data = stbi_load(path.c_str(), &width, &height, &channels, 4);
    JPOV_CHECK(data != nullptr)
        << "CPUTexture::DecodeFile: failed to load image: " << path
        << " — " << stbi_failure_reason();
    CheckDimensions(width, height);

    CPUTexture tex;
    tex.width_ = width;
    tex.height_ = height;
    tex.owned_.assign(data, data + static_cast<size_t>(width) * height * 4);
    stbi_image_free(data);
    return tex;
}

CPUTexture CPUTexture::Decode(const unsigned char* encoded, size_t size) {
    JPOV_CHECK(encoded != nullptr) << "CPUTexture::Decode: encoded is null";
    JPOV_CHECK_GT(size, 0u) << "CPUTexture::Decode: encoded is empty";
    JPOV_CHECK_LE(size, static_cast<size_t>(std::numeric_limits<int>::max()))
        << "CPUTexture::Decode: encoded too large";

    int width = 0;
    int height = 0;
    int channels = 0;
    unsigned char* data = stbi_load_from_memory(
        encoded, static_cast<int>(size), &width, &height, &channels, 4);
    JPOV_CHECK(data != nullptr)
        << "CPUTexture::Decode: failed to decode image — " << stbi_failure_reason();
    CheckDimensions(width, height);

    CPUTexture tex;
    tex.width_ = width;
    tex.height_ = height;
    tex.owned_.assign(data, data + static_cast<size_t>(width) * height * 4);
    stbi_image_free(data);
    return tex;
}

CPUTexture CPUTexture::Create(int width, int height) {
    CheckDimensions(width, height);
    CPUTexture tex;
    tex.width_ = width;
    tex.height_ = height;
    tex.owned_.assign(static_cast<size_t>(width) * height * 4, 0);
    return tex;
}

CPUTexture CPUTexture::View(const unsigned char* rgba, int width, int height) {
    JPOV_CHECK(rgba != nullptr) << "CPUTexture::View: rgba is null";
    CheckDimensions(width, height);
    CPUTexture tex;
    tex.view_ = rgba;
    tex.width_ = width;
    tex.height_ = height;
    return tex;
}

const unsigned char* CPUTexture::data() const {
    return view_ != nullptr ? view_ : owned_.data();
}

unsigned char* CPUTexture::data() {
    JPOV_CHECK(view_ == nullptr)
        << "CPUTexture::data: borrowed view is read-only (use const data())";
    return owned_.data();
}

int CPUTexture::slice_count() const {
    JPOV_CHECK_GT(width_, 0) << "CPUTexture: empty texture has no slices";
    const int rows = RowsPerSlice(width_);
    const int64_t count = (static_cast<int64_t>(height_) + rows - 1) / rows;
    JPOV_CHECK_LE(count, static_cast<int64_t>(std::numeric_limits<int>::max()));
    return static_cast<int>(count);
}

CPUTexture::Slice CPUTexture::slice(int index) const {
    JPOV_CHECK_GT(width_, 0) << "CPUTexture: empty texture has no slices";
    JPOV_CHECK_GE(index, 0) << "CPUTexture::slice: index out of range";
    JPOV_CHECK_LT(index, slice_count()) << "CPUTexture::slice: index out of range";

    const int rows = RowsPerSlice(width_);
    const int y = index * rows;
    const int slice_height = std::min(rows, height_ - y);
    Slice out;
    out.x = 0;
    out.y = y;
    out.width = width_;
    out.height = slice_height;
    out.rgba = data() + static_cast<size_t>(y) * width_ * 4;
    return out;
}

CPUTextureF32::CPUTextureF32(CPUTextureF32&& other) noexcept
    : owned_(std::move(other.owned_)),
      view_(other.view_),
      width_(other.width_),
      height_(other.height_) {
    other.owned_.clear();
    other.view_ = nullptr;
    other.width_ = 0;
    other.height_ = 0;
}

CPUTextureF32& CPUTextureF32::operator=(CPUTextureF32&& other) noexcept {
    if (this != &other) {
        owned_ = std::move(other.owned_);
        view_ = other.view_;
        width_ = other.width_;
        height_ = other.height_;
        other.owned_.clear();
        other.view_ = nullptr;
        other.width_ = 0;
        other.height_ = 0;
    }
    return *this;
}

CPUTextureF32 CPUTextureF32::Create(int width, int height) {
    CheckDimensionsF32(width, height);
    CPUTextureF32 tex;
    tex.width_ = width;
    tex.height_ = height;
    tex.owned_.assign(static_cast<size_t>(width) * height * 4, 0.0f);
    return tex;
}

CPUTextureF32 CPUTextureF32::View(const float* rgba, int width, int height) {
    JPOV_CHECK(rgba != nullptr) << "CPUTextureF32::View: rgba is null";
    CheckDimensionsF32(width, height);
    CPUTextureF32 tex;
    tex.view_ = rgba;
    tex.width_ = width;
    tex.height_ = height;
    return tex;
}

const float* CPUTextureF32::data() const {
    return view_ != nullptr ? view_ : owned_.data();
}

float* CPUTextureF32::data() {
    JPOV_CHECK(view_ == nullptr)
        << "CPUTextureF32::data: borrowed view is read-only (use const data())";
    return owned_.data();
}

int CPUTextureF32::slice_count() const {
    JPOV_CHECK_GT(width_, 0) << "CPUTextureF32: empty texture has no slices";
    return TextureUploadSliceCount(width_, height_, 16);
}

CPUTextureF32::Slice CPUTextureF32::slice(int index) const {
    JPOV_CHECK_GT(width_, 0) << "CPUTextureF32: empty texture has no slices";
    JPOV_CHECK_GE(index, 0) << "CPUTextureF32::slice: index out of range";
    JPOV_CHECK_LT(index, slice_count()) << "CPUTextureF32::slice: index out of range";

    const int rows = TextureUploadRowsPerSlice(width_, 16);
    const int y = index * rows;
    const int slice_height = std::min(rows, height_ - y);
    Slice out;
    out.x = 0;
    out.y = y;
    out.width = width_;
    out.height = slice_height;
    out.rgba = data() + static_cast<size_t>(y) * width_ * 4;
    return out;
}

void CPUTexture::SavePng(const std::string& path) const {
    JPOV_CHECK(!path.empty()) << "CPUTexture::SavePng: path is empty";
    JPOV_CHECK_GT(width_, 0) << "CPUTexture::SavePng: empty texture";
    const int ok = stbi_write_png(
        path.c_str(), width_, height_, 4, data(), width_ * 4);
    JPOV_CHECK(ok != 0) << "CPUTexture::SavePng: failed to write " << path;
}

}  // namespace jpov
