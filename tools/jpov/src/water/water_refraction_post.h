// JPOV WaterRefractionPost —— 对折射偏移图做两次 smooth + 一次不折叠平滑。
//
// 定位：水皮 pass 产出 raw 偏移图（rg=目标 uv, b=conf 贴边置信度），本 pass 读 raw、写 post。
// 注意：资格 mask（水皮覆盖 且 水皮在实心之前）不在这张图里 —— 它在 warp 里叠
// （见 water_refraction_warp_mask.h），b 只是几何置信度，用作这里的平滑权重。
// post 开关在 Renderer 侧决定 warp 用 raw 还是 post；本类只负责 pass 本身。
// Pre-condition：调用方绑定目标 FBO（RGBA16F，与 raw 同尺寸/同格式），并设置视口。

#ifndef JPOV_SRC_WATER_WATER_REFRACTION_POST_H_
#define JPOV_SRC_WATER_WATER_REFRACTION_POST_H_

#include "tools/jpov/src/shader_manager.h"

namespace jpov {

class WaterRefractionPost {
public:
    WaterRefractionPost() = default;
    ~WaterRefractionPost();
    WaterRefractionPost(const WaterRefractionPost&) = delete;
    WaterRefractionPost& operator=(const WaterRefractionPost&) = delete;

    void Init(ShaderManager* shader_mgr);
    void Finalize();

    // 全屏：raw -> 当前绑定 FBO。raw/post 都是 RGBA16F；w/h = 视口像素。
    void Draw(unsigned int raw_tex, int w, int h);

private:
    ShaderManager* shader_mgr_ = nullptr;
    unsigned int prog_ = 0;
};

}  // namespace jpov

#endif  // JPOV_SRC_WATER_WATER_REFRACTION_POST_H_
