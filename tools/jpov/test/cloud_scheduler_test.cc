// CloudServer CPU 调度器单测（M1：无 GL / 无 TextureManager）。
//
// 对应设计文档 §7 的 step 域契约：
//   · W/U 公式（§7.4）；
//   · boot 恰 boot_up_steps 步完成，并在同一步 Progress == total 且 Output 可用；
//   · 稳态每个 key 恰 steps_per_key 步（dirty / clean 两种分配）；
//   · 每阶段内的带区间无缺口、无重叠，覆盖 [0, len)；
//   · Reset() 回到 boot 起点。

#include <algorithm>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "tools/jpov/src/skydome/cloud_server.h"

namespace jpov {
namespace {

using Task = CloudStepPlan::Task;

// 校验某类任务在 plans 里的带区间：
//   - 按出现顺序首尾相接（无缺口、无重叠）；
//   - 覆盖 [0, total_length)；
//   - present=false 时要求该类任务完全不出现。
void ExpectBandsCover(const std::vector<CloudStepPlan>& plans,
                      Task task,
                      int total_length,
                      const char* label,
                      bool present = true) {
    int expected_begin = 0;
    int count = 0;
    for (const CloudStepPlan& plan : plans) {
        if (plan.task != task) {
            continue;
        }
        ++count;
        EXPECT_GE(plan.band_begin, 0) << label << " #" << count;
        EXPECT_LE(plan.band_begin, plan.band_end) << label << " #" << count;
        EXPECT_EQ(plan.band_begin, expected_begin) << label << " #" << count;
        expected_begin = plan.band_end;
    }
    if (!present) {
        EXPECT_EQ(count, 0) << label << " 不应出现";
        return;
    }
    EXPECT_GT(count, 0) << label << " 应至少出现一次";
    EXPECT_EQ(expected_begin, total_length) << label << " 未覆盖到末端";
}

// 跑完 boot；out 非空时收集每一步计划。
void RunBoot(CloudScheduler* scheduler,
             int boot_up_steps,
             std::vector<CloudStepPlan>* out = nullptr) {
    for (int i = 0; i < boot_up_steps; ++i) {
        const CloudStepPlan plan = scheduler->Advance(false);
        ASSERT_TRUE(plan.is_boot) << "step " << i;
        if (out != nullptr) {
            out->push_back(plan);
        }
    }
    ASSERT_TRUE(scheduler->OutputReady());
}

TEST(CloudSchedulerTest, WorkUnitsMatchDesignModel) {
    // 默认配置：2K equirect / 128^3 噪声 / 256x256x32 LUT / 16 tap / 96 步 / B=10。
    const CloudServerConfig cfg;
    const CloudWorkUnits u = ComputeCloudWorkUnits(cfg);
    EXPECT_EQ(u.upload, 2097152ull);         // 128^3
    EXPECT_EQ(u.lut, 35651584ull);           // 256*256*32*(1+16)
    EXPECT_EQ(u.march, 201326592ull);        // 2048*1024*96
    EXPECT_EQ(u.boot_total, 239075328ull);   // upload + lut + march
    EXPECT_EQ(u.key_worst, 236978176ull);    // lut + march
    EXPECT_EQ(u.u_boot, 23907533ull);        // ceil(boot_total / 10)
    EXPECT_EQ(u.u_key, 23697818ull);         // ceil(key_worst / 10)

    // 半分辨率档：W_lut（35.7M）反超 W_march（19.7M），验证预算不是固定阶段占比。
    CloudServerConfig half;
    half.equirect_width = 640;
    half.equirect_height = 320;
    const CloudWorkUnits half_units = ComputeCloudWorkUnits(half);
    EXPECT_EQ(half_units.upload, u.upload);
    EXPECT_EQ(half_units.lut, u.lut);
    EXPECT_EQ(half_units.march, 19660800ull);  // 640*320*96
    EXPECT_EQ(half_units.boot_total, u.upload + u.lut + 19660800ull);
}

TEST(CloudSchedulerTest, BootExactlyBootUpStepsAndPublishesOnLast) {
    const CloudServerConfig cfg;
    CloudScheduler scheduler(cfg);
    const CloudWorkUnits u = ComputeCloudWorkUnits(cfg);

    EXPECT_EQ(scheduler.BuildProgress().completed_units, 0u);
    EXPECT_EQ(scheduler.BuildProgress().total_units, u.boot_total);
    EXPECT_FALSE(scheduler.OutputReady());

    std::vector<CloudStepPlan> plans;
    uint64_t completed = 0;
    for (int step = 0; step < cfg.boot_up_steps; ++step) {
        const CloudStepPlan plan = scheduler.Advance(false /*boot 忽略*/);
        EXPECT_TRUE(plan.is_boot);
        EXPECT_NE(plan.task, Task::kNone);
        EXPECT_EQ(plan.key_end, step == cfg.boot_up_steps - 1);

        completed += plan.work_units;
        EXPECT_EQ(scheduler.BuildProgress().completed_units, completed);
        if (step < cfg.boot_up_steps - 1) {
            EXPECT_LT(completed, u.boot_total);
            EXPECT_FALSE(scheduler.OutputReady()) << "step " << step;
        } else {
            EXPECT_EQ(completed, u.boot_total);
            EXPECT_TRUE(scheduler.OutputReady());
        }
        plans.push_back(plan);
    }
    EXPECT_EQ(scheduler.BuildProgress().completed_units, u.boot_total);

    // 默认配置的 boot 分配：1 步上传 + 2 步 LUT + 7 步积分。
    int upload_steps = 0;
    int lut_steps = 0;
    int march_steps = 0;
    uint64_t upload_work = 0;
    uint64_t lut_work = 0;
    uint64_t march_work = 0;
    for (const CloudStepPlan& plan : plans) {
        switch (plan.task) {
            case Task::kUploadNoise:
                ++upload_steps;
                upload_work += plan.work_units;
                break;
            case Task::kBakeLut:
                ++lut_steps;
                lut_work += plan.work_units;
                break;
            case Task::kMarch:
                ++march_steps;
                march_work += plan.work_units;
                break;
            case Task::kNone:
                FAIL() << "boot 步不应有 kNone";
                break;
        }
    }
    EXPECT_EQ(upload_steps, 1);
    EXPECT_EQ(lut_steps, 2);
    EXPECT_EQ(march_steps, 7);
    EXPECT_EQ(upload_work, u.upload);
    EXPECT_EQ(lut_work, u.lut);
    EXPECT_EQ(march_work, u.march);

    // 阶段顺序：上传 → LUT → 积分；带区间各自完整覆盖。
    ExpectBandsCover(plans, Task::kUploadNoise, cfg.noise_resolution, "boot upload");
    ExpectBandsCover(plans, Task::kBakeLut, cfg.lut_depth, "boot lut");
    ExpectBandsCover(plans, Task::kMarch, cfg.max_march_steps, "boot march");
    EXPECT_EQ(plans[0].task, Task::kUploadNoise);
    EXPECT_EQ(plans[1].task, Task::kBakeLut);
    EXPECT_EQ(plans[2].task, Task::kBakeLut);
    EXPECT_EQ(plans[3].task, Task::kMarch);

    // 首个 key 从 boot 的第一段 LUT 开始，最后一步结束；全程与初始 LUT 同 snapshot。
    EXPECT_FALSE(plans[0].key_begin);
    EXPECT_FALSE(plans[0].lut_dirty);
    EXPECT_TRUE(plans[1].key_begin);
    for (size_t i = 1; i < plans.size(); ++i) {
        EXPECT_TRUE(plans[i].lut_dirty) << "boot plan #" << i;
        if (i != 1) {
            EXPECT_FALSE(plans[i].key_begin) << "boot plan #" << i;
        }
        if (i != plans.size() - 1) {
            EXPECT_FALSE(plans[i].key_end) << "boot plan #" << i;
        }
    }
    EXPECT_TRUE(plans.back().key_end);
}

TEST(CloudSchedulerTest, DirtyKeyTakesExactlyBSteps) {
    const CloudServerConfig cfg;
    CloudScheduler scheduler(cfg);
    const CloudWorkUnits u = ComputeCloudWorkUnits(cfg);
    RunBoot(&scheduler, cfg.boot_up_steps);

    std::vector<CloudStepPlan> plans;
    for (int i = 0; i < cfg.steps_per_key; ++i) {
        // 首步传 dirty=true；后续步故意交替传值，验证非 key 首步忽略该参数。
        const bool ignored_arg = (i % 2 == 0);
        const CloudStepPlan plan = scheduler.Advance(i == 0 ? true : ignored_arg);
        EXPECT_FALSE(plan.is_boot);
        EXPECT_NE(plan.task, Task::kNone);
        EXPECT_TRUE(plan.lut_dirty);
        EXPECT_EQ(plan.key_begin, i == 0);
        EXPECT_EQ(plan.key_end, i == cfg.steps_per_key - 1);
        // 稳态不改 BuildProgress。
        EXPECT_EQ(scheduler.BuildProgress().completed_units, u.boot_total);
        plans.push_back(plan);
    }

    // 2K/16tap/B=10：b_lut = ceil(10*35.7M/237.0M) = 2，b_march = 8。
    int lut_steps = 0;
    int march_steps = 0;
    uint64_t lut_work = 0;
    uint64_t march_work = 0;
    for (const CloudStepPlan& plan : plans) {
        if (plan.task == Task::kBakeLut) {
            ++lut_steps;
            lut_work += plan.work_units;
        } else if (plan.task == Task::kMarch) {
            ++march_steps;
            march_work += plan.work_units;
        } else {
            FAIL() << "dirty key 只应由 LUT / march 步组成";
        }
    }
    EXPECT_EQ(lut_steps, 2);
    EXPECT_EQ(march_steps, 8);
    EXPECT_EQ(lut_work, u.lut);
    EXPECT_EQ(march_work, u.march);
    ExpectBandsCover(plans, Task::kBakeLut, cfg.lut_depth, "dirty key lut");
    ExpectBandsCover(plans, Task::kMarch, cfg.max_march_steps, "dirty key march");
    // 先 LUT 后积分。
    EXPECT_EQ(plans[0].task, Task::kBakeLut);
    EXPECT_EQ(plans[1].task, Task::kBakeLut);
    EXPECT_EQ(plans[2].task, Task::kMarch);
}

TEST(CloudSchedulerTest, DirtyKeyBalancesActualBandPeak) {
    // W_lut = lut_depth * w_lut_layer = 2 * 2 = 4；W_march = 5 * 2 = 10；B = 4。
    // 纯比例 ceil 会给 b_lut=2（LUT 2 步、积分 2 步：峰值 ceil(5/2)*2 = 6），
    // 但按实际带取整，b_lut=1（LUT 1 步 4、积分 3 步峰值 ceil(5/3)*2 = 4）更平摊。
    CloudServerConfig cfg;
    cfg.equirect_width = 2;
    cfg.equirect_height = 1;
    cfg.noise_resolution = 2;
    cfg.lut_width = 1;
    cfg.lut_height = 1;
    cfg.lut_depth = 2;
    cfg.sun_taps = 1;
    cfg.max_march_steps = 5;
    cfg.steps_per_key = 4;
    cfg.boot_up_steps = 3;
    CloudScheduler scheduler(cfg);
    RunBoot(&scheduler, cfg.boot_up_steps);

    int lut_steps = 0;
    int march_steps = 0;
    uint64_t peak_step_work = 0;
    for (int i = 0; i < cfg.steps_per_key; ++i) {
        const CloudStepPlan plan = scheduler.Advance(i == 0);
        if (plan.task == Task::kBakeLut) {
            ++lut_steps;
        } else if (plan.task == Task::kMarch) {
            ++march_steps;
        }
        peak_step_work = std::max(peak_step_work, plan.work_units);
    }
    EXPECT_EQ(lut_steps, 1);
    EXPECT_EQ(march_steps, 3);
    EXPECT_EQ(peak_step_work, 4ull);
}

TEST(CloudSchedulerTest, CleanKeyTakesExactlyBSteps) {
    const CloudServerConfig cfg;
    CloudScheduler scheduler(cfg);
    const CloudWorkUnits u = ComputeCloudWorkUnits(cfg);
    RunBoot(&scheduler, cfg.boot_up_steps);

    std::vector<CloudStepPlan> plans;
    for (int i = 0; i < cfg.steps_per_key; ++i) {
        // 首步传 dirty=false；后续步故意传 true，验证非 key 首步忽略该参数。
        const bool ignored_arg = (i % 2 == 1);
        const CloudStepPlan plan = scheduler.Advance(i == 0 ? false : ignored_arg);
        EXPECT_FALSE(plan.is_boot);
        EXPECT_EQ(plan.task, Task::kMarch);
        EXPECT_FALSE(plan.lut_dirty);
        EXPECT_EQ(plan.key_begin, i == 0);
        EXPECT_EQ(plan.key_end, i == cfg.steps_per_key - 1);
        plans.push_back(plan);
    }

    uint64_t march_work = 0;
    for (const CloudStepPlan& plan : plans) {
        march_work += plan.work_units;
    }
    EXPECT_EQ(march_work, u.march);
    ExpectBandsCover(plans, Task::kBakeLut, cfg.lut_depth, "clean key lut", false);
    ExpectBandsCover(plans, Task::kMarch, cfg.max_march_steps, "clean key march");

    // 96 不能被 10 整除：带长 9/10 交替，但总和仍为 96。
    int non_empty_bands = 0;
    for (const CloudStepPlan& plan : plans) {
        if (plan.band_end > plan.band_begin) {
            ++non_empty_bands;
        }
    }
    EXPECT_EQ(non_empty_bands, cfg.steps_per_key);
}

TEST(CloudSchedulerTest, MultipleKeysKeepBoundariesAndCoverage) {
    const CloudServerConfig cfg;
    CloudScheduler scheduler(cfg);
    const CloudWorkUnits u = ComputeCloudWorkUnits(cfg);
    RunBoot(&scheduler, cfg.boot_up_steps);

    const std::vector<bool> dirty_flags = {true, false, true, true, false};
    for (size_t key = 0; key < dirty_flags.size(); ++key) {
        const bool dirty = dirty_flags[key];
        std::vector<CloudStepPlan> plans;
        for (int i = 0; i < cfg.steps_per_key; ++i) {
            const CloudStepPlan plan = scheduler.Advance(i == 0 ? dirty : !dirty);
            EXPECT_EQ(plan.key_begin, i == 0) << "key " << key << " step " << i;
            EXPECT_EQ(plan.key_end, i == cfg.steps_per_key - 1)
                << "key " << key << " step " << i;
            EXPECT_EQ(plan.lut_dirty, dirty) << "key " << key << " step " << i;
            EXPECT_FALSE(plan.is_boot);
            plans.push_back(plan);
        }
        uint64_t work = 0;
        for (const CloudStepPlan& plan : plans) {
            work += plan.work_units;
        }
        EXPECT_EQ(work, dirty ? u.key_worst : u.march) << "key " << key;
        ExpectBandsCover(plans, Task::kBakeLut, cfg.lut_depth,
                         dirty ? "dirty key lut" : "clean key lut", dirty);
        ExpectBandsCover(plans, Task::kMarch, cfg.max_march_steps, "key march");
        EXPECT_EQ(scheduler.BuildProgress().completed_units, u.boot_total);
        EXPECT_TRUE(scheduler.OutputReady());
    }
}

TEST(CloudSchedulerTest, ResetReturnsToBootStart) {
    const CloudServerConfig cfg;
    CloudScheduler scheduler(cfg);
    const CloudWorkUnits u = ComputeCloudWorkUnits(cfg);

    std::vector<CloudStepPlan> first_boot;
    RunBoot(&scheduler, cfg.boot_up_steps, &first_boot);
    // 进入稳态走一半 key，再 Reset。
    for (int i = 0; i < cfg.steps_per_key / 2; ++i) {
        scheduler.Advance(true);
    }
    ASSERT_TRUE(scheduler.OutputReady());

    scheduler.Reset();
    EXPECT_FALSE(scheduler.OutputReady());
    EXPECT_EQ(scheduler.BuildProgress().completed_units, 0u);
    EXPECT_EQ(scheduler.BuildProgress().total_units, u.boot_total);

    std::vector<CloudStepPlan> second_boot;
    RunBoot(&scheduler, cfg.boot_up_steps, &second_boot);
    ASSERT_EQ(second_boot.size(), first_boot.size());
    for (size_t i = 0; i < first_boot.size(); ++i) {
        EXPECT_EQ(second_boot[i].task, first_boot[i].task) << "step " << i;
        EXPECT_EQ(second_boot[i].band_begin, first_boot[i].band_begin) << "step " << i;
        EXPECT_EQ(second_boot[i].band_end, first_boot[i].band_end) << "step " << i;
        EXPECT_EQ(second_boot[i].work_units, first_boot[i].work_units) << "step " << i;
    }
    EXPECT_EQ(scheduler.BuildProgress().completed_units, u.boot_total);
    EXPECT_TRUE(scheduler.OutputReady());
}

TEST(CloudSchedulerTest, ArbitraryConfigsKeepStepContracts) {
    struct ConfigCase {
        const char* name;
        CloudServerConfig config;
    };
    std::vector<ConfigCase> cases;

    // 极小 + 步数多于带数：触发带长度不足时的空带分支（B > max_march_steps）。
    {
        CloudServerConfig c;
        c.equirect_width = 8;
        c.equirect_height = 4;
        c.noise_resolution = 5;
        c.lut_width = 3;
        c.lut_height = 3;
        c.lut_depth = 4;
        c.sun_taps = 2;
        c.max_march_steps = 3;
        c.steps_per_key = 5;
        c.boot_up_steps = 3;
        cases.push_back({"tiny_with_empty_bands", c});
    }
    // upload 主导 + boot 只有 3 步：触发 b_upload 的上限 clamp（剩余阶段仍各 1 步）。
    {
        CloudServerConfig c;
        c.equirect_width = 2;
        c.equirect_height = 1;
        c.noise_resolution = 16;
        c.lut_width = 1;
        c.lut_height = 1;
        c.lut_depth = 1;
        c.sun_taps = 1;
        c.max_march_steps = 1;
        c.steps_per_key = 2;
        c.boot_up_steps = 3;
        cases.push_back({"upload_dominant_boot3", c});
    }
    // boot 步数多到超过各维度：三个阶段都出现空带。
    {
        CloudServerConfig c;
        c.equirect_width = 8;
        c.equirect_height = 4;
        c.noise_resolution = 5;
        c.lut_width = 3;
        c.lut_height = 3;
        c.lut_depth = 4;
        c.sun_taps = 2;
        c.max_march_steps = 3;
        c.steps_per_key = 5;
        c.boot_up_steps = 20;
        cases.push_back({"tiny_boot20_many_empty_bands", c});
    }
    // boot 步数较大 + 720p 半分辨率（W_lut 占比高）。
    {
        CloudServerConfig c;
        c.equirect_width = 640;
        c.equirect_height = 320;
        c.boot_up_steps = 60;
        cases.push_back({"half_720p_boot60", c});
    }
    // 4K 档（W_march 占绝对主导，dirty key 的 b_lut = 1）。
    {
        CloudServerConfig c;
        c.equirect_width = 4096;
        c.equirect_height = 2048;
        cases.push_back({"4k", c});
    }

    for (const ConfigCase& item : cases) {
        const CloudServerConfig& cfg = item.config;
        SCOPED_TRACE(item.name);
        CloudScheduler scheduler(cfg);
        const CloudWorkUnits u = ComputeCloudWorkUnits(cfg);

        std::vector<CloudStepPlan> boot_plans;
        for (int i = 0; i < cfg.boot_up_steps; ++i) {
            const CloudStepPlan plan = scheduler.Advance(false);
            EXPECT_TRUE(plan.is_boot) << "step " << i;
            EXPECT_EQ(scheduler.OutputReady(), i == cfg.boot_up_steps - 1);
            boot_plans.push_back(plan);
        }
        EXPECT_TRUE(scheduler.OutputReady());
        EXPECT_EQ(scheduler.BuildProgress().completed_units, u.boot_total);
        ExpectBandsCover(boot_plans, Task::kUploadNoise, cfg.noise_resolution, "boot upload");
        ExpectBandsCover(boot_plans, Task::kBakeLut, cfg.lut_depth, "boot lut");
        ExpectBandsCover(boot_plans, Task::kMarch, cfg.max_march_steps, "boot march");
        uint64_t boot_work = 0;
        for (const CloudStepPlan& plan : boot_plans) {
            boot_work += plan.work_units;
        }
        EXPECT_EQ(boot_work, u.boot_total);

        for (bool dirty : {true, false}) {
            std::vector<CloudStepPlan> key_plans;
            for (int i = 0; i < cfg.steps_per_key; ++i) {
                const CloudStepPlan plan = scheduler.Advance(i == 0 ? dirty : false);
                EXPECT_EQ(plan.key_begin, i == 0);
                EXPECT_EQ(plan.key_end, i == cfg.steps_per_key - 1);
                EXPECT_EQ(plan.lut_dirty, dirty);
                key_plans.push_back(plan);
            }
            uint64_t key_work = 0;
            for (const CloudStepPlan& plan : key_plans) {
                key_work += plan.work_units;
            }
            EXPECT_EQ(key_work, dirty ? u.key_worst : u.march);
            ExpectBandsCover(key_plans, Task::kBakeLut, cfg.lut_depth,
                             dirty ? "dirty key lut" : "clean key lut", dirty);
            ExpectBandsCover(key_plans, Task::kMarch, cfg.max_march_steps, "key march");
        }
    }
}

}  // namespace
}  // namespace jpov
