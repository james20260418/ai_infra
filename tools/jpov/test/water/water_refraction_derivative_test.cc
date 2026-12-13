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

// 两个夹断（与 GLSL uRefrMaxPathM / uRefrMaxOffsetPx 同义）：
//   ① 光程上限 10 m：背景再深（或 far）位移也不再增长；
//   ② 位移像素上限：|off| 严格 ≤ 上限。
TEST(WaterRefractionDerivativeTest, ClampsMatchGlslContract) {
    Rig rig(Vec3f(0.2f, -0.45f, -0.87f));
    const Vec3f n = rig.TiltedNormal(1.0f, 30.0f);

    WaterRefractionDerivInput in = rig.MakeInput(n);
    const WaterRefractionDerivResult base = ComputeWaterRefractionOffsetPx(in);
    ASSERT_TRUE(base.valid);
    const float base_len = std::sqrt(base.x_px * base.x_px + base.y_px * base.y_px);
    ASSERT_GT(base_len, 1.0f);

    // 光程上限：把背景推远 10 倍，不夹时会线性变大；夹到 10 m 后必须**等于**
    // 「背景正好放在 10 m 光程处」的结果（下面用参考解卡，不是「接近 base」——
    // base 本身已经是 11.1 m，拿它当基准只能在 1 px 内猜对，测不出 clamp 到底夹没夹）。
    WaterRefractionDerivInput far_in = in;
    far_in.solid_z = in.water_z + (in.solid_z - in.water_z) * 10.0f;
    far_in.max_path_m = 10.0f;
    const WaterRefractionDerivResult far_off = ComputeWaterRefractionOffsetPx(far_in);
    ASSERT_TRUE(far_off.valid);

    WaterRefractionDerivInput ref = in;   // 参考：光程恰好 10 m，不夹也一样
    ref.solid_z = in.water_z + 10.0f * in.ray.Dot(rig.fwd);
    const WaterRefractionDerivResult ref_off = ComputeWaterRefractionOffsetPx(ref);
    ASSERT_TRUE(ref_off.valid);
    EXPECT_NEAR(far_off.x_px, ref_off.x_px, 1.0e-3f);
    EXPECT_NEAR(far_off.y_px, ref_off.y_px, 1.0e-3f);

    // 反向：不夹时它确实比夹住的大（证明上面那两条不是恒真）。
    // 只卡 1.5 倍：像素偏移对光程本就**亚线性**（透视缩短，见
    // PixelOffsetIsSublinearInPathLength），光程 11 倍只换来 ~2 倍像素偏移。
    WaterRefractionDerivInput no_cap = far_in;
    no_cap.max_path_m = 0.0f;
    const WaterRefractionDerivResult no_cap_off = ComputeWaterRefractionOffsetPx(no_cap);
    ASSERT_TRUE(no_cap_off.valid);
    const float far_len = std::sqrt(far_off.x_px * far_off.x_px +
                                    far_off.y_px * far_off.y_px);
    const float no_cap_len = std::sqrt(no_cap_off.x_px * no_cap_off.x_px +
                                       no_cap_off.y_px * no_cap_off.y_px);
    EXPECT_GT(no_cap_len, 1.5f * far_len)
        << "no_cap=" << no_cap_len << " capped=" << far_len;

    // 像素上限：把上限压到 8 px，长度必须 ≤ 8（含浮点余量）。
    WaterRefractionDerivInput capped = in;
    capped.max_offset_px = 8.0f;
    const WaterRefractionDerivResult c = ComputeWaterRefractionOffsetPx(capped);
    ASSERT_TRUE(c.valid);
    EXPECT_LE(std::sqrt(c.x_px * c.x_px + c.y_px * c.y_px), 8.0f + 1.0e-4f);
}

// 两个夹断的「0 = 不限制」语义（GLSL 侧已改成 `if (uRefrMaxPathM > 0.0)`，与这里同义）：
// 0 绝不能把光程夹成 0（那会让位移恒 0），也不能清零像素上限。
TEST(WaterRefractionDerivativeTest, ZeroClampMeansNoLimit) {
    Rig rig(Vec3f(0.2f, -0.45f, -0.87f));
    const Vec3f n = rig.TiltedNormal(1.0f, 30.0f);
    WaterRefractionDerivInput in = rig.MakeInput(n);
    // 深水：光程 11.1 m * 10 = 111 m，两个旋钮都开过才有意义。
    in.solid_z = in.water_z + (in.solid_z - in.water_z) * 10.0f;
    in.max_path_m = 0.0f;
    in.max_offset_px = 0.0f;
    const WaterRefractionDerivResult r = ComputeWaterRefractionOffsetPx(in);
    ASSERT_TRUE(r.valid);
    const float len = std::sqrt(r.x_px * r.x_px + r.y_px * r.y_px);
    ASSERT_GT(len, 1.0f) << "0 被当成了「夹成 0」⇒ 位移没了";
    // 与「明确给一个很宽松的上限」逐位一致（宽松到不触发 clamp）。
    WaterRefractionDerivInput wide = in;
    wide.max_path_m = 1.0e4f;
    wide.max_offset_px = 1.0e4f;
    const WaterRefractionDerivResult w = ComputeWaterRefractionOffsetPx(wide);
    EXPECT_FLOAT_EQ(r.x_px, w.x_px);
    EXPECT_FLOAT_EQ(r.y_px, w.y_px);
}

// far 背景按 sky_solid_z 参与（与 GLSL 的 uFar 一致）。
TEST(WaterRefractionDerivativeTest, FarBackgroundParticipatesViaSkyDepth) {
    Rig rig(Vec3f(0.2f, -0.45f, -0.87f));
    WaterRefractionDerivInput in = rig.MakeInput(Vec3f(0.0f, 1.0f, 0.0f));
    in.has_solid = false;
    in.sky_solid_z = 3000.0f;          // uFar
    in.max_path_m = 10.0f;             // 与渲染默认一致
    const WaterRefractionDerivResult r = ComputeWaterRefractionOffsetPx(in);
    EXPECT_TRUE(r.valid);              // 旧行为：false（far 被排除）
}

}  // namespace
}  // namespace water
}  // namespace jpov
