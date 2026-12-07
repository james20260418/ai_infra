// JPOV 水皮 gold（场景 4「海面选型场」+ 远景帆船）—— 共享场景 / 机位 / 参数
//
// 目的：给「水皮 V2 + 水皮 SSR + 未解析主波横向拉丝」这条链路留**成图基线**。
// 之前水皮只有 CPU↔GPU 对拍（数学）与 V1/V2 平面等价（逐像素），没有一张"整帧观感"
// 的基线 —— 于是像"拉丝位移的符号/量级""query 法线谱截断口径"这类改动没有验收手段。
//
// 为什么用场景 4 + 帆船：它是唯一"水面 + 远物 + 掠射倒影带"同时在线的场景。帆船
// （20k 三角、桅顶 24 m、离相机 ~100 m）正好落在倒影带里，倒影一挪就能看出来；
// 立柱/岸边这类近物在掠射时会被视锥裁掉。
//
// ⚠️ 参数**全部在这里钉死**（gold 不能依赖面板默认值）。这里钉的就是 Danis
// 2026-11-30 给的「水皮默认/推荐参数」：
//   S = 4；着色谱截断 主波 0 / 细节波 1；SSR query 谱截断 1 / 1；横向拉丝开。
//
// 机位 4 个（覆盖近/中/远与不同俯角）：掠射 10°/18 m、20°/25 m、25°/20 m、35°/60 m。
// 全部朝帆船方位（= 默认机位的方位），保证倒影带里有可读形状。

#ifndef JPOV_TEST_WATER_JPOV_WATER_GOLD_COMMON_H_
#define JPOV_TEST_WATER_JPOV_WATER_GOLD_COMMON_H_

#include <cmath>
#include <string>

#include <glog/logging.h>

#include "tools/jpov/demo/skylight_viewer_app.h"
#include "tools/jpov/include/jpov/jpov.h"
#include "tools/jpov/test/test_utils.h"

namespace jpov_water_gold {

// 冻结时刻（秒）：gold 必须逐帧一致 ⇒ 时间不能走。
inline constexpr float kWaveTimeS = 7.0f;
// 帆船离场景原点的距离（米）—— 与查看器默认一致。
inline constexpr float kShipDistanceM = 72.0f;

struct WaterGoldCase {
    const char* name = "";
    float phi_deg = 25.0f;   // 相机俯角
    float R_m = 25.0f;       // 相机距离
};

inline constexpr WaterGoldCase kCases[4] = {
    {"ship_graze_10d_18m", 10.0f, 18.0f},
    {"ship_20d_25m", 20.0f, 25.0f},
    {"ship_25d_20m", 25.0f, 20.0f},
    {"ship_35d_60m", 35.0f, 60.0f},
};

inline std::string GoldFileName(const WaterGoldCase& c) {
    return std::string("water_gold_") + c.name + "_1280x720.png";
}

// 装配场景 4 + 帆船，并把「水皮默认/推荐参数」钉死。
// Pre-condition: app.Init() 已调用。
inline void AssembleOcean(jpov_skylight::SkylightApp& app) {
    app.SetShowPanel(false);
    app.SetShowScene(true);
    app.InstallBaseScene();  // 标定场的 mesh/材质（场景 4 画立柱也要它们）
    app.SetOceanLab(true);   // 场景 4：海面谱 / 水位 / 默认太阳 / 默认机位
    // 帆船：用测试资产目录里的绝对路径（exe 旁那份是给交互式用的）。
    app.InstallShip(jpov::GetModelsDir() + "/scene/scene_assets/dutch_ship.glb");
    CHECK(!app.ship_.obj.empty())
        << "帆船资产加载失败（gold 需要它当倒影靶子）: "
        << jpov::GetModelsDir() << "/scene/scene_assets/dutch_ship.glb";
    app.SetShipDistance(kShipDistanceM);

    // 时间冻结（gold 的可复现性）。
    app.SetWaterWaveTime(kWaveTimeS);

    // ── 水皮默认/推荐参数（2026-11-30 Danis 定）──
    app.SetWaterSkinV2Samples(4);
    app.SetWaterSkinV2TruncateMain(0.0f);      // 着色：主波不截断
    app.SetWaterSkinV2TruncateDetail(1.0f);    // 着色：细节波按 3~8 px 线
    app.water_ssr_truncate_main_px_ = 1.0f;    // SSR query：主波 3~8 px 线
    app.water_ssr_truncate_detail_px_ = 1.0f;  // SSR query：细节波 3~8 px 线
    app.water_ssr_streak_ = true;              // 未解析主波的横向拉丝
    app.water_ssr_clamp_normal_ = true;        // query 法线钳到地平线
    app.SetWaterSsrDownscaleN(2.0f);           // 1/2 分辨率
    app.SetWaterSsr(true);
    // 这份 gold 是「水皮 + SSR」的基线：钉在 V1 合成器 / 关折射。
    // （viewer 的交互默认已改成 V2 + 折射，测试不能跟着漂。）
    app.SetCompositeV2(false);
    app.SetWaterRefraction(false);
}

// 设机位（方位沿用"朝帆船/朝太阳"的默认方位，只改俯角与距离）。
// Pre-condition: AssembleOcean 已调用。
inline void ApplyCase(jpov_skylight::SkylightApp& app, const WaterGoldCase& c) {
    constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
    app.view_ = jpov_viewer::DefaultView();
    app.view_.phi = static_cast<double>(c.phi_deg) * kDegToRad;
    app.view_.R = static_cast<double>(c.R_m);
    app.view_.theta = (static_cast<double>(app.deg_.sun_azim_deg) - 180.0) * kDegToRad;
}

}  // namespace jpov_water_gold

#endif  // JPOV_TEST_WATER_JPOV_WATER_GOLD_COMMON_H_
