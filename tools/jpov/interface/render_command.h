// JPOV RenderCommand — 帧级渲染指令输出
//
// OneIteration::Step() 产出 RenderCommandList，描述本帧要绘制的所有内容。
// 渲染后端消费这些指令将其画到屏幕上。
//
// 设计原则：
// - 流式绘制：每帧从零构建，无跨帧资源（顶点/颜色/文本都是字面量）
// - 不同图元命令类型不同，每种类型独立存储，通过 order 队列声明绘制顺序
// - 指令描述"画什么"，不描述"怎么画"
//
// 坐标系统一约定：
//   - 2D：屏幕像素坐标，原点在窗口左上角（x→右，y→下）
//   - 3D：世界空间，右手系（x→右，y→上，z→后）
//   - 2D 文本：包围盒角点对齐（见 TextAlignment 枚举），位置含义取决于对齐方式

#ifndef JPOV_RENDER_COMMAND_H_
#define JPOV_RENDER_COMMAND_H_

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include <utility>

// geom/math_util.h 使用 M_PI，需在首次 include <cmath> 前定义 _USE_MATH_DEFINES，
// 否则 MinGW 下 M_PI 未定义（_USE_MATH_DEFINES 生效太晚）。
#define _USE_MATH_DEFINES
#include <cmath>

#include "tools/jpov/interface/log.h"
#include "tools/jpov/interface/geom.h"

#include "tools/jpov/interface/camera.h"
#include "tools/jpov/interface/flipbook.h"
#include "tools/jpov/interface/particle_types.h"
#include "tools/jpov/interface/strip_types.h"
#include "tools/jpov/interface/pbr_material.h"
// 骨架蒙皮(command 引用 SkinnedInstanceState / skeleton_id)。GL-free：仅类型,不含 GPU 细节。
#include "tools/jpov/interface/skeleton_types.h"

namespace jpov {

// 前置声明：glTF 加载结果（完整定义在 gltf_object.h，避免 include 循环）。
// DrawGltfObject 只接受按值 const 引用，无需完整类型。
struct GltfObject;

// ==================== 类型别名 ====================

// 复用 geom 库的向量类型
// Vec2f 用于屏幕空间（像素坐标），Vec3f 用于世界空间
using Vec2f = jpov::Vec2<float>;
using Vec3f = jpov::Vec3<float>;

// ==================== 字体别名常量 ====================

// 推荐字体别名常量（“CJK”/“Latin” 纯文本，非自动注册）。
// JPOV 不提供隐式默认字体：用户必须在 JPOV::Config::fonts 显式注册字体，
// 并可用这些常量作为 alias，然后在 DrawText / UiTheme::font_alias 中引用。
// 注意：stb_truetype 对 CFF (PostScript outline) 格式支持不稳定，
//       仅 TrueType outline (.ttf/.ttc) 字体可用。
inline constexpr const char* kFontBuiltinCJK   = "CJK";   // NotoSansCJK-Regular.ttc (TTC index=0)
inline constexpr const char* kFontBuiltinLatin = "Latin"; // DejaVuSans.ttf

// ==================== 颜色 ====================

// ==================== 渲染指令类型 ====================

// 渲染命令类型的枚举。
// 每种类型对应一种图元的绘制，拥有独立的结构体。
enum class DrawCommandType : uint8_t {
    kPolyline2D,        // 2D 折线（屏幕空间，像素坐标）
    kRect2D,            // 2D 实心矩形（屏幕空间）
    kCircle2D,          // 2D 实心圆（屏幕空间）
    kText2D,            // 2D 文本（屏幕空间）
    kLine3D,            // 3D 线段（世界空间）
    kTriangle3D,        // 3D 三角形（世界空间）
    kStrip3D,           // 3D 条带（世界空间，多个三角形按条带化排列，VBO 加速）
    kText3D,            // 3D 文本（世界空间，面向摄像机）
    kStrip2D,           // 2D 条带（屏幕空间，像素坐标，
                        //      多个三角形按条带化排列，
                        //      直接画到主 FBO）
    kRoundRect2D,       // 2D 圆角矩形（屏幕空间，像素坐标，
                        //      带圆角半径参数，CPU 三角化）
    kFillRect2D,        // 2D 复合矩形（屏幕空间，像素坐标，
                        //      带填充色、边框颜色/宽度、圆角半径，
                        //      利用 RoundRect2D + Strip2D 组合实现）
    kArc2D,             // 2D 圆弧/扇形（屏幕空间，像素坐标，
                        //      圆心+半径+起始角度+跨度角度，
                        //      CPU 三角化后以三角形列表渲染）
    kImage2D,           // 2D 图片（屏幕空间，像素坐标，
                        //      GPU 纹理采样 + 矩形面片）
    kPlate2D,           // 2D 板材（屏幕空间，像素坐标，
                        //      SDF 圆角矩形 + 边框剖面 + 材质平铺/翻书，
                        //      见 Plate2DCommand / src/plate2d）
    kObject3D,          // 3D 静态模型（世界空间）
                        //      GPU mesh + 纹理 + 平移 center + 旋转 up/front
    kInstancedObject,   // 3D 静态模型批量实例（世界空间，instancing）
                        //      同 mesh 摆 N 份 = 一次 instanced draw，每份一份摆放，见 InstancedObjectCommand
    kSkinnedMesh,       // 3D 骨架蒙皮模型（世界空间，instancing）
                        //      同 mesh+skeleton 的一批实例 = 一次 instanced draw
                        //      每实例在两 pose 间插值，见 SkinnedMeshCommand / DrawMeshWithSkeleton
};

// ==================== 各类绘制命令结构体 ====================

// 2D 折线（渲染分辨率空间，像素坐标，非闭合，方角端点）
// vertices: 折线的顶点序列（像素坐标，原点在渲染分辨率左上角）
// color: 整条线统一颜色
// line_width: 线宽（像素单位，>0）
// Pre-condition: vertices.size() >= 2
// Pre-condition: vertices.size() - 1 <= Renderer::kMaxPolylineEdges
//
// 坐标空间同 camera.fbo_3d_width_/height_
struct Polyline2DCommand {
    std::vector<Vec2f> vertices;
    Color color;
    float line_width;
};

// 2D 实心矩形（渲染分辨率空间，像素坐标）
//
// pos:  矩形左上角位置（像素坐标，原点在渲染分辨率左上角，x→右，y→下）
// size: 矩形的宽度和高度（像素单位，>0）
// color: 填充颜色（RGBA，分量范围 [0,1]，alpha < 1 时 blend）
//
// 坐标空间说明：
//   用户先通过 camera.fbo_3d_width_/height_ 声明渲染分辨率，
//   此后所有 DrawRect 的 pos/size 以该分辨率为空间。
//   渲染分辨率 ≠ 窗口尺寸——当两者不同时，最终输出会被拉伸贴合窗口。
//
//   例如 fbo_3d_width_=640, fbo_3d_height_=360：
//     矩形 (0,0, 320,180) 占据左上 1/4 区域
//     矩形 (160,90, 320,180) 居中
// Pre-condition: size.x > 0 && size.y > 0
struct Rect2DCommand {
    Vec2f pos;
    Vec2f size;
    Color color;
};

// 2D 实心圆（屏幕空间）
// center: 圆心
// radius: 半径（像素单位）
// color: 填充颜色
struct Circle2DCommand {
    Vec2f center;
    float radius;
    Color color;
};

// 文本对齐方式（2D 文本）
//
// 对齐点参考的是文本的包围盒边界，不是基线。
// - kTopLeft:     pos 为包围盒左上角（缺省值，保持向后兼容）
// - kTopRight:    pos 为包围盒右上角
// - kCenter:      pos 为包围盒水平垂直中心
// - kBottomLeft:  pos 为包围盒左下角
// - kBottomRight: pos 为包围盒右下角
// - kMidLeft:     pos 为包围盒左边中点
// - kMidRight:    pos 为包围盒右边中点
// - kMidTop:      pos 为包围盒上边中点
// - kMidBottom:   pos 为包围盒下边中点
enum class TextAlignment : uint8_t {
    kTopLeft = 0,
    kTopRight = 1,
    kCenter = 2,
    kBottomLeft = 3,
    kBottomRight = 4,
    kMidLeft = 5,
    kMidRight = 6,
    kMidTop = 7,
    kMidBottom = 8,
};

// 2D 文本（屏幕空间）
// text: 文本内容
// pos: 文本位置（像素单位，含义取决于 alignment）
// font_size: 字号（像素单位）
// color: 文本颜色
// alignment: 文本对齐方式
// font_alias: 字体别名（与 JPOV::Config::FontEntry::alias 对应）
//             空字符串（默认）使用第一个注册字体
struct Text2DCommand {
    std::string text;
    Vec2f pos;
    float font_size;
    Color color;
    TextAlignment alignment = TextAlignment::kTopLeft;
    std::string font_alias;
};

// 3D 线段（世界空间）
// p1, p2: 线段端点（世界坐标）
// color: 线段颜色
// width: 线段视觉厚度
//         软件渲染器简化为 1px（最小单位），
//         GL 后端可用 glLineWidth 处理。
//         不表示圆柱体或条带，仅在光栅化阶段影响像素覆盖。
struct Line3DCommand {
    Vec3f p1;
    Vec3f p2;
    Color color;
    float width;
};

// 3D 三角形（世界空间，实心，参与深度测试）
struct Triangle3DCommand {
    Vec3f p1;
    Vec3f p2;
    Vec3f p3;
    Color color;
};

// 3D 条带（世界空间，VBO 加速）
//
// 用顶点序列定义三维条带：vertices = [p0, p1, p2, p3, ...]
// 生成三角形：p0-p1-p2, p1-p2-p3, p2-p3-p4, ...
// 要求 vertices.size() >= 3，否则不绘制。
//
// 使用 GL VBO 存储顶点数据，每次绘制时更新 GPU 缓存中的顶点位置。
// VBO 在渲染器初始化时分配，跨帧共享（cache 语义）。
//
// 顶点缓存上限为 3000 个顶点（1000 个三角形）。
// 若 vertices.size() > 3000，条带被截断，仅前 3000 个顶点参与绘制。
// 此限制在注释中说明，调用方应避免超限以保证行为可预期。
struct Strip3DCommand {
    std::vector<Vec3f> vertices;
    Color color;
};

// 3D 文本（世界空间，贴在空间 quad 上，无光照纯色）
//
// 实现方式：CPU 端用 (anchor, face_direction, up_direction) 建一个正交基，
// 把文字按 font_height_world 的世界高度排布到一个空间 quad 上，quad 上采样
// 字形 atlas（与 2D 文本同一套 atlas / 同一种 UV 生成），纯色输出（无 PBR 光照）。
// 参与深度测试，被 3D 物体遮挡时自动隐藏。
//
// 与 Text2DCommand 的关系：字形排版 / 对齐语义（TextAlignment）/ 字体查找
// 完全复用同一套实现，区别只在「坐标空间」——2D 是屏幕像素，本命令是世界米。
//
// ---- 坐标系 ----
//   anchor        文字在世界空间的锚点。含义取决于 alignment（见下）。
//   face_direction 文字所在 quad 的**正面朝向**（= quad 法线）。
//   up_direction  文字的**上方向**。
//
// ⚠️ face_direction 与 up_direction **不要求严格垂直**：内部按 Gram-Schmidt
//   正交化，**face_direction 为权威方向**，up_direction 只用来定滚动（roll），
//   其垂直于 face 的分量被保留、平行于 face 的分量被剔除。
//   （与 DrawObject3D 的 up/front 处理同一套思路。）
//
//   正交化后的三轴（右手系，与 Object3D 的 left=cross(up,front) 约定一致）：
//     n = normalize(face_direction)                    // quad 法线（指向正面）
//     u = normalize(up_direction - dot(up_direction,n)*n)  // 文字上方向
//     r = cross(u, n)      // 文字右方向（从正面看，u→右→n 构成右手系）
//   文字从锚点沿 +r 排布、沿 +u 向上排布，quad 位于垂直于 n 的平面内。
//
//   退化处理：若 up_direction 与 face_direction 共线（垂直分量长度 < 1e-8），
//   无法定义滚动 → JPOV_LOG_FATAL() crash（不静默猜一个 up，违背 minimal surprise）。
//
// ---- 尺寸 ----
//   font_height_world 文字的**世界高度**（米），指字形 em 框（ascent 顶到
//   descent 底）的世界高度，是一行文字的「字号」在 3D 空间的对应量。
//
//   若想按【像素】配置字号，先用 PixelsPerMeterAt() 换算（见下）。
//
// ---- 像素/米 换算 ----
//   见 `interface/text3d_util.h` 的 PixelsPerMeterAt()：给定 anchor 与相机，
//   返回该处「1 米 = 多少像素」的换算比（透视投影下的解析解）。
//   用户可按熟悉的像素字号反算世界高度：
//     float ppm = PixelsPerMeterAt(anchor, camera, fbo_h);
//     float h   = user_font_px / ppm;
struct Text3DCommand {
    std::string text;

    // 世界空间锚点。锚的是文本**包围盒**的哪个位置由 alignment 决定，
    // 语义与 Text2DCommand 完全一致（把 2D 的「像素」换成「米」）。
    Vec3f anchor;

    // quad 正面朝向（法线）与文字上方向。二者不必垂直（自动正交化，见上）。
    // Pre-condition: 二者均非零，且**不共线**（否则无法定义滚动 → crash）。
    Vec3f face_direction;
    Vec3f up_direction;

    // 包围盒对齐方式（9 种，复用 TextAlignment）。
    //   kTopLeft（默认）: anchor 落在文本包围盒左上角
    //   kCenter          : anchor 落在包围盒中心
    //   ...其余见 TextAlignment 枚举
    // 注意：这里的「左/右/上/下」是**文字自身坐标系**的（沿 r / u 轴），
    // 不是世界坐标轴，也不是屏幕方向。
    TextAlignment alignment = TextAlignment::kTopLeft;

    // 文字的**世界高度**（米）：em 框（ascent 顶到 descent 底）的世界高度。
    // 即一行文字的「字号」在 3D 空间的对应量。
    // Pre-condition: font_height_world > 0
    float font_height_world;

    // 纯色（无光照）。alpha < 1 时按 SRC_ALPHA 混合；alpha==1 时完全实心。
    Color color;

    // 字体别名（与 JPOV::Config::FontEntry::alias 对应）。
    // 空串 → 首个注册字体；未知别名 → crash（与 DrawText 同规则）。
    std::string font_alias;
};

// 2D 条带（屏幕空间，像素坐标）
//
// 用顶点序列定义二维三角形条带：vertices = [p0, p1, p2, p3, ...]
// 生成三角形：p0-p1-p2, p1-p2-p3, p2-p3-p4, ...
// 要求 vertices.size() >= 3，否则不绘制。
//
// 顶点坐标为像素坐标，原点在渲染分辨率左上角（x→右，y→下）。
// 绘制目标直接为主 FBO（无 3D MVP 变换）。
//
// 使用 GL_TRIANGLE_STRIP 渲染，stream VBO 每帧动态上传。
//
// 顶点缓存上限为 3000 个顶点（1000 个三角形）。
// 若 vertices.size() > 3000，条带被截断，仅前 3000 个顶点参与绘制。
struct Strip2DCommand {
    std::vector<Vec2f> vertices;
    Color color;
};

// 2D 圆角矩形（渲染分辨率空间，像素坐标）
//
// pos:    矩形左上角位置（像素坐标，原点在左上角）
// size:   矩形的宽度和高度（像素单位，>0）
// radius: 圆角半径（像素单位，>=0，不能超过短边一半）
// color:  填充颜色
//
// 坐标空间与 DrawRect 一致。
// CPU 端三角化后以三角形列表形式渲染。
// Pre-condition: size.x > 0 && size.y > 0
// Pre-condition: radius >= 0
// Pre-condition: radius <= min(size.x, size.y) / 2
struct RoundRect2DCommand {
    Vec2f pos;
    Vec2f size;
    float radius;
    Color color;
};

// 2D 复合矩形（渲染分辨率空间，像素坐标）
//
// 带填充色、边框颜色/宽度、圆角半径的复合矩形。
// 利用 RoundRect + Strip2D 组合实现：
//   - 填充部分：复写 RoundRect2DCommand 渲染逻辑
//   - 边框部分：将边框环三角化后通过 Strip2D 渲染
//
// Pre-condition: size.x > 0 && size.y > 0
// Pre-condition: radius >= 0
// Pre-condition: radius <= min(size.x, size.y) / 2
// Pre-condition: border_width >= 0
struct FillRect2DCommand {
    Vec2f pos;
    Vec2f size;
    Color fill_color;
    Color border_color;
    float border_width;
    float radius;
};

// 一块板材的**一层材质**（填充区 或 边框带 各用一层）。
//
// `texture_id == 0` = 纯色（不采样纹理，直接用该层的 tint）；
// `texture_id != 0 && flipbook.fps > 0` = 按帧裁 UV 的翻书（格式约定见
// `tools/jpov/interface/flipbook.h`）。
//
// 为什么平铺/翻书参数逐层而不是整块共享：Danis 2026-10-27 要「核心一个 flipbook、
// 边界另一个 flipbook」——两层的图集、帧率、密度都可以不同（例如核心是水波、
// 边界是另一条更慢的金属流）。时间轴仍是整块共享（同一个 time_seconds）。
struct PlateLayer {
    uint32_t texture_id = 0;            // 0 = 纯色
    Vec2f tiling = {1.0f, 1.0f};        // 每边平铺次数（各分量 > 0）
    Vec2f scroll = {0.0f, 0.0f};        // UV 平移（单位 = 一整张图）
    FlipbookDesc flipbook;              // 图集网格 + 帧率（fps = 0 = 静止在第 0 帧）
};

// 2D 板材（渲染分辨率空间，像素坐标，原点左上角）
//
// 一块 UI 底板：圆角矩形轮廓在**片元里用解析距离场**求（不 CPU 三角化），
// 因此任意尺寸/圆角都有 1px 解析抗锯齿；边框带、渐变消失带、材质平铺/翻书
// 全部只是对同一个距离 d 做加减 ⇒ 零额外几何、零额外 draw call、交接处不裂。
// 实现与着色器见 src/plate2d/plate2d_renderer.h。
//
// 混合：输出**预乘 alpha**，渲染器内部临时切到 (ONE, ONE_MINUS_SRC_ALPHA)，
// 退出时恢复 2D 默认 (SRC_ALPHA, ONE_MINUS_SRC_ALPHA)。
//
// Pre-condition: size 各分量 > 0
// Pre-condition: radius ∈ [0, min(size)/2]
// Pre-condition: border_width ∈ [0, min(size)/2]；border_bump ∈ [0,1]；
//                border_fade ∈ [0, border_width]
// Pre-condition: fill / border 各层的 tiling > 0、flipbook 已 Validate、
//                texture_id == 0 或已注册
struct Plate2DCommand {
    Vec2f pos;
    Vec2f size;

    // 圆角半径（像素）。等于 min(size)/2 时退化成胶囊。
    float radius = 0.0f;

    // ---- 填充区（外轮廓向内 border_width 以内）----
    // 默认色用字面量而不是 jpov::kColorWhite：后者定义在 src/renderer.cc，
    // 默认成员初始化会 odr-use 它 ⇒ 任何只依赖本头文件的 CPU 侧程序都得链渲染器。
    Color fill_color = {1.0f, 1.0f, 1.0f, 1.0f};   // tint（无纹理时即本体色）
    PlateLayer fill;

    // ---- 边框带（从外轮廓向内 border_width 像素）----
    Color border_color = {1.0f, 1.0f, 1.0f, 1.0f};  // 边框基色（剖面在其上做明暗）
    PlateLayer border;
    float border_width = 0.0f;         // 0 = 无边框
    // 剖面曲率 [0,1]：0 = 平面带（只有常量底，无明暗），1 = 完整圆管剖面（假 3D 银色边）。
    float border_bump = 0.0f;
    // 渐变消失带宽（像素，[0, border_width]）：靠近内沿 alpha 收到 0，边淡入填充。
    // 0 = 实心边。
    float border_fade = 0.0f;

    // ---- 时间轴（两块层共享）----
    // **GPU 不取时钟**：时间由调用方给（秒，零点调用方自定），各层各自的 fps
    // 决定自己的帧号。见 flipbook.h 的格式约定 §5。
    float time_seconds = 0.0f;
};

// 2D 圆弧/扇形（渲染分辨率空间，像素坐标）
//
// center:       圆心位置（像素坐标，原点在左上角）
// radius:       半径（像素单位，>0）
// start_angle:  起始角度（度，0=3点钟方向，逆时针为正）
// span_angle:   跨度角度（度，正数=逆时针，负数=顺时针）
// color:        填充颜色
//
// CPU 端三角化后以三角形列表（扇形）渲染。
// 跨度角度绝对值 >= 360 度时绘制完整圆形。
// Pre-condition: radius > 0
struct Arc2DCommand {
    Vec2f center;
    float radius;
    float start_angle;   // 起始角度（度）
    float span_angle;    // 跨度角度（度）
    Color color;
};

// 2D 图片（渲染分辨率空间，像素坐标）
//
// 通过 GPU 纹理采样将已注册的纹理绘制到指定矩形区域。
// 纹理由 JPOV::RegisterTexture 预先注册，获取 texture_id。
//
// texture_id:  纹理句柄（由 RegisterTexture 返回）
// pos:         绘制区域的左上角位置（像素坐标）
// size:        绘制区域的宽度和高度（像素单位，>0）
// tint:        色调乘数（默认白色=不染色，可用 alpha 控制透明度）
//
// 绘制时纹理会被 UV 映射到 [pos, pos+size] 矩形区域。
// 纹理原始宽高比与 size 不一致时会产生拉伸。
//
// Pre-condition: texture_id 已注册且未释放
// Pre-condition: size.x > 0 && size.y > 0
struct Image2DCommand {
    uint32_t texture_id;
    Vec2f pos;
    Vec2f size;
    Color tint;
};

// 点光源（世界空间）
//
// 光照计算采用 GGX PBR BRDF（Cook-Torrance：NDF + Fresnel + Geometry），
// 结果 = ambient * AO + diffuse + specular + emissive。
// 衰减为线性：强度随距离从 1.0（pos 处）衰减到 0.0（linear_radius 处），
// 超出 linear_radius 的光源对像素贡献为 0。
//
// 五个字段（构造时按此顺序 push_back 聚合初始化）：
//   { position, color, linear_radius, physical_radius, intensity }
// 例: { {3,0,0}, {1,1,1,1}, 6.0f, 0.5f, 1.0f }
//     = 位于 (3,0,0)，色调白、亮度 1.0（≈100W 灯泡）、有效距离 6 米、
//       光源球物理半径 0.5 米。
// 见 LIGHT_INTENSITY.md：color 只表达色调，亮度量级由 intensity 承载。
//
// Pre-condition: linear_radius > 0
struct PointLight {
    Vec3f position;
    Color color;              // 光源**色调/色温**（暖白/火光/霓虹等），区间 [0,1]
    float linear_radius;      // 线性衰减的最大有效距离（米）

    // 光源球体的物理半径（米）。**这是光源的几何属性**，两个作用：
    //
    //  ① Representative Point（Karis 2013, 'Real Shading in Unreal Engine 4'）：
    //     把光源当作有体积的球，从光源球上选一个“代表点”（沿反射方向）来打 specular，
    //     避免金属/光滑面在纯点光源下“全黑”。
    //  ② 镜面高光的**带宽下限**（逐像素角半径 θ = asin(R/dist)，并进 `a2 += (θ/2)²`）：
    //     这才是“灯越大高光越柔/越宽”的来源 —— ① 只挪方向，**不改 lobe 宽度**。
    //
    // ⚠️ **不需要**、也**不允许**把带宽关掉：填 0 时 JPOV 按
    //   `kMinPointLightAngularRadiusRad`（≈1 屏幕像素的角半径）兜底，不会退化成 δ。
    //   理由：δ 光源打在光滑面上 D ≡ 0 ⇒ 高光静默消失（镜子里看不到灯的像），
    //   那是数值陷阱而不是物理（真实灯的半径永远 > 0）。想要“灯的圆盘像”就填真实半径。
    // 典型值：灯泡 ~0.02–0.05，方块大小 ~0.5。
    float physical_radius = 0.0f;

    // intensity：点光源亮度标量（乘到 color 上）。
    //   intensity=1.0 ≈ 一只 100 W 白炽灯泡（≈1600 流明）。
    //   点光源的几何/距离衰减由 linear_radius 独立处理，intensity 只锚定发光总量。
    float intensity = 1.0f;

    // 有效范围（供 culling 等使用）。
    // 当前线性衰减模式下直接返回 linear_radius；
    // 后续支持其他衰减函数时可通过此接口区分。
    float effective_range() const { return linear_radius; }
};

// 点光源的**最小角半径**（弧度）。
//
// 语义：`PointLight::physical_radius` 填 0（或极小的值）时，JPOV 在把光源数据上传成
// 纹理时把它钳到这个下限（见 src/lights_texture.cc），于是光滑表面仍然拿得到一个
// **可采样**的带宽，而不是退化成 δ（δ × δ ⇒ D ≡ 0 ⇒ 高光静默消失）。
//
// 取值的依据：720p / 60° 垂直 FOV 下 1 个屏幕像素 ≈ 0.0015 rad。带宽小于一个像素
// 就又会掉回“有时命中有时不命中”的闪烁区间，所以下限取 1 像素级。
// ⚠️ 它只影响**带宽**（`a2 += (θ/2)²`），对代表点的方向影响可忽略（1.5 mm）。
inline constexpr float kMinPointLightAngularRadiusRad = 0.0015f;

// 点雾体的衰减剖面（v1 先给常见几种；更丰富的剖面后续按需扩）。
//
// 雾体的衰减剖面（v1 先给常见几种；更丰富的剖面后续按需扩）。
//
// 剖面给出**圆角外壳归一化距离 t ∈ [0,1]** 处的相对消光权重 w(t) ∈ [0,1]；t > 1 处 w = 0。
// 对 kRoundBox：**内盒（用户配的长宽高）内无衰减**（w = 1）；t 从内盒表面(0) 到外壳表面(1)，
// 由本剖面塑形。点处消光 = sigma · w(t)（见 PointFog.sigma），本字段只定「圆角壳形状」。
enum class FogAttenuation : uint8_t {
    kUniform = 0,      // 均匀：w = 1（硬边：外壳与内盒同密度）
    kLinear = 1,       // 线性：w = 1 − t
    kQuadratic = 2,    // 二次（穹顶/平滑）：w = 1 − t²
    kExponential = 3,  // 指数（归一化到外壳边缘为 0）：w = (e^{−k·t} − e^{−k}) / (1 − e^{−k})，k = 4
};

// 点状雾体（世界空间）—— JPOV 雾火管线的用户级输入（**圆角盒**）。
//
// **高自由度 box**：用户直接配 box 的**空间位置**（center）+ **长宽高**（size）；box **外侧**
// 再包一层厚度 = radius 的**球面圆角外壳**。box **内部无衰减**（w = 1）；圆角壳区按 attenuation
// 剖面从内盒表面（w≈1）衰减到外壳表面（w=0）。渲染走 Fog 体积管线（屏幕 tile 剪枝 +
// froxel 摊销；见 tools/jpov/docs/jpov_fog_design.md）。
//（2026-11-23：曾经的「远景雾」通道已整体删除；需要远景/地平线发白时，用本结构
//  摆一个大的薄板盒子来凑合，注意它吃光照、占每 tile 预算。）
//
// ── 散射 vs 自发光（辐射传输的源项，二者在此**显式分开**）──
//   J = σ_s · L_light  +  ε        （每米）
//       └ 散射：借外光 ┘   └ 自发光：自生 ┘
//   · 散射（albedo）：依赖外部光照（无光则无贡献），强度 ∝ 消光；把入射光「染色」。
//   · 自发光（emission）：与光照**无关**（黑屋自亮），独立于密度；颜色/亮度自带（HDR）。
//   段贡献（长 Δz、光学深度 Δτ = σ_t·w·Δz）：
//     S_seg = albedo·L_light·(1−e^{−Δτ})  +  (ε/σ_t)·(1−e^{−Δτ})
//   自发光项薄极限 → ε·Δz，与密度无关（不乘 σ）。
//
// 字段（按此顺序聚合初始化）：
//   { center, size, radius, sigma, albedo, emission, attenuation }
// 例: { {0,1,0}, {4,3,2}, 0.5f, 1.5f, {0.8f,0.8f,0.8f,1.0f}, {0,0,0,1}, FogAttenuation::kQuadratic }
//
// Pre-condition: size 各分量 > 0；radius >= 0；sigma >= 0；albedo 各通道 ∈ [0,1]；emission 各通道 >= 0
struct PointFog {
    Vec3f center;                 // box 空间位置（世界坐标）
    Vec3f size;                   // box 长宽高（米，各 > 0）—— 无衰减的内盒
    float radius;                 // box **外侧**的球面圆角外壳厚度（米，>= 0）；0 = 硬边盒
    float sigma;                  // 消光系数 σ_t（1/m，>= 0）—— 物理量纲，非「强度」
    Color albedo;                 // 单散射反照率 a = σ_s/σ_t ∈ [0,1]（散射色，逐通道）
    Color emission;               // 自发光系数 ε（HDR 辐射亮度/米，>= 0）；与密度无关
    FogAttenuation attenuation;   // 圆角外壳的衰减剖面（形状）
};

// Fog（froxel 体积雾）管线参数。
//
// 由雾火查看器暴露以调参；仅在 point_fogs 非空时生效（空则整条管线跳过）。
// 设计见 tools/jpov/docs/jpov_froxel_design.md。
//
// ⚠️ 雾火**始终**走物理光照（ambient + 太阳×CSM + 点光源 tile culling）；
//    「无光照 / base 发射」链路已移除（Danis 2026-10-10：既然这么物理，不再提供非物理绘制）。
//
// Pre-conditions: sun_phase_g ∈ [0, 0.95]；sun_gain >= 0；z_far > z_near > 0；
//                 nz 为完全平方且 ∈ [kMinNz, kMaxNz]；tile_px ∈ [kMinTilePx, kMaxTilePx]。
struct FogParams {
    // 所有光源（太阳 + 点光源）内散射的 Henyey-Greenstein 相位各向异性 g ∈ [0,0.95)；
    // 0=各向同性。越大 ⇒ 迎着光源看时雾越亮（god ray 更明显）。不作用于 ambient（各向同性）。
    float sun_phase_g = 0.5f;
    // 太阳项额外增益（1=物理）。用于把 god ray 拉到想要的观感强度；只作用于太阳项。
    float sun_gain = 1.0f;
    // froxel z 分布区间（米）。与相机近远平面**解耦**；切片生长系数只由比值 far/near 定。
    // MVP: near=0.1, far=2000 ⇒ R=(20000)^{1/nz}。near 别设太小（浪费近端）。
    float z_near = 0.1f;
    float z_far = 2000.0f;
    // ── froxel 网格分辨率（两个**独立**自由度）──
    //   nz      : 每柱 z 切片数。必须是**完全平方**（存储块边长 sblock = √nz，方阵铺砖）。
    //   tile_px : 每个 Nxy 单元的**屏幕像素**边长（每轴）。
    //   派生量：
    //     sblock = √nz；
    //     Nxy    = ceil(W/tile_px) × ceil(H/tile_px)；
    //     k（超屏/屏，“每轴”） = sblock/tile_px，面积/耗时 ×k²；
    //     froxel 纹理 = Nxy.x·sblock × Nxy.y·sblock。
    //   约束（JPOV 会 CHECK，见 fog_renderer.cc）：
    //     nz ∈ 完全平方且 ∈ [kMinNz, kMaxNz]；tile_px ∈ [kMinTilePx, kMaxTilePx]；
    //     派生 froxel 纹理两轴 ≤ kMaxFroxelDim。
    int nz = 256;
    int tile_px = 16;
};

// 全局平行光（太阳 Directional Light）。
//
// 与点光源不同：无位置、无衰减、影响所有片元，因此不走 tile culling，
// 作为全局单一光源独立上传。平行光用正交 shadow map 产生影子
//（见 RenderCommandList.sun + Renderer 的 shadow pass）。
//
// direction 是光**传播方向**（从光源指向场景的单位向量，y-up 世界，
// 如正午太阳直射向下约 (0,-1,0)）。“朝上”（+y）的表面接收最强光照。
struct DirectionalLight {
    Vec3f direction;      // 光传播方向（从光源指向目标，建议归一化）
    Color color;          // 光**色温/色调**（太阳白光或暖色夕阳光），区间 [0,1]
                          // 见 LIGHT_INTENSITY.md：color 只表达色调，不承载亮度量级。
    float intensity = 1.0f;  // 亮度标量。intensity=1.0 ≈ 正午直射太阳 100,000 lux。

    // 天体的**角半径**（弧度，> 0）。太阳 0.00465（0.2667°），月亮 0.00452。
    //
    // 物理：太阳不是点。真实角径 0.53°，在 720p/60°FOV 下约 **6.4 像素** —— 是可分辨的，
    //   所以它不是“不可见的细节”，而是镜面高光的**带宽下限**。
    // 为什么需要：完美镜面（roughness→0）+ 平行光 = 两个 δ 相乘 ⇒ 点值无穷、只能积分，
    //   逐像素采样只能拿到 ∞ 或 0。给光源一个有限角尺寸后 `a2_eff ≥ (θ/2)²` 就有定义
    //   （GGX 的 D 归一化 ⇒ 总能量仍是 F·E⊥，只是峰值降、覆盖变宽，**不会爆亮**）。
    //   推导与业界解法见 `known_issue.md` §11。
    // 为什么不用“球光源 + 距离”：唯一可观测的量就是 θ；给距离只会带回视差
    //   （10 km 外 100 m 场景就有 0.57° 方向漂）与浮点精度问题。
    // Pre-condition: > 0（Renderer 里 CHECK）。填 0 = 没有带宽 ⇒ 静默回到 δ，
    //   而 δ 在 `roughness=0` 时会让 D 恒为 0（高光直接消失），极难排查。
    float angular_radius = 0.004654f;
};

// 全局环境光（Ambient Light）—— 从四面八方均匀照亮物体的间接光。
//
// 与太阳平行光（DirectionalLight：有方向、有影子）和点光源（有位置、
// 有衰减）不同：环境光**无方向、无衰减、无影子**，是 PBR 结果里
// ambient * base_color * AO 那一项，让背阳面不至于全黑。
//
// 来源任意：天空（蓝天/夜空/晚霞）、岩浆湖（洞穴橙红）、雪地反光、
// 室内漫反射等。由场景显式手配；也可由 SkyCommand 推导后填进来（demo 的
// MakeSkyLighting 就是这么做的）——但**推导是调用方的事**，渲染侧不从 sky 反推。
// 不给 = 没有环境光 = 暗（不兜底默认亮度）。
struct AmbientLight {
    // color：环境光**色调**（RGB，乘到材质 base_color 上）。
    //   - 中性灰白 (1,1,1) = 无色偏；
    //   - 天空日间可偏蓝，洞穴岩浆湖可偏橙红，夜空偏深蓝；
    //   - 见 LIGHT_INTENSITY.md：color 只表达色调，区间 [0,1]，不承载亮度量级。
    Color color = {1.0f, 1.0f, 1.0f, 1.0f};

    // intensity：环境光亮度标量（乘到 color 上，再乘 AO）。
    //   - intensity=1.0 ≈ 正午晴空亭子阴影的环境光 ≈ 20,000 lux。
    //   - 0 = 无环境光（物体背阳面纯黑，只剩直射光/emissive）；
    //   - 夜晚应远小于日间（如 ~0.01），否则“夜里物体太亮”；
    //   - 可 >1 做整体提亮；
    //   - 负值在 shader 里 clamp 到 0。
    float intensity = 1.0f;

    // tricolor：**可选**的三色垂直梯度环境光（增量扩展；不设 = 用上面的单色 color）。
    //   设置后，按**片元法线朝向**在三色间插值，替代单色 color：
    //     法线朝上 → [0]天，水平 → [1]天际线，朝下 → [2]地（N.y∈[−1,+1] 分段线性，天际线中继）。
    //   用途：给环境光加方向感（上/下/侧的明暗与冷暖差异），去掉单色 ambient 的“塑料平感”；
    //     下半球有非零“地色”兜底，不会死黑。数组顺序**固定** [天, 天际线, 地]，勿换位。
    //   与 color 互斥（设了 tricolor 就忽略 color）；intensity 依旧生效（整体亮度标量）。
    //   常见来源：SkyCommand::AmbientTricolor()（天光推导，昼夜/浊度/季节同源）；
    //     山洞等封闭场景可绕过天光、直接手填三色。
    std::optional<std::array<Color, 3>> tricolor = std::nullopt;

    // 体积消费者（水体介质 / 雾场）用的**纯色等效**：把三色按球面权重塌成一个色。
    //
    // 为什么体积需要它：tricolor 的定义是「环境亮度随**表面法线** N 的 y 分量分段线性」，
    //   而体积（介质/雾）里没有法线，只有「周围各个方向的入射」。二者对接的物理量是
    //   内散射源 ∮p(ω',ω)·L(ω')dω'：各向同性相位下它就等于 L 的**球面平均**。
    //
    // 推导（μ = 方向余弦 = N.y，三色顺序 [天, 天际线, 地]）：
    //   μ∈[0,1]  （天际线→天）：L = h + (s − h)·μ
    //   μ∈[−1,0]（天际线→地）：L = h + (g − h)·(−μ)
    //   dω = 2π·dμ ⇒ μ 在 [−1,1] 上**均匀** ⇒ 球面平均
    //   L̄ = ½·[∫₀¹L dμ + ∫₋₁⁰L dμ] = ½·[(h+s)/2 + (h+g)/2] = **(s + 2h + g)/4**
    // ⇒ 权重 天 : 天际线 : 地 = **1 : 2 : 1**。
    //
    // 换一条路（把三色当「该法线朝向的辐照度 E」、换成辐亮度 E/π 再球面平均）得到
    //   完全相同的权重比，只差一个整条 ambient 通路共有的 1/π 常数 ⇒ 权重是稳的。
    //
    // 对 HG 相位（g≠0）：本量保持 0 阶矩（总散射能量）不变，方向性由相位函数与直射项承担。
    // ⚠️ 因为 AmbientTricolor() 的归一化是对**算术均值**做的，所以 1:2:1 的结果与单色
    //   AmbientColor() 的整体亮度会有 (s−g)/12 量级的差（约 5%，天比地亮多少就差多少）——
    //   这是球面平均与算术平均的固有差别，不再额外加归一化去掩盖它。
    //
    // 未设 tricolor 时直接返回单色 color（单色路径逐字节不变）。
    Color IsotropicColor() const {
        if (!tricolor.has_value()) {
            return color;
        }
        const std::array<Color, 3>& t = *tricolor;   // [0]=天 [1]=天际线 [2]=地
        return Color{0.25f * t[0].r + 0.5f * t[1].r + 0.25f * t[2].r,
                     0.25f * t[0].g + 0.5f * t[1].g + 0.25f * t[2].g,
                     0.25f * t[0].b + 0.5f * t[1].b + 0.25f * t[2].b,
                     1.0f};
    }
};

// ==================== 环境镜面反射（IBL 的镜面项）====================
//
// PBR 的镜面项由**两半**组成，缺一不可：
//   ① 直射高光 —— 点光源/太阳的 GGX 项，一直都有（`total_specular`）；
//   ② 环境镜面 —— 材质对**周围环境**的镜像反射，本结构补的就是这一半。
//
// 为什么必须补：metallic=1 的材质没有漫反射，它的“颜色”**完全来自**环境反射。
// 只有①时，金属除了太阳打出的那一小块高光以外无处取光，呈暗黑块状
//（demo/skylight_scene.h 的 index 2 那条注释「无漫反射，纯环境反射」描述的正是
// 这一项 —— 而管线此前从未实现过它）。
//
// 光源就是 SkyCommand（**不是**另一份独立配置，避免同一物理量出现两个来源）：
// Renderer 每帧把天空渲成一张 128² 的 cubemap（6 个面；**只含大气色，不含日月盘/
// 光晕** —— 日月的直射已由①给出，重复叠加会两倍亮），片元按 `reflect(-V, N)` 采样，
// 并用 mip 级近似粗糙度带来的模糊。
//
// Pre-condition: 本帧必须设置 `cmds.sky`（环境镜面的光就是天光，没有天光就没有反射源）。
//   缺失时 Renderer 直接 JPOV_LOG_FATAL()，不静默退化 —— 静默会让“为什么金属是黑的”
//   这个问题重新变成一个要查代码才能回答的问题。
struct EnvSpecular {
    // 天光消费量 [0,1]：1 = 全部消费天光（物理值），0 = 完全不消费（**完全关闭**：
    // Renderer 不渲探针、不上传 uniform，与未设置该字段等价；不代表“等价但照旧付费”）。
    //
    // **全局**旋钮，不是 per-object：per-obstacle 的“这个物体能看见多少天光”
    //（墙角的金属该暗、开阔处的该亮）计划由更强的体素光场接管，本版不做。
    // 因此这里只有一个标量，没有任何 per-command 字段。
    float sky_scale = 1.0f;
};

// ==================== 屏幕空间反射（SSR）====================
//
// 用法：`cmds.ssr = SsrConfig{...};`（同时必须有 `cmds.env_specular`）。
// 语义：**SSR 不是"再加一层反射"，而是把 EnvSpecular 那一项的估计器换掉**。
//   屏幕里有数据的地方用 SSR 算出的辐亮度；拿不到的地方（类型不是 kHit）原样退回
//   EnvSpecularTerm ⇒ A=0 的像素与"没开 SSR"**逐字节相同**（单调改进，不引入新失败模式）。
//
// ── 运行机理（一趟四步，全在 GPU 上）──
//   ① 属性 pass：把**所有**不透明物体再画一遍（不写深度），输出
//        rgb = 视空间法线、a = 掩码（1 反射体 / 0.5 有法线非反射体 / 0 无数据）。
//        遮挡物的法线也要，因为射线会撞到它们；镂空材质走带 discard 的变体。
//   ② 降采样（SsrDownsample）：N×N 组里取**窗口深度最小**的 texel，color/depth/normal
//        三张图必须同源 ⇒ SSR 分辨率的三张输入。
//   ③ 反射求交（SsrRenderer）：每个镜面像素沿反射方向在**屏幕空间**逐格 DDA 前进，
//        命中判据 = 射线段的深度区间与该格柱体 [z, z+T] 相交（T = 厚度，补偿"深度缓冲
//        只存最近表面"）。输出三样：命中颜色 / ray_ratio / 类型（命中·天空·出屏·预算耗尽）。
//   ④ 预滤波（SsrFilter）：把 SSR 结果做成**覆盖率加权的 mip 链**（空像素填充 + A 跟着降）
//        —— 粗糙度越高采的 mip 级越大，倒影就越糊；这是"磨砂感"的唯一来源。
//   ⑤ 融合（SsrFusion）：用 A 预乘的双边核（深度 + 法线软权）把低分辨率结果升采样回
//        全分辨率，然后**替换**环境镜面项：
//          out = hdr + mask·A·ao·(ssr_L·weight − env_term)
//
// ── 成本 ──
//   成本 ∝ 屏幕面积 × 射线预算。唯一的成本旋钮是 `resolution_scale`（1/N）；
//   `max_ray_pixels` 决定反射能"看多远"，也直接是每像素的最大步数。
//
// ── Pre-condition ──
//   · 必须同时设置 `env_specular`（SSR 要重算"被替换掉的那一份"，没有 env 就无从替换，
//     Renderer 会 JPOV_LOG_FATAL()）；
//   · 只有 `ssr_reflector = true` 的物体参与反射（其余像素照常走 env，A=0）；
//   · 反射体材质**逐像素**（属性纹理附件 1：F0 + roughness），同屏可以混搭。
struct SsrConfig {
    // 开总闸。false = 整条链路（属性 pass / 降采样 / SSR / 合成）一次都不跑，零开销。
    bool enabled = false;

    // SSR 的**降采样倍率**（1/N）：N ∈ {1,2,3,4}，用 resolution_scale = 1/N 表达
    // （1.0 / 0.5 / 0.3333 / 0.25，其它值直接 FATAL）。
    // 这是**唯一的成本旋钮**：成本 ∝ 面积，画面损失只是反射的锐度。
    // N=3 不是 2 的幂：降采样与升采样都是"整数格 + 双线性/加权"，与 2 的幂无关。
    float resolution_scale = 0.5f;

    // 厚度：T = max(N_px · θ_px · d, min_thickness_m)，单位是 **SSR 像素**（θ_px 按 SSR 分辨率算）。
    // 半分辨率下同一个 N_px 对应的世界厚度会自动翻倍（见设计文档 §9.3），观感基本一致。
    float thickness_pixels = 6.0f;
    float min_thickness_m = 1.0e-4f;

    // 射线长度上限：米（物理）与 **SSR 像素**（屏幕预算 = 覆盖范围 = 成本）。
    float max_distance_m = 1000.0f;
    int max_ray_pixels = 220;

    // ── 体素柱（2026-11-13 定稿：无开关，全部同时生效，都只往"厚"了加）──
    // back = min( 同面并集,  c·T 的 far 端,  全局最小厚度 t_min 的 far 端 )
    //   · 同面并集：front = 该格真实 w，back 从同面邻居的 front 取 min（见 ssr_integration）
    //   · c·T：T = thickness_pixels · θ_px · z（老的线性模型，仍在，作为下限之一）
    //   · t_min：min_thickness_m（绝对下限，近处防零厚度）
    // 三者都是"往更远"扩（w 更小），取 min 即"取最厚"。
    float slab_min_thickness = 0.01f;   // 同面并集的基线相对厚度（防零厚度自交），1% ≈ 6 px @N=1
    float slab_gate_rel = 0.02f;        // 同面判定的深度残差门槛（相对）
    float slab_gate_cos = 0.94f;        // 同面判定的法线夹角门槛（cos ≈ 20°）


    // 掠射淡出（2026-11-13）：镜像视图与主视图对被反射面（Q）的前缩比差太多时，
    // 屏幕空间里根本没有足够信息（典型：桌面底面在主视图只剩一条缝，镜像视图却近乎正对）。
    //   kappa = cos(θ_mirror) / cos(θ_primary)   （θ = Q 法线 × 视方向）
    //   1 = 两个视角一样（不淡出）；越大 = 越需要"凭空放大"
    // A 用 smoothstep 从 fade_start 淡到 fade_end（kappa 越大 A 越接近 0，交回 env 兜底）。
    // 关掉时逐字节等于旧行为。
    // 只有两个阈值（2026-11-13 定稿）：想关就把 end 设得比 start 小（或都设很大）。
    float grazing_fade_start = 2.0f;   // kappa ≥ 它开始淡出
    float grazing_fade_end = 10.0f;    // kappa ≥ 它完全交给兜底

    // ── A 的三个淡出（2026-11-13）：只乘在 A 上，颜色/命中/距离都不动 ──
    // 单位 = 全分辨率屏幕像素（接入层 /N 折成 SSR 像素）；0 = 关闭该条；曲线 smoothstep。
    //   ① 预算：A *= fade(max_ray_pixels − σ)，σ = P→Q 的像素距离（= 命中点屏幕弧长）。
    //   ② P 贴边：倒影贴着画面边框会被硬切 ⇒ 留一圈缓冲带。
    //   ③ Q 贴边：反射源本身在画面外沿 ⇒ 可信度低。② 和 ③ 是两个不同位置的问题，各一个旋钮。
    // 三者与掠射淡出（kappa）是**乘法**关系，任何一条为 0 都等于"这里交回 env"。
    // 默认全 0 ⇒ 逐字节等于旧行为。
    float fade_budget_pixels = 0.0f;
    float fade_edge_pixels = 0.0f;
    float fade_hit_edge_pixels = 0.0f;

    // ── 三个遮丑滤波器（2026-11-13）：都在 SSR 分辨率、mip 链之前；默认全关 ──
    // 各自独立，可单独开对比，也可叠（固定顺序：补洞 → 离群 → 小波）。
    //   ① filter_hole_fill：形态学补洞，只补两侧都命中的 1px 缝（治梳齿）。
    //   ② filter_outlier_clamp：3×3 方差引导，把偏离 k·σ 的样本夹回（治毛刺）。
    //   ③ filter_atrous：边缘保持 à-trous（深度/法线引导），A 当"样本数"一起平均（多尺度）。
    // 详见 ssr_filter.h 顶部。
    bool filter_hole_fill = false;
    bool filter_outlier_clamp = false;
    bool filter_atrous = false;
    float filter_clamp_sigma = 2.0f;    // ② 允许偏离几倍标准差，> 0
    int filter_atrous_iterations = 1;   // ③ 1..3（步长 1/2/4；≥2 趟明显发虚）

    // ── 背面命中（2026-11-13）：模块照常给颜色，**处置权在融合层**，两个正交 flag ──
    // 背面命中 = 射线从某个面的背后穿出（法线朝相机、射线朝屏幕里）。它的颜色是那一格的
    // **正面色**（背面在屏幕空间里不存在），所以"几何对、颜色近似"。
    //
    //   backface_use_ssr：false = 交回 env（**默认，与旧行为逐字节相同**）；true = 用 SSR 颜色。
    //   backface_dim    ：该像素最终采用的那份颜色的亮度因子，1 = 不压暗（默认）。
    //  二者正交：
    //     (false, 1.0) → 等于"不算命中"，画面与没有这条通路时逐字节相同
    //     (false, 0.2) → 只保留 20% 的 env（旧版 backface_env_scale 的语义）
    //     (true,  1.0) → 当作正常命中
    //     (true,  0.25)→ 用背面位置的颜色，整体压暗（本 PR 的推荐档）
    // A（覆盖率）在这里**不参与**：背面命中一样受"信息压缩比"（掠射 kappa）导致的 A 淡出，
    // 那条 fallback 无法避免，也不应为背面单独放宽。
    bool backface_use_ssr = false;
    float backface_dim = 1.0f;

    // 每镜面像素切几条 lane：tile 边长 T ∈ {1,2,4,8}（只改并发粒度，不改画面）。
    // 搭配口诀：T² ≤ max_ray_pixels/4。
    int tile_size = 2;

    // ── 升采样的值域项（深度 + 法线的**联合**软权，2026-11-02 定稿）──
    //
    // 硬阈值的结构性毛病：阈值附近必然跳变，只要画面里有跨阈值的连续梯度（掠射最典型），
    // 就会沿等值线整行/整片现形 —— 实测是"周期 = 降采样倍率的横向条纹"+"贴地平线黑带"。
    // 现在只有一套判据，三条一起用：
    //   ① 法线夹角软权 clamp(dot(n_hi, n_lo), 0, 1)（业界普遍做法）
    //   ② 深度软权，且比的是"用 1/z 的屏幕仿射梯度**预测**到本像素位置"的残差 ——
    //      直接比两个 w 的数值在掠射下必然误判（同一平面相邻行能差一倍）
    //   ③ 残差超 hard_cut 才硬拒（数量级不同 = 真剪影，挡串色）
    //
    // 历史：这里曾经有个"Unity 式（不判深度）"的对照档，2026-11-02 按 Danis 要求删除。
    // 结论记在这里：那一档在本仓库的镜面场景里与联合软权只差 0.05% 像素（地板是一整块
    // 平面，几乎不触发深度拒绝）；差异只在"深度不同但法线相近"的接缝（箱子顶面 vs 它
    // 后面的地板）才显现 —— 联合判据在那类地方更稳，代价是每像素多 2 次取纹理。
    // upsample_depth_tolerance：**软权尺度**（rel 等于它时权重约减半），不是硬阈值。
    float upsample_depth_tolerance = 0.02f;

    // rel 超过它 ⇒ 硬拒。数量级不同的深度差只能是"真跨表面"（剪影），留着它挡串色。
    float upsample_hard_cut = 0.5f;

    // 权重下限（相对空间权）：保证 Σw > 0，永不出现"整片黑"的孔洞。
    float upsample_weight_floor = 1.0e-3f;

    // ── hint 细化（"喷雾"，2026-12-01）──
    // 设计：`docs/jpov_ssr_hint_design.md`。用低分辨率 SSR 的命中位置当提示，在升采样那一趟
    // 里做全分辨率重求交，命中的格子用它的颜色**覆盖 L**。
    //   · 只改 L：A 与 backface 不变（消费端无感）；
    //   · 关掉（默认）⇒ 逐字节等于旧行为，gold 不动；
    //   · r 的物理含义是"我最多愿意在 Q 周围多宽的窗口里找"（单位 = SSR texel）。
    bool hint_enabled = false;        // 总闸
    // 算法参数**无旋钮**（2026-12-03 定案）：r 固定 2.0 SSR texel、4 邻并集、
    // 射线方向用低分最近邻法线。
    // 调试视图（只影响画面显示，不影响任何算法参数）：
    //   0 = 关；1 = 命中三色/四色（绿=窗口内命中，蓝=有窗口未命中，红=无窗口，
    //       橙=窗口外命中，亮灰=没有有效 Q）；2 = P + 射线 + 4 个 Q 的叠加图
    //       （环境变量 SSR_HINT_DEBUG=px:X,Y 指定 P）；3 = 主 pass 覆盖率 A 灰度；
    //   4 = hint 替换率 alpha 灰度。
    //   5 = 橙色像素抽样：按 hint_debug_ratio 抽样状态 5 的像素，把每条射线的
    //       [起点 → 实际命中点]、命中点、4 个 Q 核画到一张独立叠加图（tone map 后混合）；
    //       同一对象共用一种紫色系颜色，便于对上号。
    int hint_debug = 0;
    // 抽样叠加（hint_debug == 5）：抽样比例 1/N 与要抽的状态（5 = 橙 / 窗口外命中）。
    int hint_debug_ratio = 50;
    int hint_debug_state = 5;

    // 全局 AO（本管线没有 SSAO；逐物体的材质 ao 常量对场景无意义，故只留一个旋钮）。
    float ao = 1.0f;

    // ── 粗糙度（2026-11-02 起**逐像素**，来自属性纹理附件 1）──
    //
    // 这里不再有 base_color/metallic/roughness：合成层读逐像素 (F0, roughness)。
    // 旧做法（一套材质）在同屏两种反射材质时必然算错，是 10-31 "铬人腰部蓝光"的根因。
    //
    // 两个**全局**旋钮（与材质无关，属于算法/成本）：
    //
    // roughness_cutoff：粗糙度**超过它就不发射线**（直接交回 env 的 mip 天空）。
    //   粗糙表面的正确答案是一个宽积分，单条镜面射线表达不了；FidelityFX SSSR 的
    //   tile classification 用的是同一条规则。1.0 = 从不跳过（旧行为）。
    //   建议 0.55~0.7：再高的话 mip 链本身也已经糊到看不出形状，射线纯属浪费。
    float roughness_cutoff = 0.6f;

    // roughness_to_lod：roughness → mip 级数的斜率（"磨砂"强度）。
    //   lod = clamp(roughness × 该值, 0, 级数−1)；0 = 永远锐利（旧行为）。
    //   mip 级在 SSR 分辨率上 ⇒ 「1 级 = 2^LOD 个 SSR 像素」的方框平均（1:2 时 ×2 到屏幕像素）。
    //   默认 8：0.15→LOD1.2（刚起糊）、0.30→LOD2.4（明显磨砂）、0.55→LOD4.4（近乎无形状）。
    //   线性而非 r²：理由见 ssr_fusion.cc 里那段注释（r² 会让 0.2~0.4 这段几乎不糊）。
    float roughness_to_lod = 8.0f;

    // 调试视图（关 = 0）：
    //   1 = A 覆盖率灰度（看洞/漏在哪）
    //   2 = 直通（只出 hdr 副本，等价于"没开 SSR"）
    //   3 = SSR 采到的辐亮度（不经材质/环境项）
    //   4 = ray_ratio 灰度（命中点用了多少屏幕预算；越亮越接近预算上限）
    int debug_coverage = 0;
};

// 水皮 SSR 的默认参数（Danis 2026-11-27 定：**独立**配置、**默认开**）。
//
// 与实心场景的 `SsrConfig` 是同一个类型、但**两个独立实例**（`cmds.ssr` 管实心，
// `cmds.water->ssr` 管水皮）：两者的正确值差得很远（水面几乎总是掠射、反射距离长、
// 没有逐像素材质）。共用一个实例会变成"调水皮把地板搞坏"。
//
// 与实心不同的几处（都体现在下面的默认值里）：
//   · roughness_cutoff = 1：水面的粗糙度已经按**像素内法线方差**逐像素算好（见水皮 query
//     pass），再按阈值跳过射线等于把远处整片倒影扔掉；
//   · max_distance_m / max_ray_pixels 更宽松：水面上能看到的反射都很远（岸/船）；
//   · 遮丑滤波器默认开（补洞/离群；小波关）：水面的 SSR 也是屏幕空间，1px 缝/毛刺同样要压。
// 明确**不设**的字段：ao / backface_* / debug_coverage 只由实心 `SsrComposite` 解释，
// 水皮直接消费 `SsrChainResult::reflection_tex`，这些字段在水皮链路上没有语义。
inline SsrConfig DefaultWaterSsrConfig() {
    SsrConfig c;
    c.enabled = true;
    c.resolution_scale = 0.5f;
    c.thickness_pixels = 6.0f;
    c.min_thickness_m = 1.0e-4f;
    c.max_distance_m = 1000.0f;
    c.max_ray_pixels = 220;
    c.roughness_cutoff = 1.0f;
    c.roughness_to_lod = 8.0f;
    // 遮丑三件套里补洞/离群默认开、小波关（水面用的就是装置里的这三个，实心那套 backface
    // 字段在水皮链路上不参与，故不设）。
    c.filter_hole_fill = true;
    c.filter_outlier_clamp = true;
    c.filter_atrous = false;
    return c;
}

// ==================== 水体（Water）====================
//
// 水体介质：水面 `y <= level_y` 的半空间里充满**均质**介质（逐通道 σa / σs + HG 相位）。
// 它**不是一层**，没有代表深度 —— 在合成趟里以「场的第二个来源」身份参与：
// 与 froxel 雾场的前缀 (τ, S) 直接相加（见 src/fog/fog_composite_renderer.h）。
//
// 为什么逐通道：水的 σ 跨通道差 20 倍以上（纯水 450nm ≈ 0.014 / 650nm ≈ 0.35 1/m）。
// 只有逐通道，才会有「红光先被吃掉、10 m 后只剩蓝」这种自然结果，而不是后期染色。
//
// 为什么是解析闭式（2026-11-15 Danis 定，别改成网格）：
//   均质 + 半空间 ⇒ 视线在水里那段长度对参数线性、太阳衰减对深度指数 ⇒ 两个指数合并成
//   一个能直接积出来的式子。没有需要摊销的 3D 场，所以不需要 froxel 的屏幕空间网格。
//   前提是「σ 沿视线为常数 + 定义域是平面」：一旦水体变体素/任意形状，这套闭式作废。
//
// 本版**不做**（写在前面，免得当成 bug，详见 known_issue §10）：
//   · CSM 阴影：太阳项按「全受照」积分（无 god ray / 无岛影）；
//   · 多次散射：单次散射 + 常量 ambient（会偏暗、对比偏高）；
//   · 折射：视线**不偏折**（只修路径长度，表观深度仍是几何深度）；
//   · 环境项按常量积分（不考虑 ambient 场自身随深度衰减）。
struct WaterMedium {
    // false（默认）= 彻底关闭：合成趟不跑、逐字节零回归。
    // 不用 σ=0 当作“关”：那会把“忘了设参数”当成合法行为（见接口设计原则）。
    bool enabled = false;

    // 吸收 / 散射系数（1/m，逐通道，均 >= 0）。物理参考（纯水 20°C）：
    //   σa ≈ (0.35, 0.054, 0.014)  对应 (650nm, 550nm, 450nm)
    //   σs ≈ 0.002 ~ 0.02（清澈）～ 1+（浑浊）
    Vec3f sigma_a = {0.0f, 0.0f, 0.0f};
    Vec3f sigma_s = {0.0f, 0.0f, 0.0f};

    // Henyey-Greenstein 各向异性 g ∈ [0, 0.95)；0 = 各向同性。水 ≈ 0.3~0.5（强前向散射）。
    float phase_g = 0.0f;
};

// ── 水面波浪（法线扰动 / 高度置换）──
//
// 纯高度场 Gerstner 谱（**无水平位移/choppy** —— 求交必须是单值高度图）：
//   h(p, t) = Σ A_i · sin(k_i·dot(dir_i, p.xz) − ω_i·t + φ_i)
//   水面世界高度 = level_y + h；法线 = normalize(−∂h/∂x, 1, −∂h/∂z)。
//   深水色散 ω = sqrt(g·k)（g = 9.81），所以「波长」决定传播速度，不另给周期。
//
// `enabled = false` 或 `num_waves = 0` ⇒ h ≡ 0 ⇒ 与旧的纯平面水皮**逐字节一致**。
struct WaterWave {
    // 传播方向（水平单位向量，xz 平面）。只取 xz，y 由调用方保证为 0。
    float dir_x = 1.0f;
    float dir_z = 0.0f;
    // 波长（米，> 0）。决定波数 k = 2π/λ 与色散速度。
    float wavelength_m = 10.0f;
    // 振幅（米，>= 0）。
    float amplitude_m = 0.1f;
    // 初相（弧度）。
    float phase_rad = 0.0f;
};

// 波浪谱 + 大尺度流向（flow map）配置。
// 与 src/water/water_wave_math.h（CPU 参考 + GLSL 同源）一一对应。
struct WaterWaves {
    // false（默认）= 不启用：零回归。
    bool enabled = false;

    // 波数上限（与 GLSL uniform 数组长度一致）。
    static constexpr int kMaxWaves = 8;

    // 实际使用的波数 [0, kMaxWaves]。0 视同关闭。
    int num_waves = 0;

    // 波表。只有前 num_waves 项有效。
    WaterWave waves[kMaxWaves];

    // true（默认）= 真位移（求交沿高度场）；false = **法线 only**（求交仍用平面，
    // 只把法线换成高度场的梯度）。后者物理上不一致，**只用于 debug 二分**：
    // 用来判断「噪点」是求交引起的还是法线/着色引起的。
    bool displacement = true;

    // debug：0 = 正常；1 = 把交点法线编码成颜色输出（N*0.5+0.5）。
    // 水皮 SSR 另有三档：20 = 覆盖率 A，21 = 命中辐亮度 L，22 = 反射方向仰角符号
    // （红 = 指到水面以下 / 绿 = 指到天上）。只用于定位，不属于产品配置。
    int debug = 0;

    // ── 大尺度流向（flow map）──
    // 一张 RG 纹理：uv = p.xz * flow_uv_scale，rg ∈ [0,1] 解码成 (rg−0.5)*2。
    // texture_id = 0 ⇒ 无 flow（各向同性谱）。
    uint32_t flow_texture_id = 0;      // TextureManager id；0 = 无 flow
    float flow_uv_scale = 1.0f / 200.0f;  // 世界米 → uv（默认一张纹理覆盖 200 m）
    float flow_strength = 1.0f;        // flow 向量整体增益（|flow| ≤ strength）
    // 波方向朝 flow 对齐的强度 [0,1]：0 = 不调方向，1 = 完全顺流。
    float flow_align = 0.5f;
    // flow 强度对振幅的增益：A *= (1 + flow_wind_gain·|flow|)。
    float flow_wind_gain = 1.0f;

    // 没有任何「按距离淡出」参数（2026-11-24 删除）：远处怎么变平由像素足迹的谱截断
    // 决定（λ/footprint 落到 3 px 以下就消失，方差转进 BRDF）。距离上的硬性压平既没有
    // 物理依据，也掩盖了「远场不该走求交」这个事实（见 docs/jpov_water_farfield_design.md）。

    // ── 大尺度相位扭曲（domain warp）──
    // 把整片波场按低频位移场 u(p) 平移：θ_i += k_i·dot(u, d_i)，u = Σ_j A_j·dir_j·sin(...)。
    // 为什么要它：h 是**平面波之和**，每条波峰都是无限长直线，4 个平面波的干涉必然是
    // 晶格（“周期性花纹”）。纯靠加波数只能把晶格变密，不能消掉。低频位移让波峰弯曲/
    // 分叉/长度不一，这是**唯一**在不引入 choppy 的前提下打破平面波特性的手段。
    // 仍然是解析、单值高度场：求交结构一行不用改，|h| ≤ ΣA 也不变。
    // warp_amplitude_m = 0 ⇒ 关（默认，逐字节旧行为）。
    float warp_amplitude_m = 0.0f;
    // 低频载波（最多 4 条）：波长（米，> 0）与方向（xz，单位向量）。
    // 4 条时波长取不可公比（37/64/112/197 m）⇒ 位移场本身接近噪声，不再是
    // 「一个大格子掰弯小格子」（2 条载波时仍会看出单一尺度的起伏）。
    static constexpr int kWarpCarriers = 4;
    float warp_wavelength_m[kWarpCarriers] = {37.0f, 64.0f, 112.0f, 197.0f};
    float warp_dir_x[kWarpCarriers] = {0.83f, -0.47f, 0.35f, -0.92f};
    float warp_dir_z[kWarpCarriers] = {0.56f, 0.88f, 0.94f, -0.39f};
    // 每条载波的初相（弧度）。不同场景给不同值即可错开图案。
    float warp_phase_rad[kWarpCarriers] = {0.9f, 2.7f, 4.4f, 1.6f};

    // ── 二阶 Stokes 谐波（深水，尖峰平谷）──
    // h_i += −½·k_i·A_i²·cos(2θ_i)。真实风浪的非线性最低阶修正：峰更尖、谷更平，
    // 且峰谷不再对称（线性叠加的偏度恒为 0）。解析、单值 ⇒ 求交结构不变；
    // 用已有 sinθ/cosθ 的双角恒等式求值 ⇒ **0 次额外三角函数**。
    // 代价：求交区间上界从 ΣA 变成 Σ(A + ½kA²)（陡度 0.07 时约 +3.5%）。
    bool stokes_second_order = false;

    // ── 细节短波（只进法线，不进几何）──
    // 与 `short_wave`（只进 MSS→粗糙度）正交：这里的波**真的改法线**，
    // 但**不参与高度/求交**（求交只走 waves[]，否则二分成本 ×N）。
    // 用途：近场 0.3~2 m 的 chop —— 照片里的“棱角/碎光”主要来自这一档。
    // 被像素足迹截断的部分照旧折进斜率方差（WaveFilteredVariance），不会丢能量。
    static constexpr int kMaxDetailWaves = 64;
    int num_detail_waves = 0;
    WaterWave detail_waves[kMaxDetailWaves];

    // ── 短波（毛细波/短重力波）────────────────────────────────────────
    // 它们在任意可见距离上都被像素吞掉 ⇒ **不进几何**（不改 displacement / 法线 / 求交），
    // 只贡献斜率方差。配置 = 2D 风向 + 风速（MSS 由 Cox–Munk 实测关系给出）。
    // 本 PR 只有它参与产品逻辑：MSS → 反射率/透射率重分配（F_eff）。
    struct ShortWave {
        float dir_x = 1.0f;          // 风向（xz，单位）；0,0 ⇒ 退回各向同性
        float dir_z = 0.0f;
        float wind_speed_ms = 0.0f;  // 10 m 高处风速（m/s）；0 = 不加短波
    };
    ShortWave short_wave;

    // ── 水皮实现版本（V1 / V2）──────────────────────────────────────────────
    // 见 docs/jpov_water_skin_v2_design.md。两个版本是**两份独立的 pass**（各自的
    // renderer / program / WBO），这里只决定 Renderer 走哪一份：
    //   · false（默认）= V1：按像素足迹截断谱（3~8 px smoothstep）+ 屏幕导数补偿；
    //   · true        = V2：表内 72 条波**全部采样、不截断**，每像素 S 个法线各自着色后平均。
    // ⚠️ 为什么放在 WaterWaves 而不是 WaterCommand：天球折射（Snell 窗）与水皮必须用
    //    **同一口径的谱**，否则窗缘会漏色（见 src/water/water_wave_uniforms.h 顶部）。
    //    放在谱配置里 ⇒ 两个消费者自动同源，不需要各自再传一份。
    bool v2 = false;

    // V2 每像素的法线采样数，∈ [1, 16]（默认 4）。只有 v2 = true 时被消费。
    // 1 = 只取中心法线（退化成「不采样」，但仍无谱截断）；越大越接近面积分，代价线性。
    // 非 [1, 16] 由 Renderer CHECK 拦住（不静默夹取：S=0 会画出全黑，S=32 会让帧卡死）。
    int v2_sample_count = 4;

    // ① 谱截断乘数（**主波 / 细节波分开**，Danis 2026-11-26）：把阈值对
    //    (kWaveLodPxMin, kWaveLodPxMax) = (3, 8) px 同时乘 T。
    //      T = 0  ⇒ 这一族不截断
    //      T = 1  ⇒ 与 V1 **同一条线**（乘 1.0 是 IEEE 精确的 ⇒ V1/天球逐字节不变）
    //      T = 2  ⇒ 6~16 px（更早截断）
    //    为什么分两个：主波还管几何/剪影（求交、层深），细节波只进法线 ——
    //    噪点到底来自哪一族要能单独归因，一个旋钮一起动就分不清。
    //    ⚠️ V2 截断后**不做 V1 那套补偿**（var_p / env_lod / 导数项都退休了）⇒
    //        T > 0 时远场能量会变，这是预期的缺口：这两个是验收旋钮，不是产品外观。
    //    ⚠️ 天球折射（Snell 窗缘）必须同口径 —— 由 water::ResolveWaveTruncation() 统一给。
    // 默认值 = **2026-11-26 验收通过的样貌**：主波不截断、细节波按 V1 那条 3~8 px 线截断。
    // （结论来自实测：噪点元凶是细节波；主波截断反而把远处的"骨架"拿掉。）
    float v2_truncate_px_main = 0.0f;
    float v2_truncate_px_detail = 1.0f;

    // ② 亚像素补偿的三条通道（known_issue §10.16 的 M1/M2/M3），各自一个开关便于比对。
    //    三条通道补偿的都是「**没解析的斜率**」：近场只有 MSS 属于这一档（≲10 m），
    //    10 m 之外细节波逐段掉进"未解析"，700 m 只剩主波 + MSS。
    //    · `v2_m1`  lobe 拉宽：`a2 = min(盘角² + 2σ², 0.25)`。σ² 与 F_eff/env_lod 同一份
    //               （MSS + 被截断的表内波）。**必须与 M2 一起开**，否则能量不守恒。
    //    · `v2_m2`  多散射能量对账：`spec *= 1 + F̄·(1−E_ss)/E_ss`（Turquin 2019 形式；
    //               `E_ss` 用 Karis 的解析 DFG 拟合，TODO 换 32×32 Kulla–Conty LUT）。
    //    · `v2_m3`  glints：各向异性 lobe（主轴 = 风向，比例取 MSS 的 2.7:1）
    //               + 静态颗粒调制（近似 Yan 2017；不是完整 position-free glints）。
    //    ⚠️ F_eff（⇒ α / 透射率）**没有开关**：那是菲涅尔的物理口径，关掉就不是水了。
    bool v2_env_lod = true;
    bool v2_m1 = true;
    bool v2_m2 = true;
    bool v2_m3 = false;
};

// 水体命令：介质（体积）+ 界面层（水皮）共用这一份配置。
//
// 存在 ≠ 有水：`cmds.water` 有值 = **这个世界有水这份配置**；
//   `skin`（默认 true）= **要画界面层**；`medium.enabled` = **要算体积**。
// 两者可以单独成立（只画界面 / 只算体积 / 都不画），前置条件各不相同。
//
// Pre-conditions（不满足时 Renderer 直接 CHECK，不静默降级）：
//   · `tone_mapping = true`：水皮要 HDR + MRT#1 场景深度；
//   · 要有 `cmds.sky`：水下的 Snell 窗内容由天空 pass 的折射天球提供；
//   · 相机在水面**以上**时还要有 `cmds.env_specular` 且 `sky_scale > 0`：
//     水面唯一的反射源是天光探针（探针不含日月盘，太阳另走解析项）；
//   · 相机在水面**以下**时必须 `medium.enabled`：否则 S_P(∞)=0，环外 α=1 会盖成黑环；
//   · `ior >= 1`（水不得比空气疏：ior<1 会让折射无解 ⇒ 介质增益出现 0·inf = NaN）；
//   · `medium.enabled` 时 σa/σs 不能全为 0（要关请用 enabled=false）。
struct WaterCommand {
    // 水面世界高度（米，y-up）。相机高于它 = 从上看；低于它 = 从下看。
    // 没有「平面尺寸」这个参数：视线越接近水平，交点距离 → ∞，几何上必须解析求交。
    float level_y = 0.0f;

    // 界面层（水皮 WBO）是否要画。false ⇒ 不产生那一层（反射/透射/水面高光全没有），
    // 水体介质仍可单独生效。默认 true（旧行为逐字节不变）。
    // 用途：把「水皮 / 介质 / 天球」拆开看对齐（地平线归谁、Snell 窗归谁）。
    bool skin = true;

    // 水的折射率。用于菲涅尔、全内反射临界角、太阳折射方向、界面增益。
    // 物理值：1.333（20°C 纯水）。取值必须 >= 1（1.0 = 无界面/调试值：不折弯、不反射）。
    float ior = 1.333f;

    // ── 每帧时钟与水体厚度（2026-11-20 从 WaterWaves 迁出）──
    // 唯一的水面时间：水皮 / 天球折射 / （将来的）泡沫与粒子都用它。
    // **不放在 WaterWaves 里**：谱是静态配置，时间是帧状态。混在一起就没法缓存配置，
    // 也没法让"冻结 / 回放 / 慢动作"变成调用方的一次参数替换。
    // 用 double：**应用侧**的时间累加/回放不丢精度（几千秒后 float 的累加步长已经接近
    // 一个帧间隔）。但注意 GLSL 的 uniform 是 float：上传时会被截断，所以真正可见的
    // 相位误差上限由 float 决定（3600 s 时 ulp ≈ 0.24 ms、10^5 s 时 ≈ 8 ms ⇒ 相位 ~0.02 rad）。
    // 要在"连续跑几天"的场景里彻底避开，调用方应自己减一个 session 起点（epoch），
    // 别指望这里给 double 就能一路精确到微秒。
    double time_s = 0.0;

    // 平底深度（米，> 0）。只影响深水色散 ω = √(g·k·tanh(k·d))（浅水变慢、变短）。
    // 介质积分仍是 level_y 以下的半空间（known_issue §10.12）；海底几何属于场景。
    float depth_m = 300.0f;

    // 水体介质（吸收/散射）。enabled = true 时合成趟会把介质积分进画面。
    WaterMedium medium;

    // ── 水下照明衰减（2026-11-26，照明侧）──
    //
    // 只对**水面以下的片元**生效（d = level_y − p.y > 0），用 `medium` 的 σ 逐通道衰减：
    //   直射：E(λ) = E_air(λ)·(1−R)·exp(−σt(λ)·d/cosθw)
    //   环境：L(λ) = L_air(λ)·0.94·exp(−K_d(λ)·d)，K_d = σa + (1−g)·σs
    // 不动光的方向（无折射/无图像位移）、不采 CSM、不做波面透射率 —— 「能量的基本盘」。
    //
    // 两个开关独立（Danis 2026-11-26：ambient / 平行光各自是否开启）。
    // 默认 false = 零回归；σ 来自 `medium`（与 `medium.enabled` 无关：可以只衰减照明、
    // 不画水体体积的 A/B）。两个都为 true 而 σ 全 0 时 Renderer 会 CHECK（那是参数漏填）。
    bool attenuate_ambient = false;
    bool attenuate_sun = false;

    // 水面波浪（法线扰动/高度置换）。enabled = false ⇒ 纯平面（零回归）。
    // ⚠️ 波浪只改**界面几何**（水皮求交与法线）；水体介质仍按 level_y 的半空间积分
    //    （波浪化介质见 known_issue §11.5，另 PR）。
    WaterWaves waves;

    // ── 水皮自己的 SSR 装置参数（2026-11-27）──
    // **与 `cmds.ssr` 完全独立**（两个实例，各自一套滑条），默认**开**（DefaultWaterSsrConfig）。
    // 语义：水面的镜面项 = A·SSR 辐亮度 + (1−A)·天光探针。A 是装置的覆盖率
    // （命中覆盖率 + 掠射/预算/贴边淡出 + 升采样软权）⇒ 兜底是逐像素连续的，没有接缝。
    //   · 只在 `waves.v2 == true` 且相机高于 level_y 时生效（其余组合走纯探针，零回归）；
    //   · enabled = false ⇒ 水皮 query pass 与整条链路一次都不跑（零开销、逐字节等于旧行为）；
    //   · 反射源只含**不透明 3D**（颜色/深度/法线），不含条带/粒子/水皮自己。
    SsrConfig ssr = DefaultWaterSsrConfig();

    // ── query 法线的谱截断（2026-11-27，只影响 SSR 的 Query，不影响水皮着色）──
    // 复用波浪谱**已有**的截断机制（`ResolveWaveTruncation` / `uWaveTruncatePx*`）：
    // 波长 < 3·T 个**像素**的波不进 query 法线（T=0 = 不截断 = 逐字用中心法线）。
    //
    // 为什么有这条：着色趟每个像素有 S 个法线样本、而且探针是连续的（env LOD 按方差糊），
    // 亚像素波在那里只是**能量**；而 SSR 只有**一条**射线 —— 亚像素波让这条射线逐像素乱跳，
    // 倒影目标（船/岸）被切成"命中 / 落空"交替的噪点。
    //
    // **只做截断，不做补偿**（2026-11-30 Danis 定案）：被截掉的未解析细节波**就这样丢掉** ——
    // 不做图像域位移/展宽（会把船倒影搬到船上方、把亮命中抹到水体上，且与几何脱钩），
    // 也不再设"未解析斜率 → 粗糙度"的专用补偿通道。倒影的位置只由解析出来的法线决定，
    // 干净链路 = 谱截断 + SSR 融合。
    //
    // ═══════════ 水皮一共 **4 根**谱截断旋钮，这里 2 根，别和另外 2 根混 ═══════════
    //
    // 全都是"波长 < 3·T ~ 8·T 个**像素**的波按 smoothstep 消失"的同一机制（T = 乘数）：
    //   T = 0 ⇒ 该族完全不截断（靠面积分/采样自理）；T = 1 ⇒ 3~8 px 线（V1 的老口径）；
    //   T = 2 ⇒ 6~16 px（更早截断）；T 越大越早截。
    //
    // ① **着色口径** = `WaterWaves::v2_truncate_px_main/detail`（默认 **0 / 1**）
    //    作用于**着色趟的法线**（S 个样本各自求法线），决定亚像素波的能量进不进
    //    F / α / lobe 宽度 / 探针 LOD。**天球折射（Snell 窗缘）必须与它同口径**，
    //    所以那两根住在 WaterWaves 里（天球也读同一份），不在 WaterCommand 里。
    //    ⚠️ 这两根单独动 ⇒ 水面几何与天球窗口会错位（漏色），除非两处一起改。
    //
    // ② **SSR query 口径** = 本结构这两根（默认 **1 / 1**）
    //    作用于 **SSR query 趟的法线**（装置 marched 的那**一条**射线）。SSR 没有 S 个
    //    样本可平均 ⇒ 亚像素波只会让那条射线逐像素乱跳，把倒影切成"命中/落空"的噪点，
    //    所以这里截得比着色侧狠。被截掉的**主波**坡度由 `ssr_streak`（横向拉丝）补回
    //    横向位移；细节波不补（像素间不相关，补了只会撕碎倒影）。
    //
    // 两组**完全独立**（不联动）：产品推荐 着色 0/1 + SSR 1/1；调试时分开拖才能归因
    // "倒影的抖动/变平是 query 截断造成的，还是着色截断造成的"。
    float ssr_normal_truncate_main_px = 1.0f;
    float ssr_normal_truncate_detail_px = 1.0f;

    // 把 query 法线魔改到"反射方向 ≥ sin 1°"（默认开）。
    // 理由：掠射水面上约 10%~20% 的波面法线会让反射线指到水面以下，而屏幕空间里
    // 没有"别处的水"的数据（源只有不透明几何）⇒ 那些像素只能撞到海底或落空。
    // 着色趟的 env 路径用 `ClampReflectionAboveHorizon` 把方向抬到 +1°，这里同口径：
    // 只钳方向、再反解出能产生它的法线（N ∝ R − rd），反射方向的 y 分量于是半正定。
    bool ssr_clamp_normal_above_horizon = true;

    // ── 横向拉丝修补（2026-11-30）：把被谱截断丢掉的未解析坡度补回**横向**的倒影位移 ──
    //
    // 做法：query 法线被截断后，"真法线 − 截断法线"的残差是一条**射线方向的变化**；
    // 只取它在 û = normalize(Y × V_h)（水平面内、垂直视线）上的分量，折算成 SSR 采样
    // UV 的像素位移 d = f_px·(ΔR·û)/(R·F̂)，着色趟沿 û 的**图像方向**（含相机 roll）挪。
    //
    // 为什么只留切向：径向分量 −2(V_h·δ) 让反射射线**上下摆**（2Δα，与仰角无关）——
    // 图像域挪采样点会把船那格的事实搬到没打到的像素上（幽灵倒影），2026-11-28 已否决；
    // 切向分量 ∝ sin(仰角)，掠射自然收敛，且挪动只沿屏幕横向发生（不跨几何边界）。
    //
    // **只补主波**（Danis 2026-11-30 实测定案）：细节波（0.3~2 m）在足迹内的相位变化远超
    // 一个像素 ⇒ 它的残差在相邻像素间不相关，拿来挪采样位置只会让倒影「沿横向撕成麻点」；
    // 主波的残差是相干的，挪出来是连续的弯曲/拉丝。细节波不参与这条链路，不是漏写。
    //
    // false（默认）= 不位移 ⇒ 逐字节等于「只截断、不补偿」的旧行为（gold 零回归）。
    bool ssr_streak = false;
};

// 色彩分级（ASC-CDL 风格，per-channel）。作用于 tone map **之前**的 HDR 值。
// 这是“光影塑造”环节（scene-referred）：
//   out = pow(max(v * slope + offset, 0), power)
//   slope（=Gain，亮部斜率）、offset（=Lift，暗部偏移）、power（=Gamma，幂指数）
// 三个分量分别作用于 R/G/B，实现分通道调色（split-tone：暗部偏青/亮部偏橙）。
// 默认全 1/0/1 + enabled=false：恒等，零回归。
struct ColorGrade {
    // 亮部斜率（Gain）。>1 提亮亮部，<1 压暗亮部。默认 1（无增益）。
    Vec3f slope  = {1.0f, 1.0f, 1.0f};

    // 暗部偏移（Lift）。>0 抬升暗部（褪色感），<0 压死暗部。默认 0。
    Vec3f offset = {0.0f, 0.0f, 0.0f};

    // 中间调幂指数（Gamma）。
    //   power=1：恒等；>1 压暗中间调（提对比）；<1 提亮中间调（降对比）。
    // 默认 1（无指数调整）。
    Vec3f power = {1.0f, 1.0f, 1.0f};

    // 是否启用分级。false（默认）时整体恒等，零回归；true 时应用以上参数。
    bool enabled = false;
};

// 辉光（Bloom）后处理参数——HDR 高亮部分提取→模糊→加回原图的机制。
//
// 背景与插入链路（见 src/renderer.cc Render()）：
//   3D 内容先渲进 HDR FBO（RGBA16F 单采样，可存 >1.0 亮度）→
//   [本 pass：bloom] → 统一 tone map pass。
//   bloom 在 tone map **之前**工作：从 HDR 里把超过 threshold 的高亮区域
//   抠出来，用多级半分辨率降采样 + 上采样叠加成一张"辉光图"，再按
//   intensity 加回 HDR 原图，之后才进 ACES tone map。这样高亮的"光晕"
//   才不会被 tone map 错误压缩丢失。
//
// 算法：仿 UE/Karis 标准流程——
//   1) 阈值提取（prefilter）：bright = max(hdr - threshold, 0)，只保留超阈部分。
//   2) 多级降采样（downsample）：每级分辨率减半（1/2, 1/4, 1/8, ...），
//      相邻级间既是缩小又自带一次模糊；从 level=1 取到 levels 级。
//   3) 上采样叠加（upsample accumulate）：从最小一级逐级放大回全分辨率，
//      每级和下一大的那一级做加法累加，得到多尺度辉光图。
//   4) 加回：hdr += bloom * intensity，再进 tone map。
//
// 这是一个确定性后处理（同输入必同输出），不像 PBR 光照那样有 llvmpipe
// 三稳态漂移，因此可以做逐像素 gold 验证。
struct BloomConfig {
    // 是否启用辉光。false（默认）时整个 pass 跳过，零开销、零回归。
    bool enabled = false;

    // 整体强度（线性缩放辉光颜色）。0 = 无辉光（等同关闭）；
    // 0.5~1.0 常见；>1 过曝。
    float intensity = 0.6f;

    // 亮度门槛（作用于 tone map 前的 HDR 线性值）。
    //   hdr 的亮度 luminance <= threshold 的区域不参与辉光；
    //   只有亮度 > threshold 的高亮部分被提取、模糊、加回。
    //   默认 1.0（HDR 线性亮度 >1 即视为高亮，晴天基准：太阳盘 1e3、
    //   直射光 3.0 都远超此值，普通漫反射面 <1 不辉）。
    float threshold = 1.0f;

    // 降采样级数（从 1/2 开始连续减半：level1=1/2, level2=1/4, ...）。
    // 每多一级，辉光的"光晕半径"约翻倍、效果更柔和。
    //   2~3 级：紧凑小幅辉光（适合黄金测试快速验证）。
    //   5~6 级：UE 风格的很宽光晕（性能更贵）。
    // 默认 3：给 sun_path 让太阳盘周围有一圈看得清的柔和光晕。
    int levels = 3;
};

// SMAA（Enhanced Subpixel Morphological Antialiasing，Jimenez 2011）后处理抗锯齿参数。
//
// ── 在后处理链中的位置（用户视角）──
// 它是**整个 3D 后处理链的最后一站**：tone map 把 HDR 压到 LDR 之后运行，
// 输出即为送屏的最终 LDR 图像。链路：
//
//   3D 不透明 pass（MRT：颜色 + 场景深度）
//     → 雾 → highlight → bloom → tone map(ACES + sRGB)
//     → 【本 pass：SMAA 1x】→ 2D/UI
//
//  · 在**输出（viewport）分辨率**下工作，而不是 3D FBO 分辨率：SMAA 是逐像素的边缘
//    导向 AA，必须在最终像素栅格上做；而 3D FBO 尺寸与屏幕尺寸可以不同（那一步重采样
//    正是分辨率改变的地方），在 3D FBO 分辨率下做 AA 再重采样会错位、收益打折。
//  · 输入是 gamma 空间（sRGB 编码后）的 LDR 颜色 —— 这正是 luma 边检测所需。
//  · 前置条件：**cmds.tone_mapping 必须为 true**（旧 LDR 直通路径无 HDR/tone map，
//    不跑 SMAA；Renderer 会 CHECK 报错而非静默失效）。
//
// 未启用（默认）时零开销、零回归。
struct SmaaConfig {
    // 是否启用。false（默认）时整个 pass 跳过，tone map 照旧直写主 FBO。
    bool enabled = false;

    // 边缘检测灵敏度（luma 阈值）。越小越敏感、检测到的边越多（也更贵）。
    // 范围建议 [0.05, 0.5]；0.1 是参考默认（能抓到大多数可见边），
    // 0.05 是「宁可多抓」的激进值。
    float threshold = 0.1f;
};

// ==================== 离群点（坏点）修复 ====================
//
// 定位：**与 SMAA 同一张桌子**（tone map 之后、输出分辨率、2D 之前的后处理链），
// 但排在 SMAA **之前**：先修坏点，再抗锯齿。反过来的话 AA 会先把单点坏点摊成
// 一小片半透明灰斑，9 邻域判据直接失效。见 docs/jpov_outlier_lut_design.md。
//
// 判据（逐像素，3×3 = 8 邻域 + 中心）：
//   · 在 **luma**（tone map 后的 sRGB 编码值）上算 9 元中值与 MAD；
//   · 阈值 tol = max(mad_k·1.4826·MAD, luma_floor)；
//   · 9 个 tap「是否偏离 tol」压成 9 bit 索引 → 查 512 项表得到修复强度 α；
//   · 只在**中心本身离群**时才动手，修复值只取「未被标记的邻居」的加权均值。
// 策略全部在表里（src/outlier_lut/outlier_lut_table.h），GPU 只做索引。
//
// 前置条件：**cmds.tone_mapping 必须为 true**（同 SMAA，LDR 路径不跑）。
// 未启用（默认）时零开销、零回归。
struct OutlierLutConfig {
    // 是否启用。false（默认）时整个 pass 跳过，下游链路字节不变。
    bool enabled = false;

    // MAD 倍数（阈值灵敏度）。越小越激进、修的像素越多。
    // 范围建议 [1.0, 8.0]；3.0 是稳健统计的常用档（≈3σ）。必须 > 0。
    float mad_k = 3.0f;

    // tol 的**绝对下限**（LDR luma 单位，0..1）。
    // 为什么必须给下限：平坦区 + 单个坏点时 MAD 可能为 0 ⇒ tol=0 ⇒ 任何微小
    // 差异（含 8-bit 量化/抖动）都被判离群。0.04 ≈ 10/255：实测 0.02 时每次渲染会有
    // 十几个「本来就正常」的像素被 ±4/255 的量化差异误触发；0.04 时归零，而真正的
    // 星火（≥0.2 luma）照样抓得到。
    float luma_floor = 0.04f;

    // 全局修复强度 [0,1]，与表里的 α 相乘。用于交互式看"修到什么程度合适"。
    float strength = 1.0f;
};

// ==================== 植被风（程序化顶点风）====================
//
// 无状态程序化风：位移在**顶点着色器**里算（非物理解算、非 CPU 模拟）。见
// docs/jpov_vegetation_wind_design.md。
//
// ── 范围（重要）──
//   接两条路径：**object3d**（DrawObject3D / DrawGltfObject）与**静态实例**
//   （DrawInstancedObject，逐实例风参数见 InstanceState：风向 / 相位 / 摆幅 / 频率 /
//   阵风相位 / 吹倒比例）。
//   **蒙皮路径本版不动**。
//   只有带风数据的 mesh（`MeshData.flags` 含 `kWind`）会被位移；以 **mesh 的关节表是否非空**
//   为闸（`uWindJointCount>0`）—— 无表 mesh（如地面）完全不受影响。
//
// ── 数据（三处，各管一段）──
//   · **逐顶点 loc6 = vec2(joint_id, phase)**（mesh 带 kWind 时；由 TEXCOORD_1 读入）：
//       joint_id = 该顶点所属**唯一**关节在关节表中的下标（烘焙期按拓扑定，不靠空间推断）；
//       phase = 逐顶点连续相位场 [0,1)（湍流用）。
//       路径长 L（吹倒权重）由 VS 沿关节链现算，不占顶点属性。
//   · **关节表**（每 mesh 一张 RGBA32F 2N×1 纹理，texelFetch）：每关节 7 float ——
//       texel(2j)=(pivot.xyz, parent)、texel(2j+1)=(level, phase, soft, 0)。
//   · **风场参数**（下列字段）：时间/振幅/频率/风向/湍流/阵风。
//       **每个命令自带一份**（Object3DCommand 逐物体、InstancedObjectCommand 逐批）——
//       不同树/不同物体可以吹不同的风；不存在「全场景一份风」的全局命令。
//   · **逐实例风参数**（仅实例路径；`InstanceState`）：风向 / 相位 / 摆幅倍数 /
//       频率倍数 / 阵风相位 / 吹倒比例。同 mesh 的 N 份实例靠它区分（否则整片林子锁相）。
//
// ── 位移公式（枢轴链 + 链外平动湍流）──
//   由顶点的 joint_id 沿 parent 链向根递推（每段刚体、保长、接头焊死；单关节，无混合）：
//     q_j = q_parent + R(A_parent)·(pivot_j − pivot_parent)     // 位置：完整继承
//     A_j = θ_j + (1 − soft_j)·A_parent                         // 朝向：按 (1−soft) 打折
//     p'  = q_own + R(A_own)·(p − pivot_own)
//     θ_j = uWindAmplitude·kWindPivotGain·(0.15·level)·sin(2π·f0(1+1.6·level)·(t+phase_j))
//   另有链外**平动湍流**（逐顶点，相位取 loc6.y；幅度 ∝ 关节 soft·(0.5+0.5·level)）。
//   ⚠️ 只有这一种算法：没有 mode 开关、没有平移式退化。无关节表的 mesh 不吹风。
//
// 确定性：time 必须由**帧号**推（frame_count / fps），不可用 wall-clock，否则 gold 不稳。
// 未设置（nullopt）→ 不施加任何位移，零开销、零回归。
struct WindCommand {
    float time = 0.0f;         // 全局时间（秒）。确定性：由帧号推。
    float amplitude = 1.0f;    // 枢轴风振幅（转角尺度）
    float frequency = 1.0f;    // 基频（Hz）
    // 风向：**单位向量**（世界空间）。只管方向；风强度由 amplitude 表达。
    //   方向可以带 Y 分量（仰角），但本版引擎里仰角**只影响链外湍流的方向**：
    //     · 枢轴摆动：axis = normalize(up × dir)，归一化后倾角与倒向都与仰角无关
    //       （倒向恒 = 水平分量的方向）；
    //     · 吹倒：方向显式取水平分量（`vec3(dir.x, 0, dir.z)`），仰角不参与。
    //   即「仰角 30°」与「仰角 0°」的差别只体现在湍流抖动方向上，不是升力。
    //   （曾经注释写成「带仰角的风向只影响摇摆轴」，那是错的 —— 归一化把仰角吃掉了。）
    //   ⚠️ 实例路径上本字段是**逐实例风向的默认值**（InstanceState::wind_direction）。
    Vec3f direction = {1.0f, 0.0f, 0.0f};
    // ---- 链外「平动湍流」（逐顶点）：独立参数 ----
    float turb_amplitude = 0.0f;   // 平动湍流幅度（模型单位；0 = 关闭）
    float turb_frequency = 2.5f;   // 平动湍流频率（Hz）
    // 阵风包络（偶发性）：g = mix(1, pow(max(0,0.5+0.5·sin), kTurbGustP), strength)
    float gust_frequency = 0.6f;   // 阵风频率（Hz）
    float gust_strength  = 0.7f;   // 阵风强度 [0,1]；0 = 关掉起伏
    // ---- 吹歪（blow-away，曲线位移）----
    // 位移 = blow_ratio × L × (L / blow_ref_length)^(exponent−1)，沿**水平风向**。
    //   L = 该顶点到根的父链总长度（VS 沿关节表父链现算，不占顶点属性）。
    //   与枢轴风/湍流**独立叠加**：枢轴风保长、吹歪是纯平移（像整株被风压弯）。
    //   blow_ratio 的量纲随指数变（1/m^(n−1)），只是观感参数，不是物理量。
    //   0 = 关闭（默认），非零时才有 uniform 上传开销。
    float blow_ratio = 0.0f;
    float blow_ref_length = 1.0f;   // 参考高度 H（米）：通常给树高

    // ---- 实例路径的「吹倒」位移指数（per-command）----
    //   位移 = InstanceState::blow_away_ratio × L^n，L = 顶点到 root 的父链总长度。
    //   n=1 线性（越靠梢位移越大）；n=2 二次（梢部加速倒，更接近"整株被压弯"的手感）。
    //   ⚠️ n≠1 时 ratio 的量纲随 n 变（1/m^(n-1)），只是观感参数，不是物理量。
    float blow_away_exponent = 2.0f;
};


// 全局阴影配置（级联阴影贴图 CSM）——"太阳怎么投影子"的工程参数。
//
// 与 DirectionalLight（光学参数：方向/颜色/强度，每帧在
// RenderCommandList::sun 里设）分开：阴影的切分/分辨率/淡出是场景级调参，
// 生命周期内不变，挂在 JPOV::Config::shadow 上，避免每帧重建 FBO。
//
// 段切分：
//   共 cascade_count 段。cascade_ranges[k] 是第 k 段的 far 距离，
//   第 0 段覆盖 [near(=相机near), ranges[0]]，第 k 段覆盖 [ranges[k-1], ranges[k]]。
//   cascade_ranges 必须严格递增，最后一段的 far 即总阴影距离。
//   每段有独立的 shadow map 分辨率 cascade_sizes[k]（可不同：近段大、远段小）。
//
// 淡出：
//   fade_start/fade_end 定义距相机距离区间，在此区间内影子强度线性衰减到 0
//   （fade_end 之后无影子）。淡出的是"影子强度"，独立于太阳光 intensity。
//
// ShadowConfig::Default() 提供一份面向开放世界场景的通用配置（默认 5 段）。
// 小场景用默认值即可：近段覆盖全场景，效果等价单张 shadow map。
//
// Pre-condition: 由 JPOV::Init() → Renderer::Init 时校验（ValidateShadowConfig），
// 非法参数 JPOV_LOG_FATAL() crash。
struct ShadowConfig {
    static constexpr int kMaxCascades = 5;   // shader uniform 数组长度上限

    // 默认成员值 = 开放世界通用配置（等同 Default()）。因此
    // `ShadowConfig shadow;` / `ShadowConfig{}` 即为合法可用状态，
    // 无需用户显式调 Default()。未用到的数组位（i >= cascade_count）填 0。
    int   cascade_count = 5;                            // 级联段数 [1, kMaxCascades]
    // 距离带：前 3 级带宽 2× 增长、后 2 级 3× 增长（带宽 8,16,32,96,288），
    // 第 n 级远端 = 带宽累加。最终覆盖 0~440m。倍率只改覆盖/纹素，**不改 draw 趟数**；
    // 要更远就加大后段倍率，而不是加级（加级要动 kMaxCascades/纹理单元/shader 展开）。
    float cascade_ranges[kMaxCascades] = {8.0f, 24.0f, 56.0f, 152.0f, 440.0f};
    // 每级联 shadow map 分辨率。按「屏幕空间纹素尺寸尽量一致」标定：
    //   单纹素屏幕 px ≈ (2·级联盒半径 / 尺寸) / 该带中心距离 × (H / (2·tan(fov/2)))
    // 而盒半径 r ≈ 1.178·far（包围球由远平面那圈定，见 renderer.cc DrawShadowPass），
    // 故 size_c ∝ far_c / 中心距离。下面这组使 5 级屏幕纹素都落在 ~1.9 px（1.86–1.91）；
    // 总纹素数 7.52M ≈ 120 MB（RGBA32F）。**改 cascade_ranges 请按同一关系重标 sizes**。
    // ⚠️ sizes 同时决定自动深度偏置：texelW = 2r/size，改这里偏置会自动跟随（见 cascade_bias）。
    int   cascade_sizes[kMaxCascades]  = {1536, 1152, 1088, 1152, 1152};
    // 级联间混合带宽度（占该级联跨度的比例，取值 (0, 0.5]）。相邻两级在边界附近
    // ±fraction·span 内平滑升降权重、做归一化加权平均；重叠带宽 ≈ 2·min(相邻两级的 b)。
    // 越大过渡越顺，代价是：①“两级不同分辨率的叠影”区越宽；②主 pass 里多采一张
    // shadow map 的像素比例上升（仅采样端，几何/draw 不变）。0 会退化成硬切（非法）。
    float cascade_blend_fraction = 0.30f;
    // 淡出：末段 ~1/3 起线性淡到 0（与原 120→180 同口径，与总距离同比）。
    float fade_start = 293.0f;                // 阴影淡出起点（距相机）
    float fade_end   = 440.0f;                // 阴影淡出终点（此距离后无阴影）

    // ⚠️ 以下 cascade_bias 是**可选的 override**（手工覆盖），默认**不启用**。
    //
    // 【默认：自动几何推导，无需任何配置】（override_cascade_bias=false）
    //   shader 里逐级联算：
    //       bias_c = max(minBias, kBiasK · texelW_c · tanθ)
    //     其中
    //       texelW_c  = 该级联正交盒单边跨度 / cascade_sizes[c]（米）
    //                   —— 单个 shadow 纹素在世界空间的覆盖边长（shader 取 uShadowTexelWorld[c]）。
    //                   正交盒现由「视锥切片包围球（含 ~1 纹素防夹边余量）」定，
    //                   故 texelW_c = 2·盒半径 / cascade_sizes[c]（各向同性；不再取 max(x,y)）。
    //                   注：盒比原光空间 AABB 略大（典型 ~1.15×）⇒ texelW 随之略增
    //                   ⇒ 自动偏置随之略增（更不易 acne、略多 peter-pan），属预期。
    //       kBiasK   = kBiasSafety(1.5) × kPcfRadiusT —— 与 PCF 核半径联动；
    //       tanθ     = sqrt(1-(N·Ld)²)/max(N·Ld,1e-3)，
    //                  Ld = 深度轴方向（= 阴影 pass 实际用的光传播方向的反向；
    //                  shader 从 uShadowDepthVP 的 z 行直接取，保证与深度比较同源）。
    //                  ⚠️ 不能用 uSunDir 算：阴影 pass 在光方向近平行世界 up 时会偏置
    //                  方向以避开 lookAt 退化，此时深度轴与 uSunDir 不同 —— 平坦地面
    //                  在深度轴上仍有真实梯度（2026-09-17 实测：用 uSunDir 会得 tanθ=0，
    //                  自动偏置塌回 minBias，acne 依旧）。
    //       minBias  = 0.01（米，全局兜底）。
    //   推导：平坦接收面在一个纹素足迹内的光轴深度偏离 = texelWorld · tanθ
    //         （足迹被拉长为 t/cosθ，深度梯度为 sinθ，二者相乘 = t·tanθ）；
    //         PCF 会采样到核半径个纹素外，故再乘核半径（kBiasK 已含）。
    //   好处：cascade_sizes 或正交盒 fit 一改，偏置自动跟随，不会出现
    //         “改了纹素尺寸却忘了改偏置配置”导致的地面自阴影 acne
    //         （2026-09-17 实测教训：暗带从 C2 起，正是 texelWorld·tanθ 越过 minBias 之处）。
    //
    // 【override：手工指定等效纹素边长】（override_cascade_bias=true）
    //   公式不变，只把 texelW_c 换成手工值 cascade_bias[c]（米，等效单纹素世界边长）：
    //       bias_c = max(minBias, kBiasK · cascade_bias[c] · tanθ)
    //   仅在需要偏离几何推导（例如自定义阴影强度）时才用。
    //   ⚠️ 下面这组默认值是**按旧的光空间 AABB 纹素边长**标定的；正交盒改成「切片包围球」
    //      后实际的 uShadowTexelWorld 约为其 1.15×。override 默认关，若要开启请按当前
    //      uShadowTexelWorld 重标，否则偏置会偏小。
    bool  override_cascade_bias = false;
    float cascade_bias[kMaxCascades] = {0.005f, 0.033f, 0.073f, 0.260f, 0.406f};

    // 默认配置：5 级联、近处高分辨率远处低分辨率、指数分布（近密远疏）、自然淡出。
    // 级联边界用指数公式 边界(i) = 总距离×(i/N)²（UE 常用）：
    //   7.2 / 28.8 / 64.8 / 115.2 / 180.0 米。第一级较细（0~7.2m），
    // 覆盖玩家近处的精细阴影；总阴影距离 180m，超出后淡出。
    static ShadowConfig Default() { return ShadowConfig{}; }
};

// 阴影 PCF 采样核（**采样端**选择，每帧可切；不改变 shadow map 几何/FBO/级联切分）。
// 与 ShadowConfig 分工：ShadowConfig 决定「阴影贴图怎么生成」（级联/分辨率/偏置，
// 生命周期不变）；本结构只决定「阴影贴图怎么被采样」（每帧可切），故挂在
// RenderCommandList 上而非 JPOV::Config。两种核：
//   kGrid         —— 固定规则网格 (2R+1)² 点箱式平均（R = kGridPcfRadiusT = 1 → 经典 3×3）。
//   kGoldenSpiral —— 黄金角螺旋 N 点：第 i 点半径 r = R·√((i+0.5)/N)（等面积分布）、
//                    极角 θ = i·黄金角（2π/φ² ≈ 137.508°），任意连续 N 点都近乎均匀
//                    铺满半径 R 的圆盘。用 N ≪ (2R+1)² 次采样达到相近的空间柔化带宽
//                    （例：N=12,R=2 ≈ 5 纹素；N=25,R=4 ≈ 9 纹素）。
//                    采点偏移**在 CPU 预算成表**（GoldenSpiralOffsets → shader
//                    uPcfOffsets），shader 仅做查表 + 乘加，不再逐 tap 算 sqrt/cos/sin。
// 自动深度偏置随「有效半径」联动（网格=kGridPcfRadiusT，螺旋=R，见 shader
// pcfEffectiveRadiusTexels），故换核不会出现「改了采样半径却忘了改偏置」的 acne。
struct ShadowPcfConfig {
    // 采样核类型。kGrid=原固定 3×3；kGoldenSpiral=黄金角螺旋。
    enum class Mode { kGrid = 0, kGoldenSpiral = 1 };

    // 螺旋采样点数上限 = shader uniform 数组 uPcfOffsets[kMaxPcfTaps] 长度。
    // ⚠️ 必须与两份 PBR shader 里的 `const int kMaxPcfTaps` 一致。
    static constexpr int kMaxPcfTaps = 64;

    Mode  mode = Mode::kGoldenSpiral;  // 默认黄金角螺旋（本次 PCF 采样升级）
    int   tap_count = 12;              // 螺旋采样点数 N（仅 kGoldenSpiral 用；1..kMaxPcfTaps）
    float radius_texels = 2.0f;        // 采样盘半径 R（纹素；仅 kGoldenSpiral 用；>0）

    // 计算黄金角螺旋 N 个采点的**偏移表**（纹素，已 ×radius），写入 out[2*kMaxPcfTaps]
    // （未用位填 0），供 shader 的 uPcfOffsets 上传。
    //
    // ⚠️ 这是采样点公式的**唯一真值来源**，与 shader 的 pcfShadow 逐位同源：
    //     第 i 点半径 r = R·√((i+0.5)/N)（等面积分布）、极角 θ = i·黄金角（2π/φ² ≈ 2.399963）；
    //     偏移 = r·(cos θ, sin θ)。
    // 为何在 CPU 预算：这些量只依赖 (i, N, R)（每 draw 不变），却在 shader 里每片元、
    // 每 tap 重算 sqrt / 除法 / cos / sin（超越函数吞吐低）。移到 CPU 后 shader 只剩
    // 「uniform 读 + 一次 vec2×float 乘 + 比较」，逐位等价。
    void GoldenSpiralOffsets(float* out) const {
        constexpr float kGoldenAngle = 2.39996323f;   // 2π/φ² ≈ 137.508°（弧度）
        // 除法→乘以倒数（N 为循环外常量）。
        const float inv_n = 1.0f / static_cast<float>(tap_count);
        for (int i = 0; i < 2 * kMaxPcfTaps; ++i) {
            out[i] = 0.0f;
        }
        for (int i = 0; i < tap_count; ++i) {
            const float u = (static_cast<float>(i) + 0.5f) * inv_n;   // ∈ (0,1)
            const float r = radius_texels * std::sqrt(u);
            const float theta = static_cast<float>(i) * kGoldenAngle;
            out[2 * i]     = r * std::cos(theta);
            out[2 * i + 1] = r * std::sin(theta);
        }
    }
};

// 单个级联的 shadow FBO + 深度纹理（Renderer 内部持有，UploadSunData 读取 .tex）。
// shadow 深度实为 RGBA32F 颜色纹理（存光空间 ndc.z），rb 为配套 depth renderbuffer
//（仅遮挡测试用）。纹理单元从 TEXTURE7 起绑定到 PBR shader 的 uShadowMap[i]。
struct CascadeFBO {
    unsigned int fbo = 0, tex = 0, rb = 0;
    int size = 0;
};

// 天空（Sky）指令 —— 程序化 Preetham 白天天空 + 夜空底色（SkyCommand）
//
// 用解析式大气模型（Preetham-Shirley-Smits 1999，见 box3d preetham.glsl）
// 计算方向非对称的**白天**天空色：太阳位置(时间) + turbidity(天气) + daylight_season(季节)
// 得到真实蓝天/晚霞的方向分布（太阳方向红橙、对面蓝黑）。非 HDRI——纯程序化、
// 参数少、连续可动画。
//
// 一帧一次，独立 sky shader program，先画（垫 3D FBO 背景）再画 3D 物体。
// 地平线以下（pitch<0 的下半球）画纯色 ground_color。
//
// ⚠️ HDR 建模：本 shader **输出 HDR 原始亮度（可 >1.0），不做任何 tone mapping**。
//    最终画面需由统一的**后处理 tone map pass**压缩到 [0,1]（见 renderer 的后处理
//    规划）。任何天空颜色/亮度都应按 HDR 量级给定，不要预选 clamp 到 [0,1]。
//
// 组成：
//   1. **白天项**：Preetham 太阳散射（上面那套）。太阳降到地平线以下时由 shader 的
//      daylight 因子压到 0（sun_dir.y < 0.03 ≈ 1.7° 时为 0）。
//   2. **夜色项**：night_zenith_color / night_horizon_color 两色（见下方字段），
//      **加法**叠在白天项之上（HDR 线性、tone map 之前，受 intensity 缩放、
//      不受任何 season 染色）。日落后白天项为 0，加法即退化成"只有夜色"。
//   3. **月亮**：moon_season（色温）+ moon_dir + moon_*（盘参数，见下方字段），
//      月盘与日盘走同一推导链，月光与月盘共用 moon_season。
//   色温乘子分两把：daylight_season 只染太阳能通道（日盘/日主光/白天散射/白天 ambient），
//   moon_season 只染月亮（月盘 + 月光），夜色两色都不染。
// 月盘为整圆发光盘（无月相）；夜色只表达气辉 + 星光 + 城市光污染的低频底色。
struct SkyCommand {
    // ── 太阳位置（时间） ──
    //
    // sun_dir：太阳在天球上的位置，世界空间单位向量（y-up）。
    //   - y > 0：太阳在地平线上（白天），昼夜过渡由 y 连续控制。
    //   - y = 0：太阳恰在地平线（日出/日落）。
    //   - y < 0：太阳在地平线下（夜晚/暮光），天空只剩暮色或夜空。
    //   - 长度不必严格为 1（内部 normalize），但不要给零向量（方向未定义）。
    //   - 典型方向：正午 ≈ (0, 1, 0)；日出/日落 ≈ (≈0, 0, 任意水平方向)。
    // 决定性参数：它同时驱动 Preetham 天空的方向非对称 + 昼夜过渡(daylight)。
    jpov::Vec3f sun_dir = jpov::Vec3f(0.0f, 1.0f, 0.0f);

    // ── 天气 ──
    //
    // turbidity（大气浊度）：控制空气浑浊度，影响天空白晕/霾感。
    //   - 值越大空气越浑浊：天空从湛蓝 → 发白 → 灰霾。
    //   - 取值范围 >= 1.0（内部 clamp 到 >=1），典型晴天 2~6，重霾可到 8~12。
    //   - 建议：2.0 极清澈（高原/晴空）、4.0 正常晴天、6.0 阴霾、>8 重霾。
    //   - 独立于亮度(intensity)与昼夜(sun_dir.y)，只影响天空颜色分布。
    float turbidity = 2.0f;

    // ── 季节（色温倾向，日光） ──
    //
    // daylight_season：**太阳能相关通道**的季节色温乘子（RGB 分量相乘）。
    //   作用于「太阳直射光 + 白天 Preetham 散射天光 + 白天 ambient（暮色端）」——即
    //   一切由太阳照射或散射而来的光。**不作用于**夜色（气辉/星光/城市光污染，含
    //   夜间 ambient 的夜色端）与月亮（月盘 + 月光，由 moon_season 单独管）。
    //   - 只调“色调”，不调“亮度”（亮度由 intensity 单独控制）。
    //   - 各分量范围 [0, +∞)，1.0 = 中性；<1 压暗该通道，>1 增亮。
    //   - 建议：冬冷（偏青白）≈ (0.75, 0.85, 1.0)；夏暖（金黄）≈ (1.0, 0.97, 0.90)。
    Color daylight_season = {1.0f, 1.0f, 1.0f, 1.0f};

    // ── 亮度基准 ──
    //
    // intensity：天光整体亮度的统一基准标量（整体缩放天空背景亮度）。
    //   - 调小 = 画面一起变暗；调大 = 一起变亮（曝光补偿）。
    //   - 建议：1.0 = 物理基准；阴天/日食整体压暗时 <1；曝光补偿 >1。
    float intensity = 1.0f;

    // ── 地平线以下地色 ──
    //
    // ground_color：地平线以下（pitch<0 的下半球）填充的纯色。
    //   - 作用：① 避免地面以下透出“天空倒影”的违和感（背景填充）；
    //           ② **环境探针（kEnvProbe）的下半球 = 它 × intensity** ⇒ **确实参与物体光照**
    //              （金属材质的下半身颜色完全由它决定）。2026-11-16 更正：旧注释写“不参与
    //              物体光照”与实现不符。
    //   - 水面场景**不改写它**（Danis 2026-11-16 定）：陆地是主场，物体下侧不该漏出深海的
    //     颜色。水体只影响「背景填充」（相机看到的），不污染 IBL / ambient。
    //   - **不吃任何 season**（既非散射日光也非月亮，只是下半球徒手填色），只受
    //     intensity 缩放。
    //   - 建议：深灰蓝/深棕（接近地面），如 (0.05, 0.06, 0.08, 1.0)。
    Color ground_color = {0.05f, 0.06f, 0.08f, 1.0f};

    // ── 太阳盘（自发光天体，需单独给的两个参数） ──
    //
    // 太阳盘是自发光天体（5778K 黑体辐射），散射模型（Preetham）不含它，
    // 故“盘相对天空的亮度倍数”和“盘的大小”这两个量必须用户单独给，
    // 其余（颜色色温 / 随仰角衰减 / 光晕宽窄）由 sun_dir + turbidity 自动推导。
    //
    // sun_radius：太阳盘**角半径**（弧度）。物理真实 ~0.27°≈0.0047 rad，
    //   与仰角/天气无关，是显示选择。默认取物理 2 倍（~0.54°≈0.0094 rad）
    //   使盘在低分辨率下更醒目。0 或负 = 不画太阳盘。
    float sun_radius = 0.0094f;

    // sun_brightness：太阳盘**自发光亮度基数**（HDR 值）。
    //   物理依据（RP Photonics / thecalcu，2026-08-19 查证）：
    //     太阳盘亮度 ≈ 1.6×10⁹ cd/m²，晴天天空亮度 ≈ 8000 cd/m²，
    //     亮度比 ≈ 2×10⁵（两者同为 radiance/luminance 单位 cd/m²，可直接比）。
    //   故 sun_brightness 默认 = 2.0e5，表示“太阳盘比天空背景亮 ~2×10⁵ 倍”。
    //   实际盘亮度 = sun_brightness × exp(−τ·AM(仰角,浊度))（Beer-Lambert，
    //   在 shader 内推导）；颜色随仰角从 2000K(日出) 到 5600K(正午)推导。
    //   0 或负 = 不画太阳盘。
    float sun_brightness = 2.0e5f;

    // sun_glow：太阳盘**光晕强度**（艺术参数，独立于盘，用于盖锯齿 + 大气辉光感）。
    //   光晕是大气散射，物理强度远低于盘（~盘的 1e-4~1e-5），故这是**独立的绝对
    //   HDR 强度**（量级 ~几），非与盘亮度同源。光晕用标准高斯 glow ∝ exp(−d²/2σ²)，
    //   σ≈2×sun_radius（盘外 ~2~3 倍区域）。0 = 无光晕；默认 ~1.0 经验值。
    float sun_glow = 1.0f;

    // sun_set_start_angle：日盘俯仰角重映射的起始阈值（**度**，建议 [0,60]）。
    //   只影响**日盘的位置**（盘中心俯仰角），不影响天空散射/昼夜过渡/色温/衰减
    //   （那些仍由真实 sun_dir 驱动）。当太阳真仰角低于此值时，盘中心俯仰角按
    //   sun_set_angle_ratio 更快地压向/压过地平线，使盘在低仰角提前“没入地平线”，
    //   避免高仰角（尤其 90° 正午正上方）被全局偏置拉偏。≥ 此值时盘俯仰 = 真实仰角。
    //   默认 10°：太阳真仰角 < 10° 才开始压盘；≥ 10° 盘就在真实位置。
    float sun_set_start_angle = 10.0f;

    // sun_set_angle_ratio：太阳真仰角 < sun_set_start_angle 时，盘俯仰角的压速比。
    //   盘俯仰角(°) = sun_set_start_angle
    //                + sun_set_angle_ratio × (真实仰角° − sun_set_start_angle)
    //   即真实仰角每降 1°，盘俯仰降 sun_set_angle_ratio 度（>1 = 盘降得更快）。
    //   联合默认（start=10, ratio=1.4）：
    //     真实 10°  → 盘 10°（边界连续，无突变）
    //     真实  3°  → 盘 10 + 1.4×(3−10) = 0.2° ≈ 盘中心落在地平线（肉眼标定：3° 处
    //                 日盘应正好位于中心 0° 位置，被地平线淹没）
    //     真实  0°  → 盘 10 + 1.4×(0−10) = −4°（盘中心已沉到地平线下，半拉盘不再露出）
    //   默认 1.4。
    float sun_set_angle_ratio = 1.4f;

    // ── 月亮（月亮盘 + 月光）──
    //
    // moon_season：月亮色温乘子（RGB 分量相乘），**同时作用于月盘与月亮平行光**
    //   （MoonDirectionalColor），保证“看到的月盘”与“它照出来的颜色”一致。
    //   - 默认 (1,1,1) = 中性 = 常量 4100K 的常月。
    //   - **不做亮度归一化**（不像 daylight_season）：乘子直接作用，故也能把月亮压暗
    //     ——血月（月全食）正是又红又暗。例：血月 ≈ (1.0, 0.35, 0.05)。
    //   - 不吃 daylight_season：月亮不属于“太阳能相关通道”，两把旋钮互不干扰。
    Color moon_season = {1.0f, 1.0f, 1.0f, 1.0f};

    // 月盘与日盘在 shader 里走**完全相同的推导链**（角盘 mask + 黑体色温 + 光晕），
    // 故本组字段与 sun_* 一一对应，参数含义逐条相同，只是默认值/色温按月亮调整。
    // 本组自带 moon_dir：月盘方向是**独立输入**。"日月方向相反"是调用方的摆放选择
    // （查看器里配成 −sun_dir），不是接口契约；独立输入才能表达"月在任意位置"。
    //
    // moon_dir：月亮在天球上的位置，世界空间单位向量（y-up），语义与 sun_dir 一致
    //   （y>0 在地平线上，y=0 恰在地平线，y<0 沉在地平线下；长度不必归一但勿给零向量）。
    //   月盘有效亮度的可见性由 moon_dir.y 驱动：月在地平线下时盘被压没、不显现。
    //   注：本字段只决定**月盘**的位置，不参与天色/昼夜过渡（那些仍只由 sun_dir 驱动）。
    jpov::Vec3f moon_dir = jpov::Vec3f(0.0f, -1.0f, 0.0f);

    // moon_radius：月亮盘**角半径**（弧度）。物理真实 ~0.26°≈0.0045 rad
    //   （月与日的视直径几乎相同，这是日全食的成因）。默认取物理 2 倍
    //   （~0.52°≈0.0094 rad，与 sun_radius 同值）使盘在低分辨率下更醒目。
    //   0 或负 = 不画月亮盘。
    float moon_radius = 0.0094f;

    // moon_brightness：月亮盘**自发光亮度基数**（HDR 值）。
    //
    // 默认 **5.0**：夜景走**感知标尺**（与夜色两色同一套，见 night_zenith_color）。
    //   物理满月盘亮度 ≈ 2500 cd/m²，换算到本链路 HDR 会落 10³~10⁵，远超 ACES
    //   饱和点（~1.0）→ 调色信息全丢。5.0 下 20° 仰角 → HDR≈2.08 → 屏显
    //   ≈(255,240,219) 暖白盘，比夜色天顶亮 ~40~80 倍，层级合理。
    //
    // 实际盘亮度 = moon_brightness × exp(−τ·AM(仰角,浊度))（Beer-Lambert，
    // 在 shader 内推导，与日盘同一公式）。0 或负 = 不画月亮盘。
    float moon_brightness = 5.0f;

    // moon_glow：月亮盘**光晕强度**（艺术参数，独立于盘；与 sun_glow 同义）。
    //   光晕是大气散射（月晕/华），物理强度远低于盘，故为**独立的绝对 HDR 强度**。
    //   默认 **0.1**：晕峰值 → 屏显 ≈(96,87,79)，明显亮于夜色地平 (62,58,56)，
    //   晕可见但不抢戏。月晕**宽度受 turbidity 影响**（浊度越大晕越宽越散，见 shader）。
    //   0 = 无光晕。
    float moon_glow = 0.1f;

    // moon_set_start_angle / moon_set_angle_ratio：月盘俯仰角重映射（与日盘同义）。
    //   日盘用这套参数把低仰角的盘提前“压进地平线”（0° 时整盘淹没，不留半拉盘）。
    //   月盘照做同一件事（默认值与 sun 的完全一致：10° / 1.4），只是**月盘单独持有**
    //   一份，互不耦合。真实仰角 ≥ start 时盘在真实位置；低于 start 时：
    //     盘俯仰角(°) = start + ratio × (真实仰角° − start)
    //   默认 10°/1.4 下：真实 0° → 盘 −4°（整盘沉到地平线下，不再露半拉盘）。
    float moon_set_start_angle = 10.0f;
    float moon_set_angle_ratio = 1.4f;

    // ── 夜空底色（夜色 = 双色，加法叠在白天天空之上）──
    // 夜空"底色" = 气辉(airglow) + 星光 + 城市光污染在大气中的散射带来的低频
    // 天空亮度分布。它与太阳/月亮方位无关（不是被照亮的散射体），故只随**仰角**
    // 变化，不做方位判断。
    //
    // 合成算子 = **加法**（HDR 线性域、tone map 之前）：sky = 白天项 + 夜色项。
    // 白天项在 sun_dir.y < 0.03 时已被 daylight 因子压到 0，太阳一落加法即退化成
    // "只有夜色"，方向结构由 Preetham 白天项表达。
    //
    // 两色 → 垂直渐变：
    //   - night_zenith_color：天顶方向（视线竖直向上）的底色，通常最深。
    //   - night_horizon_color：地平线方向（视线贴地）的底色，通常更亮。
    //   - 插值**形状由几何唯一确定**（气辉层视线厚度的 van Rhijn 增亮，见
    //     sky_renderer.h 的 kAirglow* 常量）；两色给相同值即退化为纯色。
    // 量化锚点：**"经典城市夜色"**（无月、城郊/城市光污染）——
    //   天顶 (0.010, 0.013, 0.024)、地平 (0.055, 0.048, 0.045)（线性 HDR）。
    //   这是**感知标尺**而非物理标尺（严格物理夜/日比 ≈2.5e-6，在 ACES 下全黑、
    //   无法验收）；经 ACES + sRGB 后落在天顶 ≈ 14/255、地平 ≈ 62/255。
    //   锚点推导与调参纪律见 interface/LIGHT_INTENSITY.md「十」。
    //
    // 默认值 = 上述锚点，即**标准天光的夜景部分**：默认构造的 SkyCommand 再给
    //   daylight_season/turb/sun_dir/moon_dir 即一个带夜色的标准天光——白天 Preetham
    //   蓝天、日落后城市夜色，两层由 daylight 因子自动过渡。置 (0,0,0) 可关掉夜色。

    // 半球的边界：夜色只作用于地平线**以上**；地平线以下由 ground_color 独占
    //   （夜间也用它），避免两个底色在下半球叠加两次。
    // 与 daylight_season / intensity 的关系（重要）：
    //   - **不受 daylight_season 染色**：它的语义是"日光散射的季节色温"，气辉与
    //     城市光污染不是散射日光，染色即物理错误。（夜间 ambient 的夜色端同理，
    //     它由本夜色两色推导，同样不过 daylight_season，见 AmbientColor。）
    //   - **受 intensity 缩放**：intensity 是"天光总强度开关"；由于日落后白天项
    //     已是 0，intensity 在夜间自动成为夜色总开关（日夜两层在时间上不相交）。
    //   - **不受 moon_season 染**：moon_season 只管月亮（月盘 + 月光）。
    Color night_zenith_color = {0.010f, 0.013f, 0.024f, 1.0f};
    Color night_horizon_color = {0.055f, 0.048f, 0.045f, 1.0f};

    // ── 天球方向的水面折射（**后处理方向变换**）──
    //
    // 契约（docs/jpov_water_contract.md §3）：折射必须在天空程序的**方向入口**做一次，
    // 不进入天空逻辑（Preetham / 日盘 / 光晕 / 地色一行不改）。
    //
    // 这两个字段由 **Renderer 自动填**：有水面（`cmds.water`）**且相机在水面以下**时，
    // 取水面配置的 `ior` 与该水面高度；其余情况保持 0 = 关闭（逐字节零回归）。
    // 调用方（viewer / 场景）不用管它 —— 没有开关，避免“天空折射”与“水”两套配置漂开。
    //   0 ⇒ 关闭；> 1 ⇒ 按 Snell 折射并乘 n²（辐射度跨介质），环边仰角钳到 3°。
    float water_refract_ior = 0.0f;
    float water_refract_level_y = 0.0f;


    // ── 夜间 ambient：由夜色亮度推导 ──
    //
    // 夜间环境光强度由夜空的夜色亮度 night_lum 推导，而非独立配置：两者同源才能
    // 保证"天色亮度"与"物体受环境光强度"自洽——改夜色两色，夜间 ambient 跟着走。
    //
    //   night_lum → night_term（base_intensity = 1.0 时的绝对强度，分段线性）
    //     0.02  → 0.10
    //     0.035 → 0.17
    //     0.05  → 0.20
    //     0.10  → 0.25
    //     0.33  → 0.40
    //
    // 区间外夹断到端点（见 NightTermFromLum）。

    // 夜色平均亮度：两个夜色 RGB 的 6 个分量之和 ÷ 6（夜空的平均通道亮度）。
    float NightLum() const {
        return (night_zenith_color.r + night_zenith_color.g +
                night_zenith_color.b + night_horizon_color.r +
                night_horizon_color.g + night_horizon_color.b) / 6.0f;
    }

    // 夜色亮度 → 夜间 ambient 强度（标定表；分段线性，越界夹断到端点）。
    static float NightTermFromLum(float night_lum) {
        static const jpov::math::PiecewiseLinearFunction<double> kCurve(
            std::vector<double>{0.02, 0.035, 0.05, 0.10, 0.33},
            std::vector<double>{0.10, 0.17, 0.20, 0.25, 0.40});
        return static_cast<float>(kCurve(night_lum));
    }

    // 色温（开尔文）→ 线性 sRGB。黑体辐射到 sRGB 的近似（Tanner Helland 拟合 +
    // 白平衡到 ~5600K 中性，再归一化）。与 sky_renderer.h 里 shader 的
    // colorTempToLinear() 逐字一致，保证 C++ 侧推导的直射光颜色与 shader 侧
    // 太阳盘颜色出自同一色温曲线。
    static Color ColorTempToLinear(float kelvin) {
        const float t = std::clamp(kelvin, 1000.0f, 40000.0f) / 100.0f;
        Color c;
        // 红通道
        if (t <= 66.0f) c.r = 1.0f;
        else c.r = std::clamp(1.29293618606f * std::pow(t - 60.0f, -0.1332047592f), 0.0f, 1.0f);
        // 绿通道
        if (t <= 66.0f)
            c.g = std::clamp(0.3900815787697696f * std::log(t) - 0.6318414437886277f, 0.0f, 1.0f);
        else
            c.g = std::clamp(1.1298908608951798f * std::pow(t - 60.0f, -0.0755148492f), 0.0f, 1.0f);
        // 蓝通道
        if (t >= 66.0f) c.b = 1.0f;
        else if (t <= 19.0f) c.b = 0.0f;
        else c.b = std::clamp(0.543206789110196f * std::log(t - 10.0f) - 1.19625408914f, 0.0f, 1.0f);
        c.a = 1.0f;
        return c;
    }

    // 太阳直射光颜色（DirectionalLight::color）。由 sun_dir 的太阳仰角推导色温
    //（正午 ~5600K 中性白 → 日出日落 ~2000K 橙红），与 sky shader 里太阳盘颜色
    // 用同一套色温曲线，保证天色与 DirectionalLight 颜色协调一致。
    //
    // 命名：带 `Sun` 前缀与 Ambient* 区分——本函数只描述**太阳直射光**，
    // 不含夜色（夜色是环境光/天光底色的事，见 AmbientColor）。
    //
    // 用法：让 sun（DirectionalLight）的颜色跟随 sun_dir 自动变化，而不是手配：
    //   DirectionalLight light;
    //   light.direction = <光传播方向（= -sky.sun_dir）>;
    //   light.color = sky.SunDirectionalColor();
    //   light.intensity = ...（强度仍独立配，本方法只管色调）
    Color SunDirectionalColor() const {
        // 太阳在天球上的仰角（弧度）。sun_dir 长度不必归一，取 y 前先 normalize。
        const Vec3f d = sun_dir.Unit();
        const float elev = std::asin(std::clamp(d.y(), -1.0f, 1.0f));
        // 色温（开尔文）：仰角越高色温越高。与 shader 同阈值（0.3 rad ≈ 17°）。
        const float kelvin = 2000.0f + (5600.0f - 2000.0f) *
            std::clamp(elev / 0.3f, 0.0f, 1.0f);
        const Color base = ColorTempToLinear(kelvin);
        // 季节色温偏置：乘归一化后的纯色调 daylight_season
        //（只偏色、不改亮度，见 DaylightSeasonTintScale()）。
        return Color{base.r * daylight_season.r * DaylightSeasonTintScale(),
                     base.g * daylight_season.g * DaylightSeasonTintScale(),
                     base.b * daylight_season.b * DaylightSeasonTintScale(),
                     1.0f};
    }

    // 归一化 daylight_season 为“纯色温偏置”的缩放因数：三通道同乘 1/avg，使乘子的
    // 三通道平均 = 1，只改变 RGB 的**相对**比例 → 只偏色温、不增减光强。
    // 用法：color × daylight_season × DaylightSeasonTintScale()；中性 (1,1,1) → scale=1。
    // 兜底：全零/负值（avg<=0）时返回 1，不产生非正乘子。
    float DaylightSeasonTintScale() const {
        const float avg = (daylight_season.r + daylight_season.g +
                           daylight_season.b) / 3.0f;
        return (avg > 0.0f) ? (1.0f / avg) : 1.0f;
    }

    // 太阳直射光强度（DirectionalLight::intensity）。由 sun_dir 仰角查 DNI 大气
    // 透过率表（相对天顶系数），用 PiecewiseLinearFunction 做分段线性插值。
    //
    // 物理：平行光强度代表太阳盘辉度/法向直射辐照度（DNI），非地面照度。
    // 地面照度随仰角下降已由 shader 的 N·L=cos(仰角) 自动完成，方向光本身
    // 只额外衰减“穿透大气的辐射损失”——即 DNI 的大气透过率。
    // 太阳光辉度在 20°~90° 很平缓，仅 <10° 贴地时快速趋零，
    // 这正是“平行光黄昏基本不衰减、只有贴地才消失”的原因。
    //
    // 曲线形状取自 Bouguer-Lambert-Beer（exp(−tau·AM)，tau≈0.39 晴空，
    // Kasten-Young 空气质量），但**数值是 ACES 观感标定后的经验点**，不贴合真实
    // DNI 量级（当前标定与背景见 LIGHT_INTENSITY.md 二·1）；表见
    // DniFactorFromElevDeg（日月共用）。正午（90°）系数 = 1.0，故
    // intensity = midday_intensity × 系数；仰角越界时 PWL 夹断到端点。
    // turbidity 通过 TurbSunLoss 额外衰减（见下；turb=2 大晴 = 1.0）。
    //
    // 用法：让 sun（DirectionalLight）的强度跟随 sun_dir 自动变化，而不是固定 3.0：
    //   DirectionalLight light;
    //   light.direction = <光传播方向（= -sky.sun_dir）>;
    //   light.color = sky.SunDirectionalColor();
    //   light.intensity = sky.SunDirectionalIntensity();   // 正午=基准，低仰角自动变暗
    //
    // 命名：带 `Sun` 前缀与 AmbientIntensity 区分（本函数只算太阳直射 DNI）。
    float SunDirectionalIntensity(float midday_intensity = 2.2f) const {
        const Vec3f d = sun_dir.Unit();
        const float elev_deg = std::asin(std::clamp(d.y(), -1.0f, 1.0f)) *
                               (180.0f / static_cast<float>(M_PI));
        // 基准晴空（turb=2）曲线 × 浊度衰减（turb=2 时 Loss=1.0，不改变晴空锚点）——
        // 高浊度（阴/霾）时太阳直射 DNI 大幅衰减，尤其低仰角。
        return midday_intensity * DniFactorFromElevDeg(elev_deg) *
               TurbSunLoss(turbidity);
    }

    // 直射光穿大气的仰角透过率形状（相对天顶系数 ∈ [0,1]，PWL 越界夹断到端点）。
    // 太阳与月亮共用：同一层大气、同一套 Bouguer-Lambert-Beer 物理，直射光都只额外
    // 衰减“穿大气的辐射损失”，几何项 sin(仰角) 由 shader 的 N·L 负责（见上方两处说明）。
    //
    // 天体仰角(°) → 相对天顶系数：基于法向直射辐照度 DNI 的大气透过率
    //（exp(−tau·AM)，tau≈0.39 晴空，Kasten-Young 空气质量）。20°~90° 相当平缓，
    // 只在 <10° 贴地时快速趋零——这正是“直射光黄昏基本不衰减、只有贴地才消失”的原因。
    static float DniFactorFromElevDeg(float elev_deg) {
        static const jpov::math::PiecewiseLinearFunction<double> kDniCurve(
            std::vector<double>{1,  2,  5,  10,  30, 45,  90},
            std::vector<double>{0,  0.23,0.77,0.77, 0.91,  1.0, 1.0});
        return static_cast<float>(kDniCurve(elev_deg));
    }

    // 月亮直射光颜色（DirectionalLight::color）。月亮不发光，是反射日光：月面反照率
    // 近中性灰（略偏红），月光的**固有色**因此≈日光、只略偏暖。本函数取与月盘 shader
    // 完全相同的常量色温 4100K（sky_renderer.h 的 moon_body_color），保证“看到的月盘”
    // 与“月盘投下的光”同色。
    //
    // 不随 moon_dir 仰角变：低仰角的月亮确实会像落日一样被大气染红，但月盘那边已选择
    // **不**做这层红化（免得月亮变落日），光与盘必须一致。
    //
    // 色温乘子用 **moon_season**（不做亮度归一化）：与月盘 shader 的 uMoonSeason 同源，
    // 故血月时盘与光一起变红变暗；不受 daylight_season 影响。
    Color MoonDirectionalColor() const {
        const Color base = ColorTempToLinear(4100.0f);
        return Color{base.r * moon_season.r, base.g * moon_season.g,
                     base.b * moon_season.b, 1.0f};
    }

    // 月亮直射光强度（DirectionalLight::intensity）。
    //
    // 与 SunDirectionalIntensity 同一条物理：强度 = 法向直射辐照度（DNI 量级），只含
    // **大气透过率**的仰角依赖，**不含** sin(仰角) 的几何项——地面照度随仰角下降由
    // shader 的 N·L=cos(仰角) 自动完成。故复用同一条 DniFactorFromElevDeg 与
    // TurbSunLoss，只把基准值换成满月标定值。
    //
    // 白天门控：moon_dir 是独立输入，月亮白天也可能在地平线上，乘 (1−daylight) 把月光
    // 在白天压到 0（与 shader / AmbientColor 同一个昼夜因子，0=夜 1=日）。月亮落到
    // 地平线下时 DniFactor 已归零。
    //
    // ⚠️ 未建模的角度量：月相（当前月盘是整圆，无相位）。真实满月与弦月的地面照度
    //    相差 ~10×，将来做月相时本函数应再乘一个相位因子。
    //
    // moon_base_intensity：满月且位于天顶（曲线系数 = 1.0）时的强度基准，默认 **0.22**
    //   = 日光基准（SunDirectionalIntensity 的 midday_intensity = 2.2）的 1/10。夜景走**感知
    //   标尺**（与 moon_brightness / 夜色两色同一套），非物理标尺——严格物理的月/日照度
    //   比 ≈ 2.5e-6，落到 ACES 是纯黑。
    //
    // 用法：
    //   DirectionalLight moon;
    //   moon.direction = <光传播方向（= -sky.moon_dir）>;
    //   moon.color = sky.MoonDirectionalColor();
    //   moon.intensity = sky.MoonDirectionalIntensity();  // 满月天顶=基准，低仰角/白天自动压暗
    float MoonDirectionalIntensity(float moon_base_intensity = 0.22f) const {
        const Vec3f md = moon_dir.Unit();
        const float moon_elev_deg = std::asin(std::clamp(md.y(), -1.0f, 1.0f)) *
                                    (180.0f / static_cast<float>(M_PI));
        const Vec3f sd = sun_dir.Unit();
        const float sun_y = std::clamp(sd.y(), -1.0f, 1.0f);
        const float daylight = std::clamp((sun_y - 0.03f) / 0.10f, 0.0f, 1.0f);
        return moon_base_intensity * DniFactorFromElevDeg(moon_elev_deg) *
               TurbSunLoss(turbidity) * (1.0f - daylight);
    }

    // 环境光强度（AmbientLight::intensity）。由 sun_dir 仰角查天光衰减表，
    // 用 PiecewiseLinearFunction 分段线性插值。
    //
    // 物理：ambient 是天光散射（大气把太阳光散射到整个天空）的环境补光，
    // 物理来源与方向光（DNI 直射）不同——散射光随太阳降低而变弱，但比直射
    // 衰减**缓和得多**。
    //
    // 锚点（太阳仰角° → 相对天顶系数，ACES 观感标定后的经验点）：
    //   {1, 2, 5, 10, 30, 45, 90}° → {0.10, 0.15, 0.25, 0.25, 0.30, 0.38, 0.40}
    // 天顶（90°）系数 = 0.40（**不是** 1.0），故 intensity = base_intensity × 系数；
    // 越界夹断到端点（仰角 <1° 夹断到 0.10，负仰角的夜间亮度由下面的夜色项接管）。
    //
    // ── 夜色 ambient 叠加 ──
    // 日落后需要在暮色曲线之上**额外**补一项由夜色亮度驱动的环境光，否则太阳一落
    // ambient 就掉到曲线夹断值，与夜空亮度失配（物体比天空暗一个数量级）。
    //
    //   ambient = 暮色项(本曲线 × TurbAmbLoss) × daylight × base_intensity
    //           + NightTermFromLum(night_lum) × base_intensity × (1 − daylight)
    //
    //   daylight = clamp((sun_y-0.03)/0.10, 0, 1) 与 shader / AmbientColor 同源，
    //             保证"天色 / 环境光色 / 环境光强"在同一条时间轴上。
    //   night_lum = 夜色两色 6 分量之和 ÷ 6（见 NightLum）。
    //   NightTermFromLum = 夜色亮度 → 夜间 ambient 强度的映射（见字段区）。
    //
    // 用法：ambient 的亮度跟随天光自动变化：
    //   AmbientLight light;
    //   light.color = sky.AmbientColor();
    //   light.intensity = sky.AmbientIntensity();   // 正午最亮，黄昏转暖，入夜接夜色
    float AmbientIntensity(float base_intensity = 1.0f) const {
        static const jpov::math::PiecewiseLinearFunction<double> kSkyIntensityCurve(
            std::vector<double>{1,  2,   5,   10,  30, 45,  90},
            std::vector<double>{0.1,0.15,0.25,0.25,0.3,0.38,0.4});
        const Vec3f d = sun_dir.Unit();
        const float sun_y = std::clamp(d.y(), -1.0f, 1.0f);
        const float elev_deg = std::asin(sun_y) *
                               (180.0f / static_cast<float>(M_PI));
        // 基准晴空（turb=2）曲线 × 浊度衰减（turb=2 时 Loss=1.0）——环境光是散射光
        // （DHI），随浊度衰减**远比直射光缓和**：薄云时漫射甚至略升（更多直射被
        // 散射成漫射），仅重霾才明显下降。故用独立的平缓曲线，不与 TurbSunLoss 同用。
        const float day_term =
            base_intensity * static_cast<float>(kSkyIntensityCurve(elev_deg)) *
            TurbAmbLoss(turbidity);
        // 与 shader / AmbientColor 同源的昼夜因子（0=夜 1=日）。
        const float daylight = std::clamp((sun_y - 0.03f) / 0.10f, 0.0f, 1.0f);
        if (daylight >= 1.0f) {
            return day_term;
        }
        // 夜色项：由夜色亮度推导（NightTermFromLum，见字段区标定表），
        // 再乘 base_intensity。夜间 ambient 与夜色亮度恒定自洽。
        const float night_term = NightTermFromLum(NightLum()) * base_intensity;
        return day_term * daylight + night_term * (1.0f - daylight);
    }

    // 太阳直射光随浊度（turbidity）的整体衰减系数，以 turb=2 大晴天为基准 = 1.0。
    // 物理：太阳直射（DNI）走单一路径穿大气，衰减近似指数吸收 exp(−τ·AM)，
    // 随浊度增大强衰减（尤其低仰角）。但 JPOV 走 ACES tone map，基准落在 ACES
    // 线性区（surface radiance≈0.5），若衰减过狠会进 ACES 被非线性压成死黑。
    // 故这里用“物理趋势 + ACES 观感下限”的折中：阴天直射仍留可辨物的下限。
    //
    // 锚点（turb → 相对 turb=2 大晴的直射衰减，ACES 观感折中）：
    //   {2, 3, 4, 5, 6, 8} → {1.00, 0.80, 0.60, 0.40, 0.30, 0.20(阴天)}
    // turb<2 夹断到 1.0（更通透的天不增亮）；turb>8 夹断到 0.20。
    float TurbSunLoss(float turb) const {
        static const jpov::math::PiecewiseLinearFunction<double> kTurbSun(
            std::vector<double>{2.0, 3.0, 4.0, 5.0, 6.0, 8.0},
            std::vector<double>{1.00, 0.80, 0.60, 0.40, 0.3, 0.2});
        return static_cast<float>(kTurbSun(turb));
    }

    // 环境光随浊度（turbidity）的整体衰减系数，以 turb=2 大晴天为基准 = 1.0。
    // 物理：环境光是天光漫射（DHI），非单一路径，故随浊度衰减远比直射缓和，
    // 且趋势不同——薄到中云时更多直射被散射成漫射，DHI 不降反微升（>1.0）；
    // 到重霾/厚云时总量才明显下降。故这条曲线平缓，不与 TurbSunLoss 同用。
    // turb<2 夹断到 1.0；turb>8 夹断到 0.5。
    //
    // 锚点（turb → 相对 turb=2 大晴的环境光衰减）：
    //   2→1.00(基准)  3→1.08  4→1.05  5→0.90  6→0.70  8→0.50(阴天)
    float TurbAmbLoss(float turb) const {
        static const jpov::math::PiecewiseLinearFunction<double> kTurbAmb(
            std::vector<double>{2.0, 3.0, 4.0, 5.0, 6.0, 8.0},
            std::vector<double>{1.00, 1.08, 1.05, 0.90, 0.70, 0.50});
        return static_cast<float>(kTurbAmb(turb));
    }

    // 天光色温曲线（太阳仰角° → 天光色温 K）。AmbientColor / AmbientTricolor 共用同一真相，
    // 避免两条色温曲线分叉。锚点见下方 AmbientColor 注释。
    static float SkyAmbientTempK(float elev_deg) {
        static const jpov::math::PiecewiseLinearFunction<double> kSkyTempCurve(
            std::vector<double>{-18.0, -12.0, -6.0, -3.0, 0.0, 5.0, 12.0, 20.0, 30.0, 45.0, 60.0, 90.0},
            std::vector<double>{2150.0, 2600.0, 3050.0, 3275.0, 3500.0, 4139.0, 5033.0, 6056.0, 7333.0, 9250.0, 11167.0, 15000.0});
        return static_cast<float>(kSkyTempCurve(elev_deg));
    }

    // 环境光颜色（AmbientLight::color）——天光平均色。
    // 正午晴天天空偏蓝（高色温 ~15000K）；黄昏太阳低，散射光转橙（低色温）；
    // 太阳落山后继续转深橙（暮光）。与 SunDirectionalColor 用同一套色温曲线
    // （ColorTempToLinear），但色温映射区间不同（天光比太阳盘冷/蓝）。
    //
    // 色温锚点（太阳仰角° → 天光色温 K）：
    //   90→15000  60→11167  45→9250  30→7333  20→6056  12→5033
    //   5→4140  0→3500  -3→3275  -6→3050  -12→2600  -18→2150
    // 仰角 >90° 夹断到 15000K；< -18° 夹断到 2150K。
    //
    // turbidity 影响：浊度大（霾/烟雾）→ 大气散射更强 → 蓝天发白、饱和度下降，
    // 故把天光色往中性灰白插值。雾度系数 clamp((turb-2)/6)∈[0,1]（turb=2 晴→0，
    // turb=8 重霾→1），插值限幅 0.6（不完全变白，保留底色）。
    //
    // ── 夜色叠加 ──
    // 太阳落到地平线以下后，天光不再是“被照亮的散射体”（暮色橙是大气散射的
    // 残留），而是**气辉 + 星光 + 城市光污染**的底色——即 night_zenith / night_
    // horizon 两色。故 AmbientColor 在暮色（Preetham 色温曲线）与夜色底色之间
    // 按**天黑程度**插值，使环境光色调与天空背景一致。
    //
    // 权重：用与 shader 完全相同的 daylight 因子 clamp((sun_y-0.03)/0.10,0,1)
    // （0=夜 1=日），保证「天色」与「环境光色」是同一个过渡。夜色端取 night_zenith
    // 与 night_horizon 的平均（环境光是整个上半球的平均入射，不是单一方向）。
    // 插值只改**色调**，亮度由 AmbientIntensity 单独管。
    Color AmbientColor() const {
        const Vec3f d = sun_dir.Unit();
        const float sun_y = std::clamp(d.y(), -1.0f, 1.0f);
        const float elev_deg = std::asin(sun_y) *
                               (180.0f / static_cast<float>(M_PI));
        const float temp = SkyAmbientTempK(elev_deg);
        const Color tint = ColorTempToLinear(temp);
        // 浊度 → 雾度系数：turb=2 晴无雾，turb=8 重霾趋向发白。
        const float haze = std::clamp((turbidity - 2.0f) / 6.0f, 0.0f, 1.0f) * 0.6f;
        const Color white = {0.9f, 0.9f, 0.9f, 1.0f};
        // 暮色/日光色（太阳能端）。先记下**未染色**的三通道均值当亮度量级参考，
        // 再乘 daylight_season —— 让季节偏色不经由下面夜色端的 scale 泄漏到夜里。
        const Color twilight{
            tint.r * (1.0f - haze) + white.r * haze,
            tint.g * (1.0f - haze) + white.g * haze,
            tint.b * (1.0f - haze) + white.b * haze,
            1.0f,
        };
        const float lum = (twilight.r + twilight.g + twilight.b) / 3.0f;
        Color c{twilight.r * daylight_season.r * DaylightSeasonTintScale(),
                twilight.g * daylight_season.g * DaylightSeasonTintScale(),
                twilight.b * daylight_season.b * DaylightSeasonTintScale(), 1.0f};
        // ── 夜色叠加：按 daylight（与 shader 同一公式）在暮色与夜空底色间插值 ──
        // daylight=1（白天）→ 纯暮色/日光色；daylight=0（夜）→ 纯夜色底色。
        const float daylight = std::clamp((sun_y - 0.03f) / 0.10f, 0.0f, 1.0f);
        if (daylight < 1.0f) {
            // 夜色端 = 天顶色与地平色的平均（环境光 = 上半球平均入射）。
            const Color night_avg{
                (night_zenith_color.r + night_horizon_color.r) * 0.5f,
                (night_zenith_color.g + night_horizon_color.g) * 0.5f,
                (night_zenith_color.b + night_horizon_color.b) * 0.5f,
                1.0f,
            };
            // 把夜色当“颜色”（单位尺度），再乘回当前天光的**总亮度量级**，
            // 保证插值只改色调、不改变三通道之和的尺度感。
            const float night_lum = (night_avg.r + night_avg.g + night_avg.b) / 3.0f;
            const float scale = (night_lum > 1.0e-6f) ? (lum / night_lum) : 1.0f;
            const Color night_tinted{night_avg.r * scale, night_avg.g * scale,
                                     night_avg.b * scale, 1.0f};
            c.r = night_tinted.r * (1.0f - daylight) + c.r * daylight;
            c.g = night_tinted.g * (1.0f - daylight) + c.g * daylight;
            c.b = night_tinted.b * (1.0f - daylight) + c.b * daylight;
        }
        // 夜色端不再乘任何 season：气辉/星光/城市光污染不是散射日光，
        // 与夜色天空（shader 里同样不染）保持同源。
        return c;
    }

    // ── 三色环境光推导（2026-09-28 新增，与 AmbientColor 独立并行）──
    //
    // 返回 [0]=天(天顶) / [1]=天际线(地平) / [2]=地 三个 Color（此即渲染侧的语义顺序）。
    // 与单色 AmbientColor() **并列且独立**：单色版语义/数值不变，本函数是它的三色版。
    //
    // 推导与 AmbientColor 共用同一条时间轴（昼夜 daylight / 浊度 haze / 季节 daylight_season）：
    //   · 天(天顶)：色温在曲线基础上抬冷（*1.4，夹断到 25000K）——清空天顶更深蓝，
    //     与地平拉开色差（不能夹到曲线冷端 15000K，否则正午两者相等、无梯度）；霾化减半；
    //   · 天际线(地平)：现 AmbientColor 的那条色（暖端），霾化全量（近地更浊更白）；
    //   · 地(地面)：地平结果 × kGroundReflect（0.35）——地面反射光，比天空暗但不死黑。
    //     注：**不直接用 sky.ground_color**（那是天空渲染的下半球填色，接近纯黑，
    //     当 ambient 底会把朝下面打到黢黑，失去“兜底”意义）。
    // 夜晚天/地平取 night_zenith_color / night_horizon_color，按同一 daylight 因子（与 shader /
    //   AmbientColor 同源）插值；季节只染白天端。
    //   地面始终 = 地平结果 × kGroundReflect（昼/夜同一规则，保持“下暗上亮”层次）。
    // ⭐ 最后一步**均值归一**：把三色的均值缩放到单色 AmbientColor() 的均值，保证三色方案的
    //   整体环境光量 = 单色（只有方向梯度在变，不漂亮/漂暗）。这一步同时搞定夜景：单色
    //   AmbientColor() 夜里把夜色按 lum/night_lum 放大到暮色量级，三色若用原始 night_*（0.01~0.05）
    //   就会脏黑——均值对齐后昼/夜整体亮度都与单色严格一致。
    std::array<Color, 3> AmbientTricolor() const {
        const Vec3f d = sun_dir.Unit();
        const float sun_y = std::clamp(d.y(), -1.0f, 1.0f);
        const float elev_deg = std::asin(sun_y) *
                               (180.0f / static_cast<float>(M_PI));
        // 浊度 → 雾度系数（与 AmbientColor 同式）。
        const float haze = std::clamp((turbidity - 2.0f) / 6.0f, 0.0f, 1.0f) * 0.6f;
        const Color white = {0.9f, 0.9f, 0.9f, 1.0f};
        const auto haze_mix = [&](const Color& c, float h) {
            return Color{c.r * (1.0f - h) + white.r * h,
                         c.g * (1.0f - h) + white.g * h,
                         c.b * (1.0f - h) + white.b * h, 1.0f};
        };
        const auto season = [&](const Color& c) {
            return Color{c.r * daylight_season.r * DaylightSeasonTintScale(),
                         c.g * daylight_season.g * DaylightSeasonTintScale(),
                         c.b * daylight_season.b * DaylightSeasonTintScale(), 1.0f};
        };

        // 地面反射比例：地面把地平方向天光的多少反射回上半球（环境光的“地”端）。
        // 0.35 是常见取值（漫射地面反射率量级），保证下半球暗但不黑。
        static constexpr float kGroundReflect = 0.35f;

        const float temp = SkyAmbientTempK(elev_deg);
        // 地平端（= AmbientColor 白天那条色）。
        const Color horizon_day = season(haze_mix(ColorTempToLinear(temp), haze));
        // 天顶端：色温抬冷（*1.4，夹断 25000K），霾化减半（高空更通透）。
        const Color zenith_day =
            season(haze_mix(ColorTempToLinear(std::min(temp * 1.4f, 25000.0f)),
                            haze * 0.5f));

        // 昼夜插值（与 shader / AmbientColor 同一 daylight 公式）。夜端直接用 night_* 原始色，
        //   其“太小”由下面的均值归一统一解决（不在这里单独缩放）。
        const float daylight = std::clamp((sun_y - 0.03f) / 0.10f, 0.0f, 1.0f);
        const auto blend = [&](const Color& day, const Color& night) {
            return Color{day.r * daylight + night.r * (1.0f - daylight),
                         day.g * daylight + night.g * (1.0f - daylight),
                         day.b * daylight + night.b * (1.0f - daylight), 1.0f};
        };
        Color zenith  = blend(zenith_day, night_zenith_color);
        Color horizon = blend(horizon_day, night_horizon_color);
        // 地 = 地平 × 反射比（昼/夜同规则；比天空暗、但不黑 ⇒ 天然兜底）。
        Color ground{horizon.r * kGroundReflect,
                     horizon.g * kGroundReflect,
                     horizon.b * kGroundReflect, 1.0f};

        // ⭐ 亮度对齐（关键）：把三色的**均值**缩放到单色 AmbientColor() 的均值，保证三色方案
        //   的“整体环境光量”与单色**完全一致**——只有方向梯度在变，不会整体漂亮/漂暗。
        //   这一步同时解决了夜景问题：单色 AmbientColor() 夜里把夜色按 lum/night_lum 归一（量级
        //   = 白天暮色量级），而三色直接用原始 night_*（只有 0.01~0.05）→ 不归一就脏黑。
        //   均值对齐后，夜/昼整体亮度与单色严格一致。
        const Color ref = AmbientColor();
        const float ref_lum = (ref.r + ref.g + ref.b) / 3.0f;
        const float trio_lum = (zenith.r + zenith.g + zenith.b +
                                horizon.r + horizon.g + horizon.b +
                                ground.r + ground.g + ground.b) / 9.0f;
        if (trio_lum > 1.0e-6f) {
            const float k = ref_lum / trio_lum;
            zenith  = {zenith.r * k, zenith.g * k, zenith.b * k, 1.0f};
            horizon = {horizon.r * k, horizon.g * k, horizon.b * k, 1.0f};
            ground  = {ground.r * k, ground.g * k, ground.b * k, 1.0f};
        }
        return {zenith, horizon, ground};
    }

};

// ── 天光构造参数（全部字段，带默认值）──
//
// 与 SkyCommand 字段**一一对应**，供 CreateSkyCommand() 的“完整版”接口一次传入
// 全部参数。用结构体而非 17 个位置参数：参数太多、同类 float 相邻极易传错位置，
// 结构体可读且可只覆盖关心的字段（其余走默认）。
//
// 各字段含义/取值域见 SkyCommand 里对应字段的注释，此处不重复。
// 默认值 = SkyCommand 的默认值（即“标准天光”）。
struct SkyParams {
    jpov::Vec3f sun_dir = jpov::Vec3f(0.0f, 1.0f, 0.0f);
    float turbidity = 2.0f;
    Color daylight_season = {1.0f, 1.0f, 1.0f, 1.0f};
    float intensity = 1.0f;
    Color ground_color = {0.05f, 0.06f, 0.08f, 1.0f};
    float sun_radius = 0.0094f;
    float sun_brightness = 2.0e5f;
    float sun_glow = 1.0f;
    float sun_set_start_angle = 10.0f;
    float sun_set_angle_ratio = 1.4f;
    Color moon_season = {1.0f, 1.0f, 1.0f, 1.0f};
    jpov::Vec3f moon_dir = jpov::Vec3f(0.0f, -1.0f, 0.0f);
    float moon_radius = 0.0094f;
    float moon_brightness = 5.0f;
    float moon_glow = 0.1f;
    float moon_set_start_angle = 10.0f;
    float moon_set_angle_ratio = 1.4f;
    Color night_zenith_color = {0.010f, 0.013f, 0.024f, 1.0f};
    Color night_horizon_color = {0.055f, 0.048f, 0.045f, 1.0f};
};

// CreateSkyCommand —— **完整版**天光构造接口：由 SkyParams 逐字段填充 SkyCommand。
//
// 语义：直接透传（无任何隐式推导/覆盖），params 的每个字段落到 sky 的同名字段。
// 需要“标准天光 + 少数几个自由度”的调用方用 CreateDefaultSkyCommand()。
inline SkyCommand CreateSkyCommand(const SkyParams& params) {
    SkyCommand sky;
    sky.sun_dir = params.sun_dir;
    sky.turbidity = params.turbidity;
    sky.daylight_season = params.daylight_season;
    sky.intensity = params.intensity;
    sky.ground_color = params.ground_color;
    sky.sun_radius = params.sun_radius;
    sky.sun_brightness = params.sun_brightness;
    sky.sun_glow = params.sun_glow;
    sky.sun_set_start_angle = params.sun_set_start_angle;
    sky.sun_set_angle_ratio = params.sun_set_angle_ratio;
    sky.moon_season = params.moon_season;
    sky.moon_dir = params.moon_dir;
    sky.moon_radius = params.moon_radius;
    sky.moon_brightness = params.moon_brightness;
    sky.moon_glow = params.moon_glow;
    sky.moon_set_start_angle = params.moon_set_start_angle;
    sky.moon_set_angle_ratio = params.moon_set_angle_ratio;
    sky.night_zenith_color = params.night_zenith_color;
    sky.night_horizon_color = params.night_horizon_color;
    return sky;
}

// CreateDefaultSkyCommand —— **简单版**天光构造接口：只暴露 4 个自由度。
//
// 四个自由度（其余参数一律走 SkyCommand 的默认值 = 标准天光）：
//   turbidity — 大气浊度（天气），典型晴天 2、重霾 8。
//   daylight_season_tint — 季节色温乘子（RGB 分量相乘，只调色不调亮），**只染太阳能
//                 通道**（日光/白天散射天光/白天 ambient）。注意这是**颜色**，不是标量；
//                 “红偏/蓝偏滑条”是查看器侧的交互设计，不属于本接口。
//   sun_dir   — 太阳方向（世界空间，y-up）。驱动天色 + 昼夜过渡。
//   moon_dir  — 月亮方向（独立输入；y<0 时月盘沉入地平线下，自然不可见）。
//
// 实现：构造一个默认 SkyParams，只覆盖这四个字段，交给完整版 CreateSkyCommand ——
// 保证“简单版”与“完整版”永远同源，不会各自漂移。
//
// Pre-condition: sun_dir / moon_dir 非零向量（方向未定义；内部会 normalize）。
inline SkyCommand CreateDefaultSkyCommand(float turbidity,
                                          const Color& daylight_season_tint,
                                          const jpov::Vec3f& sun_dir,
                                          const jpov::Vec3f& moon_dir) {
    SkyParams params;
    params.turbidity = turbidity;
    params.daylight_season = daylight_season_tint;
    params.sun_dir = sun_dir;
    params.moon_dir = moon_dir;
    return CreateSkyCommand(params);
}

// 3D 静态模型（世界空间，参与深度测试）
//
// 渲染一个已注册的 GPU mesh（见 gpumesh.h / RegisterMesh），
// 用 PBRMaterial 定义材质。base_color_tex != 0 时 baseColor 走逐像素纹理采样
//（mesh 需含 kUV + kNormal 属性，采样结果作为 GGX BRDF 的 base 色），
// 否则用 base_color 常值 fallback。
// mesh_id 为运行期由 RegisterMesh 分配的句柄。
//
// 变换约定：模型在局部空间定义，通过 center（平移）+ up/front（旋转）放置。
//   - 局部 +Y → 世界 up；局部 +Z → 世界 front；局部 +X = normalize(cross(up, front))
//   - 无缩放、不含逐物体透视；MVP = Proj * View * Model
//
// 光照：使用 GGX PBR 着色（需 mesh 含 kNormal 属性）。材质来自 material：
// baseColor 支持纹理（base_color_tex != 0，需 kUV）或常值；
// metallic/roughness/emissive/AO 各通道支持常值或纹理（见对应 *_tex 标志）。
// object_use_default_color == true 时跳过点光源（ambient-only，等价原纯色行为）。
//
// Pre-condition: mesh_id 已注册且未释放
// Pre-condition: base_color_tex == 0，或已注册且 mesh 含 kUV 属性
// Pre-condition: up、front 均非零且不平行
struct Object3DCommand {
    uint32_t mesh_id;      // 已注册的 GPU mesh 句柄
    PBRMaterial material;  // PBR 材质（常值 or 纹理通道）
    Vec3f center;          // 模型中心世界坐标（平移）
    Vec3f up;              // 局部 +Y 指向的世界方向（归一化处理）
    Vec3f front;           // 局部 +Z 指向的世界方向（归一化处理）
    float  scale = 1.0f;   // 整体缩放（先缩放顶点，再 up/front 旋转 + center 平移）

    // picking_id：该物体在 GPU color-ID 拾取中对外暴露的句柄。
    //   = 0    ：本物体**不可拾取**（不参与 picking pass，也不会被命中）。
    //   > 0    ：本物体可被拾取；拾取命中该物体时，JPOV::last_pick().picking_id
    //            回传此值。用户自行保证其唯一性（同一帧推两个相同 id 的物体，
    //            命中无法区分）。
    // 仅当 RenderCommandList::PickQuery::enabled 时才跑 picking pass；
    // 未发起查询时 picking_id 完全不产生渲染开销。
    uint32_t picking_id = 0;

    // highlight：是否为本物体绘制高亮纯色边框（方法 B：CPU 屏幕空间剪影膨胀描边）。
    //   边框颜色/线宽取全局 RenderCommandList::highlight_style（无该值时忽略）。
    //   仅当 highlight_style 有值且本物体 highlight==true 时才多画一个描边 pass；
    //   未开启高亮时零额外开销。
    bool highlight = false;
    // 本物体的风参数（可选）：**逐物体**，不是全场景一份 —— 同场景两棵树可以给
    //   不同风向/相位/强度。仅当 mesh 带 kWind（烘焙过风数据）时生效；无风数据的
    //   mesh 设了也无效。未设（默认）= 本物体零风、零开销。见 WindCommand。
    std::optional<WindCommand> wind;

    // 是否是 SSR 的**反射体**（镜面地板 / 金属球…）。为 true 时：
    //   · 属性 pass 会把它再画一遍（写视空间法线 + mask），供 SSR 用；
    //   · 合成阶段只在这些像素上替换环境镜面项。
    // 未设置 RenderCommandList::ssr 时该字段零意义（属性 pass 不跑）。
    // Pre-condition: mesh 必须带法线（kNormal）。
    bool ssr_reflector = false;
};

// 3D 静态模型的**批量实例**（世界空间，instancing）—— 同一 mesh 摆 N 份。
//
// 与 Object3DCommand 的唯一区别：摆放是**逐实例**的（每实例 center/up/front/scale），
// 一次命令 = 一次 instanced draw（N 份同 mesh）。与 SkinnedMeshCommand 的区别：**不含骨架**
//   —— 顶点直接经每实例摆放矩阵变换，无蒙皮。定位：植被（叶子卡片 / 树 × 万份）、
//   重复道具（栅栏 / 石头）等「同模型摆很多份」的静态批量。
//
// 变换约定与 Object3DCommand **完全一致**（每实例 local +Y→up、+Z→front、
//   +X = cross(up,front)、scale 先缩顶点）：v_world = center + R(up,front)·(scale·v_local)
//   （见 InstanceTransform）；渲染侧用与 DrawObject3D 同一套 BuildModelMatrix 建每实例矩阵。
//
// 单个静态实例的运行时状态（一条 InstancedObjectCommand 里的第 k 份）。
//
// 目前只有「摆放」，但**刻意包一层结构体**（而非命令里直接放 vector<InstanceTransform>）——
// 与 SkinnedInstanceState 同一考量：逐实例状态只会越加越多（植被的**风相位** / 四季着色 /
// LOD 档 / 每实例随机种子 … 都是 per-instance）。先留好这层壳，以后加字段不动接口形状。
// 摆放走 per-instance attribute(mat4)；后续 per-instance 属性各自走自己的 slot。
struct InstanceState {
    // 摆放 —— center 平移 + up/front 旋转 + scale（见 InstanceTransform）。
    InstanceTransform transform;

    // 拾取 id（逐实例，uint32）：>0 = 本实例可被拾取；拾取命中它时，
    //   JPOV::last_pick().picking_id 回传此值。0 = 不可拾取。
    //   同批各实例可给不同值（支持「点哪株是哪株」）；仅在 PickQuery.enabled 时参与拾取 pass。
    //   注意：本字段**不作为 per-instance GPU attribute 上传** —— 拾取走
    //   `render_internal_id = 本命令 base + gl_InstanceID`，再把 internal id 映射回本值（见拾取实现）。
    uint32_t picking_id = 0;

    // ---- 逐实例风参数（2026-10-27）----
    // 只在**本命令带 `wind`** 且 mesh 带 `kWind`（烘焙过关节表）时上传；否则整段不挂
    // GPU 属性、VS 整段跳过（零开销）。GPU 侧打包成两个 vec4（见
    // src/instanced/instanced_object_attrs.h）：
    //   loc11 = (wind_direction.xyz, blow_away_ratio)
    //   loc15 = (wind_phase, wind_amp_scale, wind_freq_scale, wind_gust_phase_cycles)
    // 「逐实例 × 逐命令」的分工：时间 / 阵风频率 / 湍流频率 / 吹倒指数 / 参考高度 H
    //   是**风场本身**的属性，留在 WindCommand（逐命令）；下面 6 项是「这一株怎么受风」。
    // ⚠️ 风向是**逐实例常量**（不同实例各给各的风向没问题）；约束只在**一条关节链内部**
    //   必须同一份 —— 关节链的递推只在「全链同一旋转轴」下成立（不同轴的旋转不可交换）。
    //   所以不要试图做成**逐关节**风向（那需要逐关节四元数，另一个量级）。

    // 风向（世界系**单位向量**；可带 Y 分量）。
    //   nullopt（默认）= 沿用本命令 `WindCommand::direction`（常见情形：一片林子共享
    //   同一股风，只有相位/强度逐株不同）。
    //   ⚠️ 给了就必须是单位向量（渲染端 CHECK 长度 ≈ 1，容差 1e-3）；强度请用
    //   `wind_amp_scale` 表达，**不要**用长度当强度（隐式语义）。
    //   ⚠️ 风向的 Y 分量（仰角）在本版引擎里**只影响链外湍流方向**：枢轴旋转轴
    //   `axis = normalize(up × dir)` 归一化后，倾角与倒向都与仰角无关（倒向恒沿水平分量）。
    //   详见 WindCommand::direction。
    std::optional<Vec3f> wind_direction;

    // 风吹倒伏比例。**平移**（不是角度）——角度会被关节的 soft 继承模型干扰
    //   （软枝不跟风）；平移与 soft 无关。
    //   本实例每个顶点的位移：
    //     d = blow_away_ratio × L × (L/H)^(n−1)        // n = WindCommand::blow_away_exponent
    //   L = 该顶点到 root 的父链总长度（VS 现算，静止几何 ⇒ 沿枝单调），
    //   H = 模型系包围盒高，方向 = 风向量的**水平分量**（世界系 → 模型系）。
    //   0 = 不吹（默认，零开销）；上界由调用方自定（查看器给到 0.5）。
    float blow_away_ratio = 0.0f;

    // 相位偏移（**秒**）：把本实例的整条风时间轴平移 τ —— 三角项变成 sin(2π f (t + τ))。
    //   枢轴摆动、链外湍流、阵风包络三处同时生效（同一个 τ = 「这株比那株晚/早受风」）。
    //   同 mesh 的 N 份实例给不同 τ ⇒ 整片林子不再锁相。
    //   量纲是**时间**而非「周期比例」：与关节表/逐顶点烘焙的相位场（同样是秒）一致。
    //   典型取值：一片林子在 [0, 1/基频] 内随机；0（默认）= 与命令时间同相。
    float wind_phase = 0.0f;

    // 摆幅倍数（无量纲，默认 1 = 原样）：乘在枢轴摆角与链外湍流幅度上。
    //   物理含义 = 这一株的**受风强度 / 刚度倒数**（矮壮树 0.6、细高树 1.4）。
    //   ≥0；0 = 这一株完全不摇（但仍可被 blow_away_ratio 压弯）。0 与 1 都没有哨兵语义。
    float wind_amp_scale = 1.0f;

    // 频率倍数（无量纲，默认 1 = 原样）：乘在枢轴各 level 的频率与链外湍流频率上。
    //   物理含义 = 摆动快慢（细枝抖得快）。必须 > 0（渲染端 CHECK）。
    float wind_freq_scale = 1.0f;

    // 阵风包络的相位偏移（**周期比例**，[0,1)，名字里的 cycles 就是量纲）：只加在阵风
    //   包络的相位上 `sin(2π(f_gust·t + wind_gust_phase_cycles))`，与 wind_phase 独立。
    //   ⚠️ 与 `wind_phase` **量纲不同**（那是秒、这是整周期的小数部分）—— 名字里带
    //   `_cycles` 就是为了不再靠注释区分。
    //   用途：让整片林子的阵风错峰 —— 同一时刻有的株在峰值、有的在谷值
    //   （只用 wind_phase 的话阵风与摆动绑死，全场仍会一起起伏）。
    //   0（默认）= 与命令的阵风相位一致；取值按周期比例取小数部分（1.0 等价于 0）。
    float wind_gust_phase_cycles = 0.0f;

    // ---- 逐实例 base tint 调色板（可选）----
    // 与 `PBRMaterial::base_tint` 同构（enable + 2×RGB），但**逐实例**：同一批实例可各用
    // 不同颜色（植被四季 / 人群衣服分色）。
    //   · enabled=false（默认）= 本实例不做 tint 乘法（即使 mesh 有 kBaseTint id）；
    //   · enabled=true 时，mesh 的逐顶点 id 1/2 分别乘 color[0]/color[1]；id 0 不受影响。
    //   · 颜色分量按 [0,1] 处理（渲染端 clamp；见 instance_buffer.h / attrs 注释）。
    // ⚠️ 只有 mesh 带 `kBaseTint` 逐顶点 id 时才有效；本字段不改变几何/其它 PBR 通道。
    BaseTint base_tint;
};

// Pre-condition: mesh_id 已注册未释放；instances 非空（空 = 不画）。
// Pre-condition: base_color_tex == 0，或已注册且 mesh 含 kUV 属性。
// ⚠️ 同批共享同一 mesh_id（GL 顶点几何绑在 VAO 全体共享，不能在一次 instanced draw 里
//    per-instance 换几何）；换模型 = 另发一个 InstancedObjectCommand。
struct InstancedObjectCommand {
    uint32_t mesh_id;      // 已注册的 GPU mesh 句柄（全批共享）
    PBRMaterial material;  // 该网格的 PBR 材质（同 Object3DCommand.material 语义）
    std::vector<InstanceState> instances;  // 每实例一份状态（摆放 + 拾取 id + 风参数）
    // 高亮：**整批**是否绘制高亮描边（per-command，非逐实例）。
    //   要单独高亮某几株 → 调用方把它们拆成另一条命令（额外一次 draw call，成本可见）。
    bool highlight = false;
    // 植被风（逐命令）：本批共享的**风场**（时间 / 阵风频率 / 湍流频率 / 吹倒指数 /
    //   参考高度）。`direction` 是逐实例风向的**默认值**（实例没给 wind_direction 时用它）。
    //   逐实例的相位 / 摆幅 / 频率 / 阵风相位 / 风向 / 吹倒比例见 InstanceState。
    //   无值 = 整条命令不吹风（VS 整段跳过，零开销）。
    std::optional<WindCommand> wind;
};

// 3D 骨架蒙皮模型（世界空间，instancing 批）
//
// 一批「同一种骨架 + 同 rest mesh」的实例，共用一份蒙皮几何 —— 对应架构文档
// docs/jpov_crowd_instancing_arch.md §6.2-B 骨骼动画纹理：把若干 pose(单帧静态位姿)解算成
// 每骨架每关节**对偶四元数**（蒙皮变换的实部 q + 对偶部 t，见 geom/math/dual_quat.h）后平铺
// 进一张 RGBA **pose atlas**，实例送 {pose_a, pose_b, ratio}，
// 蒙皮 VS 取这两个 pose 在四元数空间插值 + 保留 4-bone 蒙皮（顶点 4-bone 权重来自 VBO loc3/4，见
// gpumesh.h）。一命令 = 一次 instanced draw（千人压 draw-call，是本子系统的核心诉求）。
//
// 资源边界：CPU 侧描述在 interface/skeleton_types.h（SkeletonType / SkeletonPose /
// SkinnedInstanceState）；pose 平铺上 GPU 的骨骼动画纹理由 src/skeleton/skeleton_manager.h
// 的 SkeletonManager 持有。渲染时 shadow/picking/highlight 对该批用与主 pass 同一套蒙皮
// 查表，保证“身体动、影/拾取对得上”（避免幽灵错位）。
//
// ⚠️ 同批需共享同一 mesh_id：OpenGL 顶点几何绑定在 VAO 全体共享，不能在一个 instanced
// draw 里 per-instance 换几何。换“部位网格 / 装备”= 另发一个 SkinnedMeshCommand（同
// skeleton，别的 mesh_id）；肉体高/低模 = 各自一次 SkinnedMeshCommand（仍都是 batch）。
//
// S0：每个实例在两 pose 间插值（或 pose_a==pose_b 纯静态）。pose_atlas 平铺上传 + instanced
// divisor 查表蒙皮 = S0 的一个实现里程碑（见 skeleton_types.h / SkeletonManager 的 TODO）。
// “播放/推进 pose 对”由用户维护，JPOV 不管时间轴（见 SkinnedInstanceState）。
// Pre-condition: mesh_id / skeleton_id 均已注册且未释放；instances 大小 >= 1（空＝不画）。
struct SkinnedMeshCommand {
    uint32_t mesh_id;        // rest mesh（reuse GPUMesh：loc0=pos, loc3=joints, loc4=weights）
    uint32_t skeleton_id;    // 该骨架(一种 SkeletonType）在 renderer 的句柄（含逆绑定+pose atlas），
                             // 由 renderer 经 IdAllocator 分配；0 = 无效（实现应 JPOV_LOG_FATAL()/忽略）。
    std::vector<SkinnedInstanceState> instances;  // 这批实例。每实例 {pose_a,pose_b,ratio} 在
                             // SkinnedInstanceState(见 skeleton_types.h)，pose 须同属 skeleton_id。
                             // 若 rest mesh 带 kRelax，实例还可给 pos_lag / partial_rotations_lag（LAG）。
                             // 逐实例 tint 走 `SkinnedInstanceState::base_tint`（不看 material.base_tint）。
    PBRMaterial material;    // 该蒙皮网格的材质（同 Object3DCommand.material 语义；M1 用于
                             // 带 baseColor 纹理等的贴图蒙皮渲染）。
    // 高亮：**整批**是否绘制高亮描边（per-command，非逐实例）。语义同 Object3DCommand.highlight。
    bool highlight = false;
    // 是否是 SSR 的反射体（2026-10-31）：蒙皮网格也能被屏幕空间反射（曲面镜面测试用）。
    // 为 true 时属性 pass 会把它再画一遍（视空间法线 + mask），合成层才在这些像素上叠 SSR。
    bool ssr_reflector = false;
};

// 高亮纯色边框的全局样式（全场景统一）。
// 当前实现（**纯 GPU**，2026-10-10 起，取代更早的 CPU 读回方案）：三大 3D renderer 各写一张
//   「被高亮物体」掩膜（关深度 ⇒ 取**含遮挡的外包络**），再一个全屏 pass 对掩膜做
//   `(2·outline_px+1)²` 的**方形膨胀**、连同「⊖ 自身（掩膜）」得**边缘环**，混合叠回原图。
//   边框为**恒定像素宽**，不随物体大小/远近变化，且**无 CPU 读回**（无 glReadPixels 同步）。
// ==================== 广告牌粒子命令 ====================

// 一批广告牌粒子（世界空间）——「主角火」等多发射器分层的渲染载体。
//
// 与 object3d/skinned_mesh 的区别：粒子**不做逐帧模拟**（模拟在调用方：
// src/particles/particle_system.h 产出 ParticleInstance），本命令只描述「这批已解算
// 好的面片怎么画」。因此一个发射器 = 一条命令（层间顺序 = 命令顺序）。
//
// 渲染：单次 instanced draw（VS 里 gl_VertexID 生成面片四角），走独立粒子 pass
//（不透明 3D 之后），自带混合/深度状态。见 src/particles/particle_renderer.h，
// 设计 docs/jpov_particle_fire_design.md。
//
// 分工约定（Danis）：环境雾/烟/远火 → fog（froxel）；主角燃料火 → 本命令。
struct ParticleRenderCommand {
    std::vector<ParticleInstance> particles;  // 本批实例（非空才画）

    // ---- 渲染设置（整批共享）----
    uint32_t texture_id = 0;      // flipbook 纹理（TextureManager id；0 = 纯色不加纹理）
    int  tiles_x = 1;             // flipbook 网格列（flipbook=true 时 >= 1）
    int  tiles_y = 1;             // flipbook 网格行
    bool flipbook = false;        // 是否按帧号裁 UV
    bool frame_blend = true;      // 相邻帧交叉混合（减逐帧卡顿/突变；flipbook 有效）
    jpov::AlignMode align = AlignMode::kVertical;   // 广告牌朝向调制
    bool stretched = false;       // 沿速度拉伸（align=kVelocity 时有意义）
    float stretch_scale = 1.0f;   // 拉伸系数（每 m/s）

    // 这一层是**发光介质**（true，默认）还是**吸收介质**（false）：
    //   true  = 贡献 col.rgb·col.a 写进**加法集**（求和）：不参与覆盖率、不遮挡背景，
    //           多层叠加线性变亮 —— 火/火星/爆炸/魔法光该走这条（物理上它们是发射体）。
    //   false = 走覆盖集（WBO）：加权平均色 + 1−Π(1−α) 覆盖率，会遮挡背景 ——
    //           烟/尘/雾该走这条（物理上它们是吸收/散射体，不发光）。
    // 一句话：**发光体求和，吸收体求覆盖**。默认 true 是因为粒子命令的常见用途是火；
    // 画烟请显式置 false，否则烟会变成"不遮挡背景的发光霾"。
    bool emissive = true;

    // 软深度（soft particles）：nullopt = **关闭**，退回「离遮挡物 2cm 就硬切」的旧判据
    //（与引入本字段前的像素完全一致，可用于 A/B）；有值时启用，值为**淡出过渡距离**。
    //
    // 语义：FS 取该片元到不透明场景的**视空间**距离 d = scene_z − z（米）；
    //   d <= 0        → 完全被遮挡，丢弃；
    //   0 < d < 值    → alpha *= d / 值（线性淡出，消除粒子与几何相交处的硬切边）；
    //   d >= 值       → 不衰减。
    //
    // 为什么放在 render 侧而不是调用方：衰减必须发生在 WBO 的权重/覆盖率**写入之前**
    //（每片元衰减 ⇒ `1−Π(1−a)` 的解析才正确），调用方拿不到片元级信息。
    // Pre-condition: 有值时必须 > 0（0 或负数无意义 —— 想关闭请置 nullopt）。
    std::optional<float> soft_depth_m;
};

// ==================== 高亮风格 ====================

struct HighlightStyle {
    Color color = {1.0f, 0.85f, 0.3f, 1.0f};  // 边框颜色（金黄，经统一 tone map）

    // 边框宽度：屏幕空间**像素**（恒定线宽，不随物体大小/远近变化）。
    //   实现：对高亮掩膜做 `(2·outline_px+1)²` 方形膨胀，再减自身掩膜 = 边缘环。
    //   例：outline_px = 2 → 边框约 2 像素宽（上下左右各伸 2 像素）。
    // 取代旧的“模型空间放大副本”方案（旧式边框为相对缩放、近大远小、
    // 大物体边框粗；且对细长/复杂网格会走形）。
    // Pre-condition: outline_px > 0
    int outline_px = 2;
};

// 拾取查询：用户在下帧声明“我想拾取渲染分辨率上的这个屏幕点”。
// 当 enabled=true 时，Renderer 在 Render() 内对**所有 picking_id>0** 的物体
// 跑一个 color-ID pass + 读回，结果写入 JPOV::last_pick()（供下帧 OneIteration 读取）。
// enabled=false（默认）时不跑任何额外 pass，零开销。
struct PickQuery {
    // 是否发起本次拾取查询。false = 不跑 picking pass（零成本）。
    bool enabled = false;

    // screen_x, screen_y：被拾取的屏幕像素坐标。
    // ⚠️ 语义为 **窗口（Window）像素坐标**，原点在窗口左上角（x→右，y→下），
    //    与 InputSnapshot::mouse_x/mouse_y 同一坐标系，便于鼠标投影直接传入。
    //    渲染分辨率与窗口尺寸不同时，由 Renderer 内部映射到 3D FBO 的像素。
    float screen_x = 0.0f;
    float screen_y = 0.0f;
};

// ─────────────────────────────────────────────────────────────────────────
// 云层（**产品接口**）：一种体积介质，走 WBO 透明累积 + 合成器
// ─────────────────────────────────────────────────────────────────────────
//
// 与 `ParticleCloudCommand`（实验接口）的关系：那份是"我自己摆粒子"的调试口，
// 会保留；**产品调用方只用这一份** —— 说清"云在哪、多厚、多实、风多大"，
// 布局（几个团、多大、怎么拼）由渲染侧的建筑器决定。
//
// ## 物理模型
//
// 介质只有两个自由度（其余都是等价表达）：
//   σ_t  消光系数（1/m）        σ_t = σ_s + σ_a
//   A    单散射反照率            σ_s = A·σ_t，σ_a = (1−A)·σ_t     （云 ≈ 0.999~1.0）
// 再加一个相函数各向异性 g（HG，云的强前向散射 = 银边）。
//
// 沿视线的辐射传输（单次散射 + 多次散射近似）：
//   L = ∫ σ_s·[p(θ)·E_sun·T_sun(s) + p_amb·E_amb]·T(s)·D(s) ds
//   T(s) = exp(−∫₀^s σ_t·ρ ds′)，  ρ ∈ [0,1] = 归一化密度（几何 × 形态 × 噪声）
//   D(s) = 深度门（见下）、T_sun = 太阳方向的光学厚度（BSM 或逐点）
// 多次散射用 3 阶 "octave" 近似（每阶 ×0.55 衰减 + 再散射），它决定云内部"透不透"。
//
// ## 为什么这几个量是"物理量"而不是旋钮
//   · σ_t：云有多实（典型积云 0.02~0.05/m；卷云 0.004~0.012/m）
//   · A：  吸收多少（纯水滴 ≈ 1.0；带沙尘/污染云降到 0.99）
//   · g：  前向散射（0.8~0.9；g 越大银边越锐）
//   · coverage / altitude / thickness：**几何**（云在哪、多大一片、多厚）
//   · erosion / feature_scale / verticality：**形态语言**（花椰菜/丝缕/塔），
//        不是物理量，但它们决定"密度场长什么样"，所以必须在这里暴露。
//
// ## 深度（云与山不能硬边）
// 云和不透明几何的交界必须是**软的**：在 z_op ± w 内把密度连续融掉，
//   w = max(soft_depth_m, 0.4% × z_op)   ← 大约 2~4 px
// 逐**采样**施加（不是最后 alpha 一刀切），这样"云压在山上"是一条柔和融合带，
// 而不是深度裁剪切出来的直线。t > z_op + w 的采样直接丢弃。
//
// ## 近场（穿云不许穿帮）
// 相机贴近云面时把颜色推向单次散射的渐近色、alpha → 1（**白化**）：
//   d_surface < near_fade_m     开始过渡
//   d_surface < near_whiteout_m 完全白化
// 不能"淡成透明"——那会在相机周围留一个随镜头移动的球形空洞，比穿帮更假。
//
// ## 排序与合成
// 云是**普通透明层**：代表深度 = Σ(t·α)/Σα，交给合成器按深度排序（不能像水皮
// 那样钉死最前——水皮必然是最近的界面，云不是）。
// 层上限 4（`kMaxTransparentLayers`）：粒子 / 条带 / 水皮 / **云** 正好占满。
// SSR（不透明与水面）都以 HDR 颜色为源 ⇒ 云层需要在 `opaque → SSR` 之间先
// 预合成进 HDR（见设计文档）；本接口不暴露这个时序，由渲染侧决定。

// 云的"型"：只给**默认倾向**（厚度/垂直比/侵蚀/消光），字段可逐项覆盖。
// 与 UE5 体积云的 4 个 height profile 同构。
enum class CloudType : int {
    kCumulus = 0,        // 积云：平底圆顶、厚、边缘花椰菜
    kStratocumulus = 1,  // 层积云：扁片成海、顶部波浪
    kAltocumulus = 2,    // 高积云：中等厚度、带状
    kCirrus = 3,         // 卷云：极薄、丝缕（各向异性）
};

// 一层的介质（物理量）。
struct CloudMedium {
    // 消光系数 σ_t（1/m）。云 0.02~0.05；卷云 0.004~0.012。
    // > 0 由 Renderer CHECK 拦住（0 会让整层"不存在"，要关请用 enabled=false）。
    float extinction_1pm = 0.030f;
    // 单散射反照率 A ∈ (0,1]。纯水滴 ≈ 1.0（吸收可忽略）。
    float single_scattering_albedo = 0.999f;
    // HG 各向异性 g ∈ (−1,1)：0.8~0.9 = 强前向（银边）；负值 = 后向瓣。
    float phase_g = 0.85f;
    float phase_g_back = -0.25f;   // 双瓣 HG 的后向瓣（0 = 单瓣）
    // 密度倍率（乘在 ρ 上）。1 = 用形态给的密度；<1 更透（卷云）。
    float density = 1.0f;
};

// 一层云：几何 + 介质 + 形态 + 风 + 近场。
struct CloudLayer {
    // ── 几何（世界空间，y-up）──
    CloudType type = CloudType::kStratocumulus;
    float altitude_m = 2000.0f;    // 云底（凝结高度）
    float thickness_m = 500.0f;    // 层厚
    // 云量 0..1：**世界占地面积比**（不是画面白度）。0.3 稀疏 / 0.8 铺满。
    float coverage = 0.55f;

    // ── 介质 ──
    CloudMedium medium;

    // ── 形态（决定密度场，不是物理量）──
    float feature_scale_m = 900.0f;  // 单个云团的特征半宽
    float erosion = 0.70f;           // 0..1 侵蚀（花椰菜程度 / 边缘碎度）
    float verticality = 0.45f;       // 高宽比：0.1 扁盘 … 0.9 塔
    float brightness = 1.35f;        // 曝光补偿（受光面整体亮度）

    // ── 风（吹向；层间可以不同 = 云海的高低层剪切）──
    float wind_speed_ms = 9.0f;
    float wind_dir_deg = 90.0f;      // 0 = +x，90 = +z
    // 噪声各向异性：>1 沿风向拉长（卷云 3~6；其它 1）。
    float aniso = 1.0f;

    // ── 近场（穿云）──
    // 到云面距离 < near_fade_m 开始白化，< near_whiteout_m 完全白化（=1）。
    float near_fade_m = 400.0f;
    float near_whiteout_m = 120.0f;

    // ── 场的范围（场景摆放；不是介质属性）──
    float field_radius_m = 16000.0f;   // 铺到多远
    float field_azimuth_deg = 0.0f;    // 场中心方位（0 = +x）
    float field_spread_deg = 360.0f;   // 方位张角（360 = 全向）
};

// 一帧的云（可多层：低层甲板 + 高层薄云）。
struct CloudCommand {
    std::vector<CloudLayer> layers;
    bool enabled = true;             // false = 整条命令跳过（零开销）

    // 软深度：与不透明面的过渡宽度（米）。0 = 关闭（硬切，仅调试用）。
    // 实际宽度 = max(本值, 0.4% × z_op)，逐米随距离放大。
    float soft_depth_m = 20.0f;

    // 本帧的动画时间（秒）。由宿主从 FrameTime::elapsed_seconds 填。
    // **不是美术旋钮**：它只驱动风的平流（云盒按 wind_speed × time_s 滚动）。
    // 放在命令里而不是渲染器成员里：RenderCommandList 是自包含快照，
    // 录下来回放时时间序列必须同源；否则暂停/重放时云会瞬移。
    double time_s = 0.0;

    // 远场裁剪（米）：超过这个距离的云直接不画（逃逸地平线的雾霾由介质/雾负责）。
    float max_distance_m = 60000.0f;

    // 质量档（只影响成本，不改变物理语义）。
    // 质量档：`view_steps` 是"视线采样数"的请求值；云盒 march 按其 1/4 执行
    //（盒内是连续场，4 倍步长仍收敛，省下来的预算留给像素细节）。
    int  view_steps = 96;
    // 光空间阴影（BSM）。**当前版本尚未实现**：设为 true 会打一次 warning 并忽略，
    // 不静默假装生效。见 docs/jpov_cloud_pass_design.md。
    bool bsm = false;

    uint32_t seed = 0;               // 布局噪声种子（可复现）
};

// 一次拾取查询的结果（渲染时经 color-ID pass + glReadPixels 得到，
// 落在 JPOV::last_pick()，供用户下帧 OneIteration 读取）。
struct PickResult {
    // 是否命中任何物体（落到某个 picking_id>0 的物体表面上）。
    // false = 命中背景/空（该屏幕点没有可拾取物体）。
    bool hit = false;

    // 命中物体的 picking_id（与触发该物体的 Object3DCommand::picking_id 一致）。
    // hit==false 时此值为 0（背景）。
    uint32_t picking_id = 0;
};

// ---- 拾取 internal id 分区（三大 3D 渲染器各占一段）----
// 拾取 pass 写进 pick FBO 的不是用户的 picking_id，而是「本 draw call 的 base + 实例序号」
// （= render_internal_id，致密、从 0 起累计）；CPU 侧维护 internal id → 用户 uint32 的映射表。
// 三大 renderer（object3d / 蒙皮 / 实例）**共享同一张 pick FBO**，故各占一段不重叠的 id 区间
// （base 分区）以免冲突。每段 2^20 ≈ 100 万（draw call/实例总数上限，超出实现应报错）。
// 3 段合计 3·2^20 < 2^24，恰好塞进 pick FS 的 RGB 三字节编码。
// 查询：读回 render_internal_id → (id >> kPickIdSegmentBits) 选段 → (id & (size-1)) 查该段表。
inline constexpr uint32_t kPickIdSegmentBits = 20;
inline constexpr uint32_t kPickIdSegmentSize = 1u << kPickIdSegmentBits;  // 1,048,576
inline constexpr uint32_t kPickIdBaseObject3D  = 0u * kPickIdSegmentSize;
inline constexpr uint32_t kPickIdBaseSkinned   = 1u * kPickIdSegmentSize;
inline constexpr uint32_t kPickIdBaseInstanced = 2u * kPickIdSegmentSize;
inline constexpr uint32_t kPickIdMax = 3u * kPickIdSegmentSize;
static_assert(kPickIdMax <= (1u << 24),
              "拾取 internal id 必须能塞进 RGB 三字节（<= 2^24）");

// ==================== 渲染指令列表 ====================

// 帧级输出：有序的绘制指令集合
//
// 不同的命令类型分别存储在各自的 vector 中，
// order 队列声明绘制顺序（先 3D 后 2D，画家算法）。
//
// 渲染顺序：
//   1. 所有 3D 指令（按 order 顺序，由深度测试自动处理遮挡）
//   2. 所有 2D 指令（按 order 顺序，后画覆先画，无深度测试）
struct RenderCommandList {
    // 各类命令的存储池
    std::vector<Polyline2DCommand> polyline2d;
    std::vector<Rect2DCommand> rect2d;
    std::vector<Circle2DCommand> circle2d;
    std::vector<Text2DCommand> text2d;
    std::vector<Line3DCommand> line3d;
    std::vector<Triangle3DCommand> triangle3d;
    std::vector<Strip3DCommand> strip3d;
    std::vector<Text3DCommand> text3d;
    std::vector<RoundRect2DCommand> roundrect2d;
    std::vector<FillRect2DCommand> fillrect2d;
    std::vector<Strip2DCommand> strip2d;
    std::vector<Arc2DCommand> arc2d;
    std::vector<Image2DCommand> image2d;
    std::vector<Plate2DCommand> plate2d;
    std::vector<Object3DCommand> object3d;
    // 3D 静态批量实例命令（世界空间, instancing）。存一批 per-instance 摆放，渲染时归成一次
    // instanced draw。同 mesh 才能同批（见 InstancedObjectCommand）。
    std::vector<InstancedObjectCommand> instanced_object;
    // 3D 骨架蒙皮批量实例命令（世界空间, instancing）。存一批 per-instance，渲染时归成一次次
    // instanced draw。每命令引用的 skeleton_id 由 renderer 注册（含逆绑定+pose atlas 的资源对象
    // SkeletonManager）时经 IdAllocator 分配。
    std::vector<SkinnedMeshCommand> skinned_mesh;

    // 广告牌粒子批（世界空间）。每条命令 = 一层火（多发射器分层 = 多条命令）。
    // 在**不透明 3D 之后**由独立粒子 pass 渲染（自带混合/深度/排序）。见 ParticleRenderCommand。
    std::vector<ParticleRenderCommand> particles;

    // 半透明条带批（世界空间）。每条命令 = 一批「同材质」条带，**一次 draw call**。
    // 在体积火之后、远景雾之前渲染：写 1× WBO 覆盖集再 over 合成进 HDR。
    // 见 docs/jpov_strip3d_translucent_design.md。
    //
    // 两种采样数各一条队列，**不是一个队列 + 变体**：
    //   * 数据类型（Strip16 / Strip4）与命令（DrawStrip16Batch / DrawStrip4Batch）在接口处
    //     就分开，传错在编译期就报；渲染器内部按各自的拓扑批量上传 + 一次 draw。
    //   * 两条队列之间**顺序无意义**：覆盖集是 accum 加 / reveal 乘，加法集是纯求和，
    //     集合内部本来就与顺序无关（见 strip_types.h 的 StripBlend 说明）。
    std::vector<TranslucentStrip4Batch> translucent_strip4s;      // 4  采样点（8 顶点/条）
    std::vector<TranslucentStrip8Batch> translucent_strip8s;      // 8  采样点（16 顶点/条）
    std::vector<TranslucentStrip16Batch> translucent_strips;      // 16 采样点（32 顶点/条）
    std::vector<TranslucentStrip32Batch> translucent_strip32s;    // 32 采样点（64 顶点/条）
    // TODO(2026-09-06): 若按 body slot 把肉体/装备拆多份 mesh → 每份一个 SkinnedMeshCommand
    //    即可（同 mesh 才能同批 instancing）；该池只在此层存“同 mesh+skeleton 批”。
    //    高/低模 LOD 各一份 mesh=各一份命令(still 一次 batch instanced draw)，归用户可见性层切。

    // 绘制顺序队列：(类型, 索引)
    // 例如 order[0] = {kPolyline2D, 0} 表示先绘制 polyline2d 中的第 0 条
    // order[1] = {kText2D, 2} 表示再绘制 text2d 中的第 2 条
    std::vector<std::pair<DrawCommandType, int>> order;

    // 点光源列表（世界空间）。
    // 每帧可设置 0~N 个点光源，渲染时按 GGX PBR 模型计算光照。
    // 空列表时无光照效果（物体呈纯黑，仅 ambient 项可见）。
    //
    // 光源数量上限：255 个（仅前 255 个生效，超出部分静默忽略，
    // 渲染器会 LOG 一条 warning）。这是 tile 纹理 uint8 编码的硬限制。
    //
    // 渲染采用 CPU 端 tile culling（16×16 像素 tile，每个 tile 最多结算
    // 16 个影响最大的光源，先到先得按本列表顺序）；每个 fragment 只遍历
    // 本 tile 命中的光源，而非全部光源。因此请按重要性（从高到低）排列
    // 本列表，靠前的光源优先被选中。
    //
    // culling 是保守近似而非精确裁剪：光源 linear_radius 覆盖的球体被
    // 投影到屏幕做 tile 标记；当光源球跨越相机或在临界位置时，会保守地
    // 让该光源覆盖更大范围（甚至全屏）以保证不漏光。因此“某 light 影响
    // 某 tile”是保守判定，可能比实际影响范围更宽。
    std::vector<PointLight> point_lights;

    // 点状雾体列表（世界空间）。走 Fog 体积管线（froxel 屏幕空间摊销）。
    // 每帧可设置 0~N 个；空列表时 Fog pass 零开销跳过。
    std::vector<PointFog> point_fogs;

    // Fog 管线参数（相位 / 增益）。未设置时用默认值。仅在 point_fogs 非空时生效。
    std::optional<FogParams> fog;

    // 全局平行光（太阳）。未设置时无方向光（不产生直射高光与影子）。
    // 有值时 Renderer 额外做一次正交 shadow pass，PBR shader 采样阴影贴图
    // 并对直射光施加阴影因子。
    std::optional<DirectionalLight> sun;

    // 阴影 PCF 采样核（每帧可切；不改变 shadow map 几何/FBO）。无 sun 时不生效。
    // 默认 = 黄金角螺旋 N=12 / R=2 纹素（见 ShadowPcfConfig）。切到
    // ShadowPcfConfig::Mode::kGrid 即退回原固定 3×3 PCF，用于 A/B 对比。
    ShadowPcfConfig shadow_pcf;

    // 全局环境光。未设置时使用默认值（中性灰白 × 0.4），后续可由 SkyCommand
    // 自动推导。有值时按用户给定的颜色/强度照亮物体背阳面（无方向、无影子）。
    std::optional<AmbientLight> ambient;

    // 环境镜面反射（IBL specular）：未设置时**零开销零回归**（不渲 cubemap、
    // shader 里 uEnvEnabled=0 直接返回 0）。设置后所有 PBR 材质（静态 / 实例 / 蒙皮）
    // 默认消费天光 —— 见 EnvSpecular 与 docs/jpov_env_specular_design.md。
    // Pre-condition: 设置时必须同时设置 sky（否则 Renderer JPOV_LOG_FATAL()）。
    std::optional<EnvSpecular> env_specular;

    // 屏幕空间反射（SSR）：有值且 enabled 时，在不透明 3D 之后、半透明之前插入
    //   「属性 pass → 降采样 → SSR → 合成」四步，用屏幕数据替换环境镜面项。
    // 未设置 / enabled=false ⇒ 一次都不跑，零开销零回归。
    // Pre-condition: 必须同时设置 env_specular（合成要重算并替换那一项）。
    std::optional<SsrConfig> ssr;

    // 天球背景。有值时在 3D 物体之前绘制 HDR 环境贴图作为背景，
    // 姿态由 sun.direction 定死（无 sun 时用 HDRI 原方向）。
    std::optional<SkyCommand> sky;

    // 云层（**产品接口**）：体积介质，走 WBO 透明累积 + 合成器。
    // 只说"云在哪/多厚/多实/风多大"，布局由渲染侧决定。未设置 = 零开销。
    // ⚠️ 接口先行：渲染侧在下一个 PR 接入（现在设了只会打一条 warning）。
    std::optional<CloudCommand> cloud;

    // 水体（介质）。有值且 medium.enabled 时，合成趟（与雾同一个）沿视线积分
    // 「吸收 + 注入」。未设置 / enabled=false ⇒ 合成趟不因它而跑，零开销零回归。
    // Pre-condition: tone_mapping = true（需要 HDR + MRT#1 场景深度）。
    std::optional<WaterCommand> water;

    // Object3D 跳过点光源（默认 false）。
    // 为 true 时跳过 tile lighting，走 ambient-only PBR 着色（等价原纯色路径）；
    // 为 false 时使用完整 GGX PBR 光照（需 mesh 含 kNormal）。
    bool object_use_default_color = false;

    // Object3D 点光源 tile culling 开关（默认 true = 开启）。
    //   true ：CPU 端构建 16×16 tile 索引纹理，片元只结算本 tile 命中的光源
    //          （高效，但 tile 边界处光源取舍不同会产生分界线伪影）。
    //   false：跳过 tile 构建，片元遍历全部点光源（经典前向光照，
    //          无分界线，适合光源少或调试）。
    bool tile_culling = true;

    // 统一后处理 tone mapping 开关（默认 true = 开启）。
    //   3D 内容（天空 + object3d + primitives3d）先渲染进 HDR FBO（RGBA16F，
    //   可存 >1.0 的 HDR 亮度）。渲染完成后由统一的全屏后处理 pass 消费：
    //   - true ：走 ACES filmic tone map，把 HDR 亮度压缩到 [0,1] 后写入 LDR。
    //            （默认，HDR 架构的正确链路，见 LIGHT_INTENSITY.md 晴天基准值）
    //   - false：不走 tone map，直接 blit 到 LDR（HDR 值被 RGBA8 clamp，
    //            仅作调试/ before-after 对比用）。
    bool tone_mapping = true;


    // 场景深度可视化开关（调试，默认 false）。
    //   HDR 3D pass 用 MRT 把「场景深度」写进第二颜色附件（R32F，值 = gl_FragCoord.z
    //   ∈ [0,1]，1.0=远平面/背景）。本开关为 true 时，统一 tone map pass 把该深度图
    //   反算线性深度后对数归一化输出灰度（近暗远亮），跳过色彩处理，用于目视验收
    //   MRT 深度写入是否正确。默认 false（正常 tone map）。
    //   仅在 tone_mapping=true 的 HDR 路径有意义。
    bool visualize_scene_depth = false;

    // 后处理输出 sRGB 编码开关（默认 true = 开启）。
    //   - true ：tone map 输出的线性 LDR 值在写屏前做 sRGB 编码
    //            （IEC 61966-2-1，分段 lin→srgb 映射），预补偿显示器的
    //            非线性伽马，让屏幕上看到的亮度和线性空间真值一致。
    //            正确 HDR→显示链路：tone map→lin→sRGB encode→屏。
    //   - false：直接写线性 LDR 值（被 RGBA8 clamp 且被屏伽马压暗，
    //            仅作调试/ before-after 对比用）。
    // 注意：此开关只影响统一 tone map pass 的输出路径；LDR 旧路径（
    // tone_mapping=false）与后叠加的 2D/UI 内容不经过此编码（UI 颜色是
    // 设计时的 sRGB 人眼值，不应被二次变换）。
    bool srgb_encode = true;

    // 最终亮度/对比度微调（作用于 tone map + sRGB 编码之后的最终 LDR 值）。
    // 这是 post-tonemap 的观感调整，输入/输出均为 [0,1] sRGB 值：
    //   adjusted = (v - 0.5) * contrast + 0.5 + brightness
    //   contrast 围绕中灰 0.5 缩放：1.0 不变，>1 增大对比，<1 减小对比
    //   brightness 整体偏移：0.0 不变，>0 提亮，<0 压暗
    // 默认 contrast=1.0 / brightness=0.0（无调整，全链路等效不加此步）。
    float final_contrast   = 1.0f;
    float final_brightness = 0.0f;

    // 曝光（photometric exposure，固定 EV）。作用于 tone map **之前**的 HDR
    // 线性值：exposed_hdr = hdr * exposure，决定“把多大范围 HDR 亮度映射到
    // tone map 的工作区间”。
    //   exposure = 2^EV；EV=0 → 1.0（无曝光，物理锚点基准）；>1 提亮，<1 压暗。
    // 这是 fixed/manual EV（非自动曝光），不破坏物理光照锚点（LIGHT_INTENSITY.md）。
    // 默认 1.0（EV=0）：零回归，等同于当前物理标定亮度。
    float exposure = 1.0f;

    // 色彩分级（ASC-CDL 风格，作用于 tone map **之前**的 HDR 值，per-channel）。
    // 这是“光影塑造”环节，在摄影域（scene-referred）调整明暗与对比：
    //   out = pow(max(v * slope + offset, 0), power)
    //   slope（=Gain，亮部斜率）、offset（=Lift，暗部偏移）、power（=Gamma，幂指数）
    // 三个分量分别作用于 R/G/B，可实现分通道调色（如 split-tone：暗部偏青/亮部偏橙）。
    // enabled=false（默认）时不做任何分级，恒等零回归。
    ColorGrade grade;

    // 辉光参数。有值且 bloom.enabled==true 时，在 tone map **之前**把 HDR
    // 高亮区域提取、模糊、加回原图（见 BloomConfig 注释）。
    // 默认无值（等同关闭），零额外开销、零回归。
    std::optional<BloomConfig> bloom;

    // SMAA 后处理抗锯齿。有值且 smaa.enabled==true 时，在 tone map **之后**、
    // 2D/UI **之前**，在输出分辨率下对最终 LDR 图像做 SMAA 1x（见 SmaaConfig）。
    // 默认无值（等同关闭），零额外开销、零回归。**需要 tone_mapping=true**。
    std::optional<SmaaConfig> smaa;

    // 离群点（坏点）修复。有值且 outlier_lut.enabled==true 时，在 tone map 之后、
    // **SMAA 之前**，在输出分辨率下做一趟 3×3 坏点修复（见 OutlierLutConfig）。
    // 默认无值（等同关闭），零额外开销、零回归。**需要 tone_mapping=true**。
    std::optional<OutlierLutConfig> outlier_lut;

    // 植被风不在 RenderCommandList 上：风是**逐物体**参数，见 Object3DCommand::wind。
    // （不能要求用户所有物体共用一个风；每棵树的风向/相位/强度都应能独立。）

    // 全局高亮样式。有值且某 Object3DCommand::highlight==true 时，
    // 给该物体绘制方法 B 纯色边框（CPU 屏幕空间剪影膨胀，见 HighlightStyle / DrawHighlightPass）。
    // 无值（默认）时不绘制任何高亮，零额外开销。
    std::optional<HighlightStyle> highlight_style;

    // 拾取查询。enabled==false（默认）时不跑 picking pass，零开销；
    // enabled==true 时对 picking_id>0 的物体跑一次 color-ID pass，
    // 结果落在 JPOV::last_pick() 供下帧读取。
    PickQuery pick;

    // 3D 透视相机
    // 每帧有且仅有一个 Camera，用户在 OneIteration 中设置此字段。
    // 框架在 Render() 时自动使用该 Camera 计算 MVP 变换。
    // 若无需 3D 渲染可保持默认值（此时 3D 绘制结果未定义）。
    Camera camera;

    // 清空本帧所有指令（框架在每帧开始时调用）
    void Clear();

    // ---- 2D 绘制辅助方法（屏幕空间，像素坐标） ----

    // 2D 折线（方角端点）
    // vertices: 折线的顶点序列
    // color: 整条线统一颜色
    // Pre-conditions:
    //   - vertices.size() >= 2
    //   - vertices.size() - 1 <= Renderer::kMaxPolylineEdges
    //   - line_width > 0
    void DrawPolyline(const std::vector<Vec2f>& vertices, const Color& color,
                      float line_width = 1.0f);

    // 2D 实心矩形（渲染分辨率空间，像素坐标）
    //
    // pos:  矩形左上角位置（像素坐标，原点在渲染分辨率左上角，x→右，y→下）
    // size: 矩形的宽度和高度（像素单位，>0）
    // color: 填充颜色（RGBA，分量范围 [0,1]）
    //
    // 坐标空间与 camera.fbo_3d_width_/height_ 一致。
    // 例：fbo_3d_width_=640, fbo_3d_height_=360 时，
    //     DrawRect({160,90},{320,180},blue) 画一个居中矩形。
    // Pre-condition: pos_x >= 0, pos_y >= 0
    // Pre-condition: size.x > 0, size.y > 0
    void DrawRect(const Vec2f& pos, const Vec2f& size, const Color& color);

    // 2D 实心圆
    // Pre-condition: radius > 0
    void DrawCircle(const Vec2f& center, float radius, const Color& color);

    // 2D 文本
    // Pre-condition: font_size > 0
    // pos: 文本位置（像素单位，含义取决于 alignment）
    // alignment: 文本对齐方式（缺省 kTopLeft，保持向后兼容）
    // font_alias: 字体别名（与 JPOV::Config::FontEntry::alias 对应），必填
    void DrawText(const std::string& text, const Vec2f& pos, float font_size,
                  const Color& color,
                  TextAlignment alignment,
                  const std::string& font_alias);

    // ---- 3D 绘制辅助方法（世界空间，右手系） ----

    // 3D 线段
    // Pre-condition: width > 0
    void DrawLine3D(const Vec3f& p1, const Vec3f& p2, const Color& color,
                    float width = 1.0f);

    // 3D 实心三角形（参与深度测试）
    void DrawTriangle3D(const Vec3f& p1, const Vec3f& p2, const Vec3f& p3,
                        const Color& color);

    // 3D 条带（VBO 加速）
    // 顶点由条带化规则生成三角形 (p0p1p2, p1p2p3, ...)
    // Pre-condition: vertices.size() >= 3，否则忽略
    void DrawStrip3D(const std::vector<Vec3f>& vertices,
                     const Color& color);

    // 3D 文本（世界空间，贴在空间 quad 上，无光照纯色，参与深度测试）
    //
    // anchor:                世界空间锚点（含义取决于 alignment）
    // face_direction:        文字 quad 的正面朝向（法线）
    // up_direction:          文字的向上方向（与 face 不共线即可，自动正交化）
    // font_height_world:     文字的**世界高度**（米，em 框 ascent 顶→descent 底）
    // color:                 纯色（无光照）
    // font_alias:            字体别名（空串 → 首个注册字体）
    // alignment:             包围盒对齐（9 种，默认为 kTopLeft）
    //
    // 想按【像素】配字号：先用 text3d_util.h 的 PixelsPerMeterAt() 算换算比，
    // 再 h_world = px / ppm 反算。
    //
    // Pre-condition: font_height_world > 0
    // Pre-condition: face_direction / up_direction 均非零且**不共线**
    //
    // 参数顺序：按调用频率从高到低（anchor/face/up/高度/颜色 常用，
    // alignment/alias 靠后）。
    void DrawText3D(const std::string& text,
                    const Vec3f& anchor,
                    const Vec3f& face_direction,
                    const Vec3f& up_direction,
                    float font_height_world,
                    const Color& color,
                    const std::string& font_alias,
                    TextAlignment alignment = TextAlignment::kTopLeft);

    // ---- 2D 条带辅助方法 ----

    // 2D 条带（屏幕空间，像素坐标，GL_TRIANGLE_STRIP）
    // 顶点由条带化规则生成三角形 (p0p1p2, p1p2p3, ...)
    // Pre-condition: vertices.size() >= 3，否则忽略
    void DrawStrip2D(const std::vector<Vec2f>& vertices,
                     const Color& color);

    // 2D 圆角矩形（渲染分辨率空间，像素坐标）
    //
    // 利用 CPU 端圆角三角化产生顶点数据后渲染。
    // 圆角半径不能超过矩形短边的一半。
    // Pre-condition: size.x > 0 && size.y > 0
    // Pre-condition: radius >= 0
    // Pre-condition: radius <= min(size.x, size.y) / 2
    void DrawRoundRect(const Vec2f& pos, const Vec2f& size,
                       float radius, const Color& color);

    // 2D 复合矩形（渲染分辨率空间，像素坐标）
    //
    // 带填充色、边框颜色/宽度、圆角半径的复合矩形。
    // 边框宽度为 0 时仅绘制填充部分。
    // 利用 RoundRect2D + Strip2D 组合实现。
    // Pre-condition: size.x > 0 && size.y > 0
    // Pre-condition: radius >= 0
    // Pre-condition: radius <= min(size.x, size.y) / 2
    // Pre-condition: border_width >= 0
    void DrawFillRect(const Vec2f& pos, const Vec2f& size,
                      const Color& fill_color,
                      const Color& border_color,
                      float border_width, float radius);

    // 2D 圆弧/扇形（渲染分辨率空间，像素坐标）
    //
    // 利用 CPU 端三角化产生三角形列表后渲染。
    // 跨度角度绝对值 >= 360 度时绘制完整圆形。
    // Pre-condition: radius > 0
    // Pre-condition: start_angle, span_angle 不受限（支持跨多圈）
    void DrawArc2D(const Vec2f& center, float radius,
                   float start_angle, float span_angle,
                   const Color& color);

    // 2D 图片（渲染分辨率空间，像素坐标）
    //
    // 将已注册的纹理绘制到指定矩形区域。
    // Pre-condition: texture_id 已注册且未释放
    // Pre-condition: size.x > 0 && size.y > 0
    void DrawImage(uint32_t texture_id, const Vec2f& pos,
                   const Vec2f& size,
                   const Color& tint = kColorWhite);

    // 2D 板材（渲染分辨率空间，像素坐标）
    //
    // SDF 圆角矩形 + 边框剖面 + 材质平铺/翻书，一块板材一次 draw call。
    // 字段语义与 Pre-condition 见 Plate2DCommand。
    void DrawPlate(const Plate2DCommand& plate);

    // ---- 3D 静态模型 ----------------

    // 3D 静态模型（世界空间，参与深度测试）
    //
    // 渲染一个已注册的 GPU mesh，支持纯色或纹理着色。
    // 模型在局部空间定义（如 OBJ 坐标），通过 center（平移）与
    // up/front（旋转）放置到世界空间：
    //   - 模型的局部 +Y 轴 → 世界空间 up 方向
    //   - 模型的局部 +Z 轴 → 世界空间 front 方向
    //   - 局部 +X 轴由 up/front 叉积确定（保证右手系）
    //
    // 顶点变换：v_world = center + R(up, front) · (scale · v_local)。
    // 故 local 原点 (0,0,0) 恒映射到 center —— center=(0,0,0) 只意味着
    // “模型系原点 = 世界原点”，并不蕴含两系重合（朝向/尺度仍可不同）。
    //
    // 模型系 ≡ 世界系（局部坐标直接就是世界坐标，model 矩阵为单位阵）的充要条件：
    //   1) center = (0, 0, 0)          —— 原点对齐
    //   2) up = (0, 1, 0), front = (0, 0, 1) —— 轴向对齐（此时 cross(up,front) = +X）
    //   3) scale = 1                   —— 尺度一致
    // 三条需同时满足；缺任一条都只是部分对齐（如 center=0 但 up/front 带旋转 =
    // 原点重合而朝向不一致；center=0/轴对齐但 scale≠1 = 原点与朝向一致而尺度不同）。
    //
    // 着色行为：DrawObject3D 统一使用 GGX PBR 着色（需 mesh 含 kNormal）。
    // object_use_default_color 仅在 Render() 中控制是否跳过点光源 tile lighting，
    // 设为 true 时 ambient-only（无直接光照，等价于原纯色路径）。
    //
    // 以 PBRMaterial 材质绘制一个 3D 静态模型（mesh 需已注册）。
    //
    // mat: PBR 材质。base_color_tex != 0 时 baseColor 走逐像素纹理采样
    //      （mesh 需含 kUV + kNormal 属性，采样结果作为 GGX BRDF 的 base 色）；
    //      否则各通道取 mat 的常值 fallback（含光照模式下的
    //      metallic / roughness / emissive 恒走常值）。
    //
    // center: 模型中心的世界坐标（平移）
    // up:     模型局部 +Y 指向的世界方向（需非零，会被归一化）
    // front:  模型局部 +Z 指向的世界方向（需非零，会被归一化）
    //
    // Pre-condition: mesh_id 已通过 RegisterMesh 注册且未释放
    // Pre-condition: base_color_tex 为 0，或已注册且 mesh 含 kUV 属性
    // Pre-condition: up 与 front 均非零向量，且不平行
    // 参数顺序刻意：把常用/先设的放前（scale 在 highlight/picking_id 前），
    // 最不常用的 picking_id 放最后。调用处按 cpp-dev-rules 约定加 /*形参名=*/ 注释避免错传。
    // ssr_reflector：本物体是否是 SSR 的反射体（见 Object3DCommand::ssr_reflector）。
    // 未设置 RenderCommandList::ssr 时该参数无意义。
    void DrawObject3D(uint32_t mesh_id, const PBRMaterial& mat,
                      const Vec3f& center,
                      const Vec3f& up, const Vec3f& front,
                      float scale = 1.0f,
                      bool highlight = false,
                      uint32_t picking_id = 0,
                      const std::optional<WindCommand>& wind = std::nullopt,
                      bool ssr_reflector = false);

    // 3D 静态模型的**批量实例**绘制（世界空间，instancing）。
    //
    // 语义：把同一 mesh 按 instances 里每份摆放(center/up/front/scale)各画一份 —— 一次
    // instanced draw。与 DrawObject3D 的变换约定**逐字一致**（每实例局部 +Y→up、+Z→front、
    // scale 先缩顶点），差别只在「摆放逐实例」+「一次画 N 份」。定位：植被 / 重复道具。
    //
    // material 为该网格的 PBR 材质（同 DrawObject3D 的 mat）；支持纹理通道与 alpha cutout
    // （alpha_mode==kMask 时走 discard 变体，且阴影 pass 同步镂空）+ double_sided。
    //
    // Pre-condition: mesh_id 已注册未释放；instances 非空（空 = 不画）。
    // Pre-condition: base_color_tex == 0，或已注册且 mesh 含 kUV 属性。
    // Pre-condition: 每实例 up/front 非零且不平行；scale > 0。
    void DrawInstancedObject(uint32_t mesh_id, const PBRMaterial& mat,
                             std::vector<InstanceState> instances,
                             bool highlight = false,
                             const std::optional<WindCommand>& wind = std::nullopt);

    // 便捷：绘制整个 glTF 对象（Renderer::LoadGltf 的产物）。
    //
    // 对 obj.primitives 中每个 primitive 展开为一个 DrawObject3DCommand，
    // 用同一个 center/up/front 放置（整个 glTF 场景作为一个整体摆放）。
    // scale：整体缩放（先缩放顶点，再 up/front 旋转 + center 平移），透传给每个 primitive。
    // 不引入新的渲染命令体 —— 内部就是多个 Object3DCommand。
    //
    // 注意: 不检查/释放 obj 的 GPU 资源；释放用 Renderer::ReleaseGltf。
    // Pre-condition: obj 由 Renderer::LoadGltf 生成，且尚未释放
    void DrawGltfObject(const GltfObject& obj,
                        const Vec3f& center,
                        const Vec3f& up, const Vec3f& front,
                        float scale = 1.0f,
                        bool highlight = false,
                        uint32_t picking_id = 0,
                        const std::optional<WindCommand>& wind = std::nullopt);

    // 3D 骨架蒙皮批量（instancing）—— 「这批人用这套骨架(skeleton_id)，每个人拿该骨架
    // 某两个 pose 之间插值摆出一个姿态」。
    //
    // 语义：画“同一 rest mesh(mesh_id) 被同一个骨架模板(skeleton_id)蒙皮”的一批
    // 实例(instances)。每个实例的摆放 + 插值姿态(pose_a/pose_b/ratio)在
    // SkinnedInstanceState 里(见 skeleton_types.h)，因此 CPU/帧 每实例只传一个很薄的
    // per-instance state —— 人群主体 S0 即靠它把上千个 instance 塞进几次 instanced draw。
    // S0 = 每实例在两 pose 间插值（或 pose_a==pose_b 纯静态；四 pass 与主 pass 用同一套
    //   蒙皮查表保证几何一致）。pose atlas 平铺上传 + instanced divisor 查表蒙皮为本子系统
    //   实现里程碑（见命令体注释 / skeleton_manager.h TODO）。
    //
    // 用同一份 skeleton_id + mesh 但想体现“换部位网格”(肉体/小臂/头…)/装备 → 那是另一批
    // 各自不同 mesh_id 的 SkinnedMeshCommand；层/重要性/LOD 归用户。
    //
    // **LAG（惯性滞后副运动）**：若 rest mesh 带 `kRelax`（逐顶点松弛度 aRelax），VS 会对每个
    //   实例额外读 `SkinnedInstanceState::pos_lag`（相对平移）/ `partial_rotations_lag`（部位额外
    //   旋转），按松弛度把「贴身」与「滞后」两套蒙皮结果 mix（shadow / highlight pass 同公式）
    //   ⇒ 布料自由部分拖尾（裙摆飘起）。**不带 kRelax 的 mesh 整段跳过、零开销**（见设计
    //   tools/jpov/docs/jpov_instance_attr_lag_design.md）。
    //
    // Pre-condition: mesh_id / skeleton_id 均已注册未释放；instances 非空。
    // ssr_reflector：本批蒙皮是否是 SSR 的反射体（见 SkinnedMeshCommand::ssr_reflector）。
    void DrawMeshWithSkeleton(uint32_t mesh_id,
                              uint32_t skeleton_id,
                              const jpov::PBRMaterial& material,
                              std::vector<SkinnedInstanceState> instances,
                              bool highlight = false,
                              bool ssr_reflector = false);

    // DrawParticles：追加一批广告牌粒子（见 ParticleRenderCommand）。
    // 只是把命令推入 particles 列表；粒子在 3D 不透明内容之后的独立 pass 渲染。
    // Pre-condition: cmd.particles 非空。
    void DrawParticles(ParticleRenderCommand cmd);

    // DrawStrip16Batch：追加一批 16 采样点的半透明条带（见 TranslucentStrip16Batch）。
    // 只是把命令推入 translucent_strips 列表；整批在条带 pass 里**一次 draw call** 画完。
    // Pre-condition: cmd.strips 非空。
    void DrawStrip16Batch(TranslucentStrip16Batch cmd);

    // DrawStrip4Batch / 8 / 32：与 DrawStrip16Batch **并列的四条命令**，不是同一个命令的参数 ——
    // 采样数属于「这是哪种拓扑」，是接口层语义，不该藏在运行期字段里。
    // （条带顶点数 = 2×采样数：4→8 / 8→16 / 16→32 / 32→64。）
    // Pre-condition: cmd.strips 非空。
    void DrawStrip4Batch(TranslucentStrip4Batch cmd);
    void DrawStrip8Batch(TranslucentStrip8Batch cmd);
    void DrawStrip32Batch(TranslucentStrip32Batch cmd);
};

}  // namespace jpov

#endif  // JPOV_RENDER_COMMAND_H_
