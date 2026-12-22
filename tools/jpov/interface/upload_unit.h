// JPOV GPU 上传切片单元
//
// 纹理（CPUTexture）与网格（MeshData）共用的切片工作量基准：
// 每个上传切片按不超过该字节数的单元切分（512 KiB）。切片方式本身仍由
// 各类的切片函数唯一决定（CPUTexture::slice / MeshUploadSliceAt）。
//
// 页面级常量放这里，避免「纹理 512 KiB、网格另写一个数」的漂移。

#ifndef JPOV_INTERFACE_UPLOAD_UNIT_H_
#define JPOV_INTERFACE_UPLOAD_UNIT_H_

namespace jpov {

// JPOV 全局统一的 GPU 上传切片单元（字节）。
constexpr int kGpuUploadSliceBytes = 512 * 1024;

}  // namespace jpov

#endif  // JPOV_INTERFACE_UPLOAD_UNIT_H_
