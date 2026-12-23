// JPOV RenderCommandList 成员函数实现
//
// 所有 RenderCommandList 的辅助方法在此定义。
// 见 render_command.h 中的声明。

#include "tools/jpov/interface/render_command.h"

#include <utility>

// 实现文件可以直接用 glog（LOG_EVERY_N 这类限流宏不在公共日志门面里）。
// glog 只出现在 .cc，不会泄漏到公开头文件。
#include <glog/logging.h>

#include "tools/jpov/interface/gltf_object.h"

namespace jpov {

void RenderCommandList::Clear() {
    polyline2d.clear();
    rect2d.clear();
    circle2d.clear();
    text2d.clear();
    line3d.clear();
    triangle3d.clear();
    strip3d.clear();
    text3d.clear();
    strip2d.clear();
    roundrect2d.clear();
    fillrect2d.clear();
    arc2d.clear();
    image2d.clear();
    plate2d.clear();
    object3d.clear();
    instanced_object.clear();
    skinned_mesh.clear();
    particles.clear();
    point_lights.clear();
    point_fogs.clear();
    object_use_default_color = false;
    translucent_strip4s.clear();
    translucent_strip8s.clear();
    translucent_strips.clear();
    translucent_strip32s.clear();
    order.clear();
    // 注意：camera.fbo_3d_width_/height_ 不清零
}

void RenderCommandList::DrawPolyline(const std::vector<Vec2f>& vertices,
                                     const Color& color, float line_width) {
    JPOV_CHECK_GT(line_width, 0.0f);
    int idx = static_cast<int>(polyline2d.size());
    polyline2d.push_back({vertices, color, line_width});
    order.emplace_back(DrawCommandType::kPolyline2D, idx);
}

void RenderCommandList::DrawRect(const Vec2f& pos, const Vec2f& size,
                                  const Color& color) {
    int idx = static_cast<int>(rect2d.size());
    rect2d.push_back({pos, size, color});
    order.emplace_back(DrawCommandType::kRect2D, idx);
}

void RenderCommandList::DrawCircle(const Vec2f& center, float radius,
                                    const Color& color) {
    JPOV_CHECK_GT(radius, 0.0f);
    int idx = static_cast<int>(circle2d.size());
    circle2d.push_back({center, radius, color});
    order.emplace_back(DrawCommandType::kCircle2D, idx);
}

void RenderCommandList::DrawText(const std::string& text, const Vec2f& pos,
                                  float font_size, const Color& color,
                                  TextAlignment alignment,
                                  const std::string& font_alias) {
    JPOV_CHECK_GT(font_size, 0.0f);
    int idx = static_cast<int>(text2d.size());
    text2d.push_back({text, pos, font_size, color, alignment, font_alias});
    order.emplace_back(DrawCommandType::kText2D, idx);
}

void RenderCommandList::DrawLine3D(const Vec3f& p1, const Vec3f& p2,
                                    const Color& color, float width) {
    JPOV_CHECK_GT(width, 0.0f);
    int idx = static_cast<int>(line3d.size());
    line3d.push_back({p1, p2, color, width});
    order.emplace_back(DrawCommandType::kLine3D, idx);
}

void RenderCommandList::DrawTriangle3D(const Vec3f& p1, const Vec3f& p2,
                                        const Vec3f& p3, const Color& color) {
    int idx = static_cast<int>(triangle3d.size());
    triangle3d.push_back({p1, p2, p3, color});
    order.emplace_back(DrawCommandType::kTriangle3D, idx);
}

void RenderCommandList::DrawStrip3D(const std::vector<Vec3f>& vertices,
                                     const Color& color) {
    if (vertices.size() < 3) {
        LOG_EVERY_N(WARNING, 100) << "DrawStrip3D: less than 3 vertices, skipping";
        return;
    }
    int idx = static_cast<int>(strip3d.size());
    strip3d.push_back({vertices, color});
    order.emplace_back(DrawCommandType::kStrip3D, idx);
}

void RenderCommandList::DrawText3D(const std::string& text,
                                    const Vec3f& anchor,
                                    const Vec3f& face_direction,
                                    const Vec3f& up_direction,
                                    float font_height_world,
                                    const Color& color,
                                    const std::string& font_alias,
                                    TextAlignment alignment) {
    JPOV_CHECK_GT(font_height_world, 0.0f)
        << "DrawText3D: font_height_world 必须 > 0（世界米；想按像素配字号请先用 "
           "PixelsPerMeterAt() 换算）";

    // 零向量检查：非零才能在渲染期正交化（共线检查在渲染期做，因为那里需要
    // 同时看两个向量）。
    const float f_len = std::sqrt(face_direction.x()*face_direction.x() +
                                  face_direction.y()*face_direction.y() +
                                  face_direction.z()*face_direction.z());
    const float u_len = std::sqrt(up_direction.x()*up_direction.x() +
                                  up_direction.y()*up_direction.y() +
                                  up_direction.z()*up_direction.z());
    JPOV_CHECK_GT(f_len, 1e-8f) << "DrawText3D: face_direction 不能为零向量";
    JPOV_CHECK_GT(u_len, 1e-8f) << "DrawText3D: up_direction 不能为零向量";

    Text3DCommand cmd;
    cmd.text = text;
    cmd.anchor = anchor;
    cmd.face_direction = face_direction;
    cmd.up_direction = up_direction;
    cmd.alignment = alignment;
    cmd.font_height_world = font_height_world;
    cmd.color = color;
    cmd.font_alias = font_alias;

    int idx = static_cast<int>(text3d.size());
    text3d.push_back(std::move(cmd));
    order.emplace_back(DrawCommandType::kText3D, idx);
}

void RenderCommandList::DrawStrip2D(const std::vector<Vec2f>& vertices,
                                     const Color& color) {
    if (vertices.size() < 3) {
        LOG_EVERY_N(WARNING, 100) << "DrawStrip2D: less than 3 vertices, skipping";
        return;
    }
    int idx = static_cast<int>(strip2d.size());
    strip2d.push_back({vertices, color});
    order.emplace_back(DrawCommandType::kStrip2D, idx);
}

void RenderCommandList::DrawRoundRect(const Vec2f& pos, const Vec2f& size,
                                       float radius, const Color& color) {
    JPOV_CHECK_GT(size.x(), 0.0f);
    JPOV_CHECK_GT(size.y(), 0.0f);
    JPOV_CHECK_GE(radius, 0.0f);
    float half_min = std::min(size.x(), size.y()) * 0.5f;
    JPOV_CHECK_LE(radius, half_min)
        << "RoundRect radius " << radius << " exceeds half of min side " << half_min;

    int idx = static_cast<int>(roundrect2d.size());
    roundrect2d.push_back({pos, size, radius, color});
    order.emplace_back(DrawCommandType::kRoundRect2D, idx);
}

void RenderCommandList::DrawArc2D(const Vec2f& center, float radius,
                                     float start_angle, float span_angle,
                                     const Color& color) {
    JPOV_CHECK_GT(radius, 0.0f);
    int idx = static_cast<int>(arc2d.size());
    arc2d.push_back({center, radius, start_angle, span_angle, color});
    order.emplace_back(DrawCommandType::kArc2D, idx);
}

void RenderCommandList::DrawFillRect(const Vec2f& pos, const Vec2f& size,
                                       const Color& fill_color,
                                       const Color& border_color,
                                       float border_width, float radius) {
    JPOV_CHECK_GT(size.x(), 0.0f);
    JPOV_CHECK_GT(size.y(), 0.0f);
    JPOV_CHECK_GE(radius, 0.0f);
    float half_min = std::min(size.x(), size.y()) * 0.5f;
    JPOV_CHECK_LE(radius, half_min)
        << "FillRect radius " << radius << " exceeds half of min side " << half_min;
    JPOV_CHECK_GE(border_width, 0.0f);

    int idx = static_cast<int>(fillrect2d.size());
    fillrect2d.push_back({pos, size, fill_color, border_color, border_width, radius});
    order.emplace_back(DrawCommandType::kFillRect2D, idx);
}

void RenderCommandList::DrawImage(uint32_t texture_id, const Vec2f& pos,
                                   const Vec2f& size, const Color& tint) {
    JPOV_CHECK_GT(texture_id, 0u);
    JPOV_CHECK_GT(size.x(), 0.0f);
    JPOV_CHECK_GT(size.y(), 0.0f);
    int idx = static_cast<int>(image2d.size());
    image2d.push_back({texture_id, pos, size, tint});
    order.emplace_back(DrawCommandType::kImage2D, idx);
}

void RenderCommandList::DrawPlate(const Plate2DCommand& plate) {
    // 非法输入直接崩（不静默 clamp）：clamp 会让美术以为参数生效了而实际没生效，
    // 那是“为什么这个圆角看起来是 8 而不是 16”那类两天查不出来的 bug。
    JPOV_CHECK_GT(plate.size.x(), 0.0f) << "Plate2D size.x 必须 > 0";
    JPOV_CHECK_GT(plate.size.y(), 0.0f) << "Plate2D size.y 必须 > 0";
    const float half_min = std::min(plate.size.x(), plate.size.y()) * 0.5f;
    JPOV_CHECK_GE(plate.radius, 0.0f) << "Plate2D radius 必须 >= 0";
    JPOV_CHECK_LE(plate.radius, half_min)
        << "Plate2D radius " << plate.radius << " 超过短边一半 " << half_min;
    JPOV_CHECK_GE(plate.border_width, 0.0f) << "Plate2D border_width 必须 >= 0";
    JPOV_CHECK_LE(plate.border_width, half_min)
        << "Plate2D border_width " << plate.border_width << " 超过短边一半 "
        << half_min;
    JPOV_CHECK_GE(plate.border_bump, 0.0f) << "Plate2D border_bump 必须 >= 0";
    JPOV_CHECK_LE(plate.border_bump, 1.0f) << "Plate2D border_bump 必须 <= 1";
    JPOV_CHECK_GE(plate.border_fade, 0.0f) << "Plate2D border_fade 必须 >= 0";
    JPOV_CHECK_LE(plate.border_fade, plate.border_width)
        << "Plate2D border_fade " << plate.border_fade
        << " 超过 border_width " << plate.border_width;
    // 两层材质各自校验（图集格式约定见 flipbook.h）。
    plate.fill.flipbook.Validate();
    plate.border.flipbook.Validate();
    JPOV_CHECK_GT(plate.fill.tiling.x(), 0.0f) << "Plate2D fill.tiling.x 必须 > 0";
    JPOV_CHECK_GT(plate.fill.tiling.y(), 0.0f) << "Plate2D fill.tiling.y 必须 > 0";
    JPOV_CHECK_GT(plate.border.tiling.x(), 0.0f) << "Plate2D border.tiling.x 必须 > 0";
    JPOV_CHECK_GT(plate.border.tiling.y(), 0.0f) << "Plate2D border.tiling.y 必须 > 0";
    JPOV_CHECK(std::isfinite(plate.time_seconds))
        << "Plate2D time_seconds 必须是有限值";

    int idx = static_cast<int>(plate2d.size());
    plate2d.push_back(plate);
    order.emplace_back(DrawCommandType::kPlate2D, idx);
}

void RenderCommandList::DrawObject3D(uint32_t mesh_id, const PBRMaterial& mat,
                                      const Vec3f& center,
                                      const Vec3f& up, const Vec3f& front,
                                      float scale,
                                      bool highlight,
                                      uint32_t picking_id,
                                      const std::optional<WindCommand>& wind,
                                      bool ssr_reflector,
                                      bool casts_shadow,
                                      float shadow_depth_tol_gain) {
    JPOV_CHECK_GT(mesh_id, 0u);
    // 纹理着色要求 mesh 含 UV，运行期在 Renderer 中校验（此处不知 mesh flags）。
    int idx = static_cast<int>(object3d.size());
    Object3DCommand cmd;
    cmd.mesh_id = mesh_id;
    cmd.material = mat;
    cmd.center = center;
    cmd.up = up;
    cmd.front = front;
    cmd.scale = scale;
    cmd.picking_id = picking_id;
    cmd.highlight = highlight;
    cmd.wind = wind;
    cmd.ssr_reflector = ssr_reflector;
    cmd.casts_shadow = casts_shadow;
    cmd.shadow_depth_tol_gain = shadow_depth_tol_gain;
    object3d.push_back(cmd);
    order.emplace_back(DrawCommandType::kObject3D, idx);
}

void RenderCommandList::DrawInstancedObject(uint32_t mesh_id, const PBRMaterial& mat,
                                            std::vector<InstanceState> instances,
                                            bool highlight,
                                            const std::optional<WindCommand>& wind,
                                            float shadow_depth_tol_gain) {
    JPOV_CHECK_GT(mesh_id, 0u) << "DrawInstancedObject: mesh_id 必须 > 0";
    JPOV_CHECK(!instances.empty()) << "DrawInstancedObject: instances 不能为空";
    int idx = static_cast<int>(instanced_object.size());
    InstancedObjectCommand cmd;
    cmd.mesh_id = mesh_id;
    cmd.material = mat;
    cmd.instances = std::move(instances);
    cmd.highlight = highlight;
    cmd.wind = wind;
    cmd.shadow_depth_tol_gain = shadow_depth_tol_gain;
    instanced_object.push_back(std::move(cmd));
    order.emplace_back(DrawCommandType::kInstancedObject, idx);
}

void RenderCommandList::DrawParticles(ParticleRenderCommand cmd) {
    JPOV_CHECK(!cmd.particles.empty()) << "DrawParticles: particles 不能为空";
    particles.push_back(std::move(cmd));
}

void RenderCommandList::DrawStrip16Batch(TranslucentStrip16Batch cmd) {
    JPOV_CHECK(!cmd.strips.empty()) << "DrawStrip16Batch: strips 不能为空";
    translucent_strips.push_back(std::move(cmd));
}

void RenderCommandList::DrawStrip4Batch(TranslucentStrip4Batch cmd) {
    JPOV_CHECK(!cmd.strips.empty()) << "DrawStrip4Batch: strips 不能为空";
    translucent_strip4s.push_back(std::move(cmd));
}

void RenderCommandList::DrawStrip8Batch(TranslucentStrip8Batch cmd) {
    JPOV_CHECK(!cmd.strips.empty()) << "DrawStrip8Batch: strips 不能为空";
    translucent_strip8s.push_back(std::move(cmd));
}

void RenderCommandList::DrawStrip32Batch(TranslucentStrip32Batch cmd) {
    JPOV_CHECK(!cmd.strips.empty()) << "DrawStrip32Batch: strips 不能为空";
    translucent_strip32s.push_back(std::move(cmd));
}

void RenderCommandList::DrawGltfObject(const GltfObject& obj,
                                       const Vec3f& center,
                                       const Vec3f& up, const Vec3f& front,
                                       float scale,
                                       bool highlight,
                                       uint32_t picking_id,
                                       const std::optional<WindCommand>& wind) {
    // 内部就是多个 Object3DCommand，无新命令体。
    // picking_id/highlight/scale/wind 透传给每个 primitive（整模型统一拾取/高亮/缩放/风）。
    for (const GltfPrimitive& prim : obj.primitives) {
        DrawObject3D(prim.mesh_id, prim.material, center, up, front,
                     /*scale=*/scale, /*highlight=*/highlight,
                     /*picking_id=*/picking_id, /*wind=*/wind);
    }
}

void RenderCommandList::DrawMeshWithSkeleton(
    uint32_t mesh_id, uint32_t skeleton_id,
    const jpov::PBRMaterial& material,
    std::vector<SkinnedInstanceState> instances,
    bool highlight, bool ssr_reflector, float shadow_depth_tol_gain) {
    JPOV_CHECK_GT(mesh_id, 0u) << "DrawMeshWithSkeleton: mesh_id 必须 > 0";
    JPOV_CHECK_GT(skeleton_id, 0u) << "DrawMeshWithSkeleton: skeleton_id 必须 > 0"
        << "（先经 JPOV::RegisterUnfilledSkeletonManager + 逐片 FillSkeletonManagerSlice 创建骨架拿到 id）";
    JPOV_CHECK(!instances.empty()) << "DrawMeshWithSkeleton: instances 不能为空";
    int idx = static_cast<int>(skinned_mesh.size());
    SkinnedMeshCommand cmd;
    cmd.mesh_id = mesh_id;
    cmd.skeleton_id = skeleton_id;
    cmd.material = material;                 // 蒙皮网格材质（同 Object3DCommand.material）
    cmd.instances = std::move(instances);  // 每实例自己的插值 pose(pose_a/pose_b/ratio)在 instances 里(见 skeleton_types.h)
    cmd.highlight = highlight;
    cmd.ssr_reflector = ssr_reflector;
    cmd.shadow_depth_tol_gain = shadow_depth_tol_gain;
    skinned_mesh.push_back(cmd);
    order.emplace_back(DrawCommandType::kSkinnedMesh, idx);
}

}  // namespace jpov
