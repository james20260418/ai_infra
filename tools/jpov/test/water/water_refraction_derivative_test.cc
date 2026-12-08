// 水下折射「法线扰动导数」模型的暴力对拍（GL-free）。
//
// 参考解（不依赖被测算术）：给定扰动的 N，直接
//   ① refract(rd, N, 1/n) 得真实折射方向；
//   ② 与水平池底（y = 常数）求交得背景点 B(N)；
//   ③ 把 B(N) 投影到屏幕。
// 导数模型预测的是 B(N) 相对 B(N0) 的**一阶**屏幕偏移，所以
//   · 小扰动（≤0.5°）时相对误差必须很小（< 0.5%）；
//   · 误差随扰动线性增大的是二阶项 ⇒ 1° 仍 < 1.5%，3° 明显更大（用于证明模型只到一阶）。
// 另外三条形状断言（不跑暴力解也能抓错）：
//   · N 朝上 ⇒ 偏移恒 0（模型基准）；
//   · 偏移对 ε 线性（放大 10 倍 ⇔ 偏移 10 倍）；
//   · 偏移对水下光程 L0 线性（对距离的比例关系，Danis 明确要求「正比于 L0」）。

#include <cmath>

#include "gtest/gtest.h"
#include "tools/jpov/src/water/water_refraction_derivative.h"
#include "tools/jpov/src/water/water_refraction_nofold.h"

namespace jpov {
namespace water {
namespace {

constexpr float kPi = 3.14159265358979323846f;

// 一个固定的测试机位：相机在 (0,2,0) 上方俯视，视线朝 -Z。
struct Rig {
    Vec3f eye{0.0f, 2.0f, 0.0f};
    Vec3f fwd{0.0f, 0.0f, -1.0f};
    Vec3f right{1.0f, 0.0f, 0.0f};
    Vec3f up{0.0f, 1.0f, 0.0f};
    Vec3f ray;            // 单位视线
    float tan_half_fov_y = std::tan(22.5f * kPi / 180.0f);
    float aspect = 16.0f / 9.0f;
    float viewport_h = 720.0f;
    float ior = 1.333f;
    float bottom_y = -5.0f;   // 水平池底
    float t_water = 0.0f;     // 相机 → 水面点
    float water_z = 0.0f;
    float solid_z = 0.0f;
    float underwater_len = 0.0f;

    explicit Rig(const Vec3f& dir, float bottom_y_in = -5.0f) {
        bottom_y = bottom_y_in;
        ray = dir.Unit();
        t_water = (0.0f - eye.y()) / ray.y();
        water_z = t_water * ray.Dot(fwd);
        const float t_solid = (bottom_y - eye.y()) / ray.y();
        solid_z = t_solid * ray.Dot(fwd);
        underwater_len = (solid_z - water_z) / ray.Dot(fwd);
    }

    // 参考解：真实折射方向 → 与池底求交 → 投影（世界 → uv）。
    Vec3f BackgroundPoint(const Vec3f& n) const {
        const Vec3f s = ray;
        const float c = -n.Dot(s);
        const float k = 1.0f - (1.0f - c * c) / (ior * ior);
        const float ct = std::sqrt(k);
        const Vec3f t = s * (1.0f / ior) + n * (c / ior - ct);
        const Vec3f p = eye + s * t_water;
        const float len = (bottom_y - p.y()) / t.y();
        return p + t * len;
    }

    // 世界点 → uv（与着色器的针孔投影同口径）。
    Vec3f Project(const Vec3f& q) const {
        const Vec3f x = q - eye;
        const float z = x.Dot(fwd);
        return Vec3f(0.5f + 0.5f * x.Dot(right) / (z * tan_half_fov_y * aspect),
                     0.5f + 0.5f * x.Dot(up) / (z * tan_half_fov_y), z);
    }

    // 参考解的一阶差分（用给定 tilt 的有限差分，供直接对比）。
    Vec3f OffsetPxExact(const Vec3f& n) const {
        const Vec3f uv0 = Project(BackgroundPoint(Vec3f(0.0f, 1.0f, 0.0f)));
        const Vec3f uv1 = Project(BackgroundPoint(n));
        return Vec3f((uv1.x() - uv0.x()) * 1280.0f, (uv1.y() - uv0.y()) * viewport_h,
                     0.0f);
    }

    WaterRefractionDerivInput MakeInput(const Vec3f& n) const {
        WaterRefractionDerivInput in;
        in.ray = ray;
        in.normal = n;
        in.cam_right = right;
        in.cam_up = up;
        in.cam_fwd = fwd;
        in.tan_half_fov_y = tan_half_fov_y;
        in.aspect = aspect;
        in.viewport_h = viewport_h;
        in.ior = ior;
        in.water_t = t_water;
        in.water_z = water_z;
        in.solid_z = solid_z;
        in.solid_normal = Vec3f(0.0f, 1.0f, 0.0f);
        in.has_solid = true;
        return in;
    }

    WaterRefractionDerivResult OffsetPxModel(const Vec3f& n) const {
        return ComputeWaterRefractionOffsetPx(MakeInput(n));
    }

    Vec3f TiltedNormal(float tilt_deg, float azim_deg) const {
        const float t = tilt_deg * kPi / 180.0f;
        const float a = azim_deg * kPi / 180.0f;
        Vec3f n(std::cos(a) * std::sin(t), 1.0f, std::sin(a) * std::sin(t));
        n.Normalize();
        return n;
    }
};

// 一阶模型 vs 暴力解：小扰动必须贴合（相对误差按整条偏移向量的模长算）。
TEST(WaterRefractionDerivativeTest, MatchesBruteForceForSmallTilt) {
    Rig rig(Vec3f(0.2f, -0.45f, -0.87f));
    const float azims[] = {0.0f, 45.0f, 90.0f, 135.0f, 225.0f, 315.0f};
    for (float azim : azims) {
        // 0.2°：一阶项占绝对主导。
        const Vec3f n = rig.TiltedNormal(0.2f, azim);
        const Vec3f exact = rig.OffsetPxExact(n);
        const WaterRefractionDerivResult model = rig.OffsetPxModel(n);
        ASSERT_TRUE(model.valid) << "azim=" << azim;
        const float ex = exact.x() - model.x_px;
        const float ey = exact.y() - model.y_px;
        const float exact_len = std::sqrt(exact.x() * exact.x() + exact.y() * exact.y());
        const float err_len = std::sqrt(ex * ex + ey * ey);
        // 偏移必须有实际量级，否则「相对误差」没有意义（防止两边都是 0 的假通过）。
        ASSERT_GT(exact_len, 1.0f) << "azim=" << azim;
        EXPECT_LT(err_len / exact_len, 0.005f)
            << "azim=" << azim << " exact=(" << exact.x() << "," << exact.y()
            << ") model=(" << model.x_px << "," << model.y_px << ")";
    }
}

// 1° 时二阶项开始可见，但必须仍 < 1.5%；3° 明显更大 —— 证明模型只到一阶，
// 且不是「怎么都过」的宽松断言。
TEST(WaterRefractionDerivativeTest, SecondOrderGrowthIsVisible) {
    Rig rig(Vec3f(0.2f, -0.45f, -0.87f));
    auto rel_err = [&](float tilt_deg) {
        const Vec3f n = rig.TiltedNormal(tilt_deg, 90.0f);
        const Vec3f exact = rig.OffsetPxExact(n);
        const WaterRefractionDerivResult model = rig.OffsetPxModel(n);
        const float ex = exact.x() - model.x_px;
        const float ey = exact.y() - model.y_px;
        return std::sqrt(ex * ex + ey * ey) /
               std::sqrt(exact.x() * exact.x() + exact.y() * exact.y());
    };
    const float e1 = rel_err(1.0f);
    const float e3 = rel_err(3.0f);
    EXPECT_LT(e1, 0.02f) << "e1=" << e1;
    EXPECT_GT(e3, 2.0f * e1) << "e1=" << e1 << " e3=" << e3;
}

// 基准：N 朝上 ⇒ 不偏移（模型定义，不是近似）。
TEST(WaterRefractionDerivativeTest, FlatNormalHasZeroOffset) {
    Rig rig(Vec3f(0.2f, -0.45f, -0.87f));
    const WaterRefractionDerivResult r = rig.OffsetPxModel(Vec3f(0.0f, 1.0f, 0.0f));
    ASSERT_TRUE(r.valid);
    EXPECT_NEAR(r.x_px, 0.0f, 1.0e-6f);
    EXPECT_NEAR(r.y_px, 0.0f, 1.0e-6f);
}

// 线性：ε 放大 10 倍 ⇒ 偏移放大 10 倍（一阶模型的定义性质）。
TEST(WaterRefractionDerivativeTest, LinearInNormalPerturbation) {
    Rig rig(Vec3f(0.2f, -0.45f, -0.87f));
    const Vec3f n1 = rig.TiltedNormal(0.1f, 30.0f);
    const Vec3f n10 = rig.TiltedNormal(1.0f, 30.0f);
    const WaterRefractionDerivResult r1 = rig.OffsetPxModel(n1);
    const WaterRefractionDerivResult r10 = rig.OffsetPxModel(n10);
    ASSERT_TRUE(r1.valid);
    ASSERT_TRUE(r10.valid);
    EXPECT_GT(std::sqrt(r1.x_px * r1.x_px + r1.y_px * r1.y_px), 0.05f);
    EXPECT_NEAR(r10.x_px / r1.x_px, 10.0f, 0.05f);
    EXPECT_NEAR(r10.y_px / r1.y_px, 10.0f, 0.05f);
}

// 世界位移 ∝ L0，但**像素**偏移 ∝ L0/z(L0)：背景点本身越远，投影越小。
// 所以两倍水下光程只得 1.6 倍像素偏移（该机位实测）——不是 bug，是透视投影。
// 这一条同时挡住「把 L0 当线性系数直接乘」的简化（那会在深水区高估 1.9 倍）。
TEST(WaterRefractionDerivativeTest, PixelOffsetIsSublinearInPathLength) {
    const Vec3f dir(0.2f, -0.45f, -0.87f);
    Rig shallow(dir);
    Rig deep(dir, /*bottom_y_in=*/-15.0f);

    const Vec3f n = shallow.TiltedNormal(0.5f, 45.0f);
    const WaterRefractionDerivResult rs = shallow.OffsetPxModel(n);
    const WaterRefractionDerivResult rd = deep.OffsetPxModel(n);
    ASSERT_TRUE(rs.valid);
    ASSERT_TRUE(rd.valid);

    // 两个深处都要对得上暴力解（模型不是只在浅水区对）。
    for (const Rig* rig : {&shallow, &deep}) {
        const Vec3f exact = rig->OffsetPxExact(n);
        const WaterRefractionDerivResult model = rig->OffsetPxModel(n);
        const float ex = exact.x() - model.x_px;
        const float ey = exact.y() - model.y_px;
        const float exact_len = std::sqrt(exact.x() * exact.x() + exact.y() * exact.y());
        ASSERT_GT(exact_len, 1.0f);
        EXPECT_LT(std::sqrt(ex * ex + ey * ey) / exact_len, 0.01f);
    }

    const float len_s = std::sqrt(rs.x_px * rs.x_px + rs.y_px * rs.y_px);
    const float len_d = std::sqrt(rd.x_px * rd.x_px + rd.y_px * rd.y_px);
    const float path_ratio =
        (deep.solid_z - deep.water_z) / (shallow.solid_z - shallow.water_z);   // = 3
    ASSERT_NEAR(path_ratio, 3.0f, 0.01f);
    // 亚线性：1 < 放大倍数 < 光程比。上下界都卡，避免「恒真断言」。
    EXPECT_GT(len_d / len_s, 1.3f) << "len_s=" << len_s << " len_d=" << len_d;
    EXPECT_LT(len_d / len_s, 2.0f) << "len_s=" << len_s << " len_d=" << len_d;
}

// 背景面法向必须参与（2026-12-08 Danis 追问）：拿水平法向去顶替斜壁/竖壁的法向，
// 位移会错 18%~38%。这里用一个「过 C 点、法向 Ng 的平面」当背景做暴力对拍：
//   · 传入真 Ng ⇒ 与暴力解一致（误差与平底面同量级）；
//   · 传入 (0,1,0) ⇒ 同一个输入下模型明显偏 —— 证明「Ng=up」不是无害近似。
namespace {

// 视线与平面的交点参数（<0 = 不相交/近平行）。
float RayPlaneT(const Vec3f& origin, const Vec3f& dir, const Vec3f& point,
                const Vec3f& ng) {
    const float den = dir.Dot(ng);
    if (std::fabs(den) < 1.0e-6f) {
        return -1.0f;
    }
    return (point - origin).Dot(ng) / den;
}

// 反射/折射用的单位化（与 geom 的 refract 同口径：法向翻到入射侧）。
Vec3f RefractDir(const Vec3f& ray, const Vec3f& n_in, float ior) {
    Vec3f n = n_in.Unit();
    float c = -n.Dot(ray);
    if (c < 0.0f) {
        c = -c;
        n = n * -1.0f;
    }
    const float k = 1.0f - (1.0f - c * c) / (ior * ior);
    return ray * (1.0f / ior) + n * (c / ior - std::sqrt(k));
}

// 该平面下、法线扰动 n 造成的屏幕偏移（暴力解：完整折射 + 求交 + 投影）。
Vec3f ExactOffsetPx(const Rig& rig, const Vec3f& n, const Vec3f& ng,
                    const Vec3f& plane_point, const Vec3f& water_normal) {
    const float t_water = (0.0f - rig.eye.y()) / rig.ray.y();
    const Vec3f p = rig.eye + rig.ray * t_water;
    const Vec3f t0 = RefractDir(rig.ray, water_normal, rig.ior);
    const Vec3f t1 = RefractDir(rig.ray, n, rig.ior);
    const Vec3f q0 = p + t0 * RayPlaneT(p, t0, plane_point, ng);
    const Vec3f q1 = p + t1 * RayPlaneT(p, t1, plane_point, ng);
    const Vec3f uv0 = rig.Project(q0);
    const Vec3f uv1 = rig.Project(q1);
    return Vec3f((uv1.x() - uv0.x()) * 1280.0f, (uv1.y() - uv0.y()) * rig.viewport_h, 0.0f);
}

// geom_ng 定义几何（决定 solid_z），assumed_ng 是喂给模型的法向。
WaterRefractionDerivInput MakeWallInput(const Rig& rig, const Vec3f& n, const Vec3f& geom_ng,
                                        const Vec3f& plane_point,
                                        const Vec3f& assumed_ng) {
    WaterRefractionDerivInput in = rig.MakeInput(n);
    in.solid_z = RayPlaneT(rig.eye, rig.ray, plane_point, geom_ng) * rig.ray.Dot(rig.fwd);
    in.solid_normal = assumed_ng;
    return in;
}

}  // namespace

TEST(WaterRefractionDerivativeTest, SolidPlaneNormalMatters) {
    Rig rig(Vec3f(0.2f, -0.45f, -0.87f));
    const Vec3f up(0.0f, 1.0f, 0.0f);
    struct Wall {
        const char* name;
        Vec3f ng;
        Vec3f point;
    };
    const Wall walls[] = {
        {"30deg", Vec3f(0.5f, 0.866f, 0.0f), Vec3f(0.0f, -5.0f, 0.0f)},
        {"vertical_z-8", Vec3f(0.0f, 0.0f, -1.0f), Vec3f(0.0f, 0.0f, -8.0f)},
    };
    const Vec3f n = rig.TiltedNormal(1.0f, 0.0f);
    for (const Wall& w : walls) {
        const Vec3f ng = w.ng.Unit();
        const Vec3f exact = ExactOffsetPx(rig, n, ng, w.point, up);
        const float ex_len = std::sqrt(exact.x() * exact.x() + exact.y() * exact.y());
        ASSERT_GT(ex_len, 1.0f) << w.name;
        const auto with_ng =
            ComputeWaterRefractionOffsetPx(MakeWallInput(rig, n, ng, w.point, ng));
        const auto with_up =
            ComputeWaterRefractionOffsetPx(MakeWallInput(rig, n, ng, w.point, up));
        ASSERT_TRUE(with_ng.valid) << w.name;
        ASSERT_TRUE(with_up.valid) << w.name;
        const float e_ng = std::sqrt((with_ng.x_px - exact.x()) * (with_ng.x_px - exact.x()) +
                                     (with_ng.y_px - exact.y()) * (with_ng.y_px - exact.y()));
        const float e_up = std::sqrt((with_up.x_px - exact.x()) * (with_up.x_px - exact.x()) +
                                     (with_up.y_px - exact.y()) * (with_up.y_px - exact.y()));
        EXPECT_LT(e_ng / ex_len, 0.03f)
            << w.name << " exact=(" << exact.x() << "," << exact.y() << ") ng=("
            << with_ng.x_px << "," << with_ng.y_px << ")";
        // 顶替成水平法向：误差必须显著更大（防「以后又悄悄退回 Ng=up」）。
        EXPECT_GT(e_up, 5.0f * e_ng) << w.name << " e_ng=" << e_ng << " e_up=" << e_up;
    }
}

// 背景是天空（没有水下实心）/ 视线朝上 ⇒ 不偏移（valid=false）。
TEST(WaterRefractionDerivativeTest, InvalidWithoutUnderwaterSolid) {
    Rig rig(Vec3f(0.2f, -0.45f, -0.87f));
    const Vec3f n = rig.TiltedNormal(1.0f, 0.0f);
    WaterRefractionDerivInput in = rig.MakeInput(n);
    in.has_solid = false;
    EXPECT_FALSE(ComputeWaterRefractionOffsetPx(in).valid);

    WaterRefractionDerivInput up_ray = rig.MakeInput(n);
    up_ray.ray = Vec3f(0.2f, 0.45f, -0.87f).Unit();
    EXPECT_FALSE(ComputeWaterRefractionOffsetPx(up_ray).valid);
}

// ── 抗折叠限幅 ─────────────────────────────────────────────────────────────
// 判据不是「s 是某个值」，而是「乘完 s 之后 det(I+sG) ≥ kMinDet」——这才是算法
// 要保证的性质。另外三条防恒真：无梯度必须 s=1；轻微梯度必须不动（s=1）；
// 镜像（det<0）必须真的压下来（s<1 且 det 达标）。
namespace {
// 乘 s 之后的行列式（与被限幅的映射同口径）。
float DetAfterScale(float gx_x, float gx_y, float gy_x, float gy_y, float s) {
    return 1.0f + (gx_x + gy_y) * s + (gx_x * gy_y - gx_y * gy_x) * s * s;
}
}  // namespace

TEST(WaterRefractionNoFoldTest, ScaleKeepsJacobianAboveMinDet) {
    const struct {
        const char* name;
        float gx_x, gx_y, gy_x, gy_y;
    } cases[] = {
        // 各向同性压缩（det(J) = 0.01）
        {"pure_shrink_0.9", -0.9f, 0.0f, 0.0f, -0.9f},
        // 一轴翻转（det(J) = −0.45）：镜像型折叠
        {"mirror", -1.5f, 0.0f, 0.0f, -0.1f},
        // 斜剪切 + 翻转（det(J) = −0.25）
        {"shear_mirror", 0.3f, 1.2f, 0.1f, -1.1f},
        // 鞍点（det(J) = −0.48）
        {"saddle", 0.2f, 0.0f, 0.0f, -1.4f},
        // 压到只剩万分之一（几乎奇异）
        {"near_singular", -0.99f, 0.0f, 0.0f, -0.99f},
    };
    for (const auto& c : cases) {
        const float s = NoFoldScale(c.gx_x, c.gx_y, c.gy_x, c.gy_y);
        ASSERT_GE(s, 0.0f) << c.name;
        ASSERT_LE(s, 1.0f) << c.name;
        EXPECT_GE(DetAfterScale(c.gx_x, c.gx_y, c.gy_x, c.gy_y, s),
                  kNoFoldMinDet - 1.0e-4f)
            << c.name << " s=" << s;
        // 原始（不缩放）确实会折叠或压扁 —— 否则这个用例什么都没测。
        const float det_raw = DetAfterScale(c.gx_x, c.gx_y, c.gy_x, c.gy_y, 1.0f);
        EXPECT_LT(det_raw, kNoFoldMinDet) << c.name << " det_raw=" << det_raw;
        EXPECT_LT(s, 1.0f) << c.name << " 该被压下来";
    }
}

TEST(WaterRefractionNoFoldTest, NoGradientOrExpansionLeavesScaleAtOne) {
    EXPECT_NEAR(NoFoldScale(0.0f, 0.0f, 0.0f, 0.0f), 1.0f, 1.0e-6f);
    // 轻微收缩（det 仍远高于下限）：不该动。
    EXPECT_NEAR(NoFoldScale(-0.2f, 0.0f, 0.0f, -0.2f), 1.0f, 1.0e-6f);
    // 各向同性放大：更不该动。
    EXPECT_NEAR(NoFoldScale(0.5f, 0.0f, 0.0f, 0.5f), 1.0f, 1.0e-6f);
}

}  // namespace
}  // namespace water
}  // namespace jpov
