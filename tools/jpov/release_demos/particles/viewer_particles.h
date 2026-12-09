// viewer_particles.h — 与 particle viewer 同源的粒子发射/模拟内核（demo 本地拷贝）
//
// 为什么是拷贝：release demo 只能用发布包（dist）的公共头编译，而 ParticleEmitter
// 住在 tools/jpov/src/particles/particle_system.{h,cc}（不在 dist）。为了让本 demo
// 里火焰/烟/火星的**发射逻辑与参数**和 tools/jpov/demo/jpov_particle_viewer 完全
// 一致，这里把那个内核原样搬过来，只做两件事：
//   1. 去掉 glog / CHECK（demo 不引入日志依赖）；
//   2. 换到 demo_particles 命名空间（避免与将来公开的同名类型 ODR 冲突）。
// 逻辑（随机数、锥形采样、湍流、积分、flipbook 解帧）逐行照抄，未改行为。
// 以后内核有改动，请以 src/particles/particle_system.{h,cc} 为准同步本文件。

#ifndef JPOV_RELEASE_DEMOS_PARTICLES_VIEWER_PARTICLES_H_
#define JPOV_RELEASE_DEMOS_PARTICLES_VIEWER_PARTICLES_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "jpov/jpov.h"

namespace demo_particles {

using jpov::AlignMode;
using jpov::Color;
using jpov::ParticleInstance;
using jpov::Vec3f;

// ==================== 确定性随机 ====================

class Rng {
public:
    explicit Rng(uint64_t seed) : state_(seed + 0x9E3779B97F4A7C15ull) {}

    uint64_t NextU64() {
        state_ += 0x9E3779B97F4A7C15ull;
        uint64_t z = state_;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }

    float Next01() {
        return static_cast<float>(NextU64() >> 40) * (1.0f / 16777216.0f);
    }

    float Range(float lo, float hi) {
        if (hi <= lo) {
            return lo;
        }
        return lo + (hi - lo) * Next01();
    }

private:
    uint64_t state_;
};

// ==================== 曲线 / 渐变 ====================

struct RangeF {
    float min = 0.0f;
    float max = 0.0f;

    float Sample(Rng& rng) const { return rng.Range(min, max); }
};

struct Curve {
    struct Key {
        float t = 0.0f;
        float v = 0.0f;
    };
    std::vector<Key> keys;

    float Eval(float t) const {
        if (keys.empty()) {
            return 0.0f;
        }
        if (t <= keys.front().t) {
            return keys.front().v;
        }
        if (t >= keys.back().t) {
            return keys.back().v;
        }
        for (size_t i = 1; i < keys.size(); ++i) {
            if (t <= keys[i].t) {
                const float t0 = keys[i - 1].t;
                const float t1 = keys[i].t;
                const float span = (t1 > t0) ? (t1 - t0) : 1.0f;
                const float f = (t - t0) / span;
                return keys[i - 1].v + (keys[i].v - keys[i - 1].v) * f;
            }
        }
        return keys.back().v;
    }
};

struct Gradient {
    struct Key {
        float t = 0.0f;
        Color c;
    };
    std::vector<Key> keys;

    Color Eval(float t) const {
        if (keys.empty()) {
            return Color{1.0f, 1.0f, 1.0f, 1.0f};
        }
        if (t <= keys.front().t) {
            return keys.front().c;
        }
        if (t >= keys.back().t) {
            return keys.back().c;
        }
        for (size_t i = 1; i < keys.size(); ++i) {
            if (t <= keys[i].t) {
                const float t0 = keys[i - 1].t;
                const float t1 = keys[i].t;
                const float span = (t1 > t0) ? (t1 - t0) : 1.0f;
                const float f = (t - t0) / span;
                const Color& a = keys[i - 1].c;
                const Color& b = keys[i].c;
                return Color{a.r + (b.r - a.r) * f,
                             a.g + (b.g - a.g) * f,
                             a.b + (b.b - a.b) * f,
                             a.a + (b.a - a.a) * f};
            }
        }
        return keys.back().c;
    }
};

// ==================== 配置枚举 ====================

enum class ShapeKind : uint8_t { kPoint = 0, kCircle = 1, kCone = 2, kBox = 3 };

// 对齐 Unity Texture Sheet Animation 的 Time Mode。
enum class SheetTimeMode : uint8_t {
    kLifetime = 0,
    kFps = 1,
    kSpeed = 2,
    kRandomStatic = 3,
    kPairMorph = 4,
};

// ==================== 发射器配置 ====================

struct EmitterConfig {
    // ---- 发射 ----
    Vec3f origin = {0.0f, 0.0f, 0.0f};
    float rate = 40.0f;
    int burst = 0;
    ShapeKind shape = ShapeKind::kPoint;
    float radius = 0.1f;
    float cone_half_angle_deg = 20.0f;
    Vec3f box_half = {0.1f, 0.1f, 0.1f};
    Vec3f emit_dir = {0.0f, 1.0f, 0.0f};

    // ---- 出生状态 ----
    RangeF lifetime = {1.0f, 1.4f};
    RangeF speed = {0.6f, 1.0f};
    RangeF size_start = {0.35f, 0.5f};
    RangeF rotation = {0.0f, 6.2831853f};
    RangeF rotation_speed = {0.0f, 0.0f};
    float rotation_speed_decay = 0.0f;
    Color color_start = {1.0f, 0.65f, 0.2f, 1.0f};

    // ---- 受力 ----
    Vec3f gravity = {0.0f, 1.4f, 0.0f};
    float drag = 0.6f;
    bool noise_enabled = false;
    float noise_amp = 0.0f;
    float noise_freq = 1.5f;

    // ---- 生命期演化 ----
    bool use_color_over_life = true;
    Gradient color_over_life;
    bool use_size_over_life = true;
    Curve size_curve;

    // ---- flipbook ----
    bool flipbook = true;
    int tiles_x = 8;
    int tiles_y = 8;
    SheetTimeMode sheet_time_mode = SheetTimeMode::kFps;
    float sheet_fps = 18.0f;
    float sheet_cycles = 1.0f;
    bool start_frame_random = true;
    int pair_len = 2;
    Curve frame_curve;

    // ---- 渲染 ----
    uint32_t texture_id = 0;
    AlignMode align = AlignMode::kVertical;
    bool stretched = false;
    float stretch_scale = 1.0f;
    bool emissive = true;
    float soft_distance = 0.0f;
};

// ==================== 发射器 ====================

class ParticleEmitter {
public:
    ParticleEmitter() = default;
    explicit ParticleEmitter(const EmitterConfig& cfg) : cfg_(cfg) {}

    void Reset(uint32_t seed) {
        rng_ = Rng(seed);
        particles_.clear();
        spawn_accumulator_ = 0.0f;
        primed_ = false;
    }

    void SetConfig(const EmitterConfig& cfg) { cfg_ = cfg; }
    const EmitterConfig& config() const { return cfg_; }

    void Update(float dt, std::vector<ParticleInstance>* out,
                std::vector<Vec3f>* deaths = nullptr) {
        if (out == nullptr || dt < 0.0f) {
            return;
        }
        if (!primed_) {
            for (int i = 0; i < cfg_.burst &&
                            static_cast<int>(particles_.size()) < kMaxLiveParticles;
                 ++i) {
                particles_.push_back(Spawn());
            }
            primed_ = true;
        }

        spawn_accumulator_ += cfg_.rate * dt;
        while (spawn_accumulator_ >= 1.0f) {
            spawn_accumulator_ -= 1.0f;
            if (static_cast<int>(particles_.size()) >= kMaxLiveParticles) {
                spawn_accumulator_ = 0.0f;
                break;
            }
            particles_.push_back(Spawn());
        }

        std::vector<Particle> alive;
        alive.reserve(particles_.size());
        for (Particle& p : particles_) {
            p.age += dt;
            if (p.age >= p.lifetime) {
                if (deaths != nullptr) {
                    deaths->push_back(p.position);
                }
                continue;
            }

            Vec3f accel = cfg_.gravity;
            if (cfg_.noise_enabled && cfg_.noise_amp > 0.0f) {
                const float ph = static_cast<float>(p.seed % 1024u) * 0.00613f;
                const Vec3f q = p.position * cfg_.noise_freq;
                const float nx = std::sin(q.x() * 12.9898f + q.y() * 78.2330f +
                                          q.z() * 37.7190f + ph);
                const float ny = std::sin(q.y() * 39.3468f + q.z() * 11.1350f +
                                          q.x() * 83.1550f + ph * 1.3f);
                const float nz = std::sin(q.z() * 73.1560f + q.x() * 52.2350f +
                                          q.y() * 9.1510f + ph * 1.7f);
                accel = accel + Vec3f(nx, ny, nz) * cfg_.noise_amp;
            }

            p.velocity = p.velocity + accel * dt;
            const float damp = 1.0f - cfg_.drag * dt;
            p.velocity = p.velocity * ((damp < 0.0f) ? 0.0f : damp);
            p.position = p.position + p.velocity * dt;

            const float t = Clamp01(p.age / std::max(p.lifetime, 1e-6f));

            const float spin = p.spin0 * (1.0f - cfg_.rotation_speed_decay * t);
            p.rotation += spin * dt;

            float size = p.size0;
            if (cfg_.use_size_over_life) {
                size = p.size0 * cfg_.size_curve.Eval(t);
            }

            Color color;
            if (cfg_.use_color_over_life) {
                color = cfg_.color_over_life.Eval(t);
            } else {
                color = cfg_.color_start;
                color.a = cfg_.color_start.a * (1.0f - t);
            }

            ParticleInstance inst;
            inst.position = p.position;
            inst.velocity = p.velocity;
            inst.width = size;
            inst.height = size;
            inst.rotation = p.rotation;
            inst.color = color;
            inst.frame = ResolveFrame(p);
            inst.age01 = t;
            out->push_back(inst);

            alive.push_back(p);
        }
        particles_.swap(alive);
    }

    // 在指定位置注入一个粒子（火焰死亡点 → 烟）。
    void SpawnAt(const Vec3f& position) {
        if (static_cast<int>(particles_.size()) >= kMaxLiveParticles) {
            return;
        }
        Vec3f dir = cfg_.emit_dir;
        const float dn = dir.Norm();
        dir = (dn > 1e-6f) ? Vec3f(dir.x() / dn, dir.y() / dn, dir.z() / dn)
                           : Vec3f(0.0f, 1.0f, 0.0f);
        const float sp = cfg_.speed.Sample(rng_);
        const float jx = (rng_.Next01() - 0.5f) * 0.4f;
        const float jz = (rng_.Next01() - 0.5f) * 0.4f;
        particles_.push_back(MakeParticle(position, dir * sp + Vec3f(jx, 0.0f, jz)));
    }

    int live_count() const { return static_cast<int>(particles_.size()); }

private:
    struct Particle {
        Vec3f position;
        Vec3f velocity;
        float age = 0.0f;
        float lifetime = 1.0f;
        float rotation0 = 0.0f;
        float rotation = 0.0f;
        float spin0 = 0.0f;
        float size0 = 0.0f;
        float frame_phase = 0.0f;
        uint32_t seed = 0;
    };

    static constexpr int kMaxLiveParticles = 20000;

    static float Clamp01(float v) {
        return (v < 0.0f) ? 0.0f : ((v > 1.0f) ? 1.0f : v);
    }

    static Vec3f Cross(const Vec3f& a, const Vec3f& b) {
        return Vec3f(a.y() * b.z() - a.z() * b.y(),
                     a.z() * b.x() - a.x() * b.z(),
                     a.x() * b.y() - a.y() * b.x());
    }

    static void OrthonormalBasis(const Vec3f& n, Vec3f* t, Vec3f* b) {
        const Vec3f helper = (std::fabs(n.y()) < 0.99f) ? Vec3f(0.0f, 1.0f, 0.0f)
                                                        : Vec3f(1.0f, 0.0f, 0.0f);
        *t = Cross(helper, n).Unit();
        *b = Cross(n, *t);
    }

    void SampleEmission(Rng& rng, Vec3f* position, Vec3f* direction) {
        Vec3f dir = cfg_.emit_dir;
        const float dn = dir.Norm();
        dir = (dn > 1e-6f) ? Vec3f(dir.x() / dn, dir.y() / dn, dir.z() / dn)
                           : Vec3f(0.0f, 1.0f, 0.0f);

        Vec3f pos = cfg_.origin;
        switch (cfg_.shape) {
            case ShapeKind::kPoint:
                break;
            case ShapeKind::kCircle: {
                const float theta = rng.Next01() * 2.0f * kPi;
                const float r = cfg_.radius * std::sqrt(rng.Next01());
                pos = Vec3f(cfg_.origin.x() + r * std::cos(theta),
                            cfg_.origin.y(),
                            cfg_.origin.z() + r * std::sin(theta));
                break;
            }
            case ShapeKind::kCone: {
                Vec3f t;
                Vec3f b;
                OrthonormalBasis(dir, &t, &b);
                const float theta = rng.Next01() * 2.0f * kPi;
                const float r = cfg_.radius * std::sqrt(rng.Next01());
                Vec3f offset = t * (r * std::cos(theta)) + b * (r * std::sin(theta));
                pos = cfg_.origin + offset;
                const float cos_half =
                    std::cos(cfg_.cone_half_angle_deg * kPi / 180.0f);
                const float cos_t = 1.0f - rng.Next01() * (1.0f - cos_half);
                const float sin_t =
                    std::sqrt(std::max(0.0f, 1.0f - cos_t * cos_t));
                const float phi = rng.Next01() * 2.0f * kPi;
                dir = t * (sin_t * std::cos(phi)) + b * (sin_t * std::sin(phi)) +
                      dir * cos_t;
                const float n2 = dir.Norm();
                if (n2 > 1e-6f) {
                    dir = Vec3f(dir.x() / n2, dir.y() / n2, dir.z() / n2);
                }
                break;
            }
            case ShapeKind::kBox: {
                pos = Vec3f(
                    cfg_.origin.x() + rng.Range(-cfg_.box_half.x(), cfg_.box_half.x()),
                    cfg_.origin.y() + rng.Range(-cfg_.box_half.y(), cfg_.box_half.y()),
                    cfg_.origin.z() + rng.Range(-cfg_.box_half.z(), cfg_.box_half.z()));
                break;
            }
        }
        *position = pos;
        *direction = dir;
    }

    Particle Spawn() {
        Particle p;
        Vec3f dir;
        SampleEmission(rng_, &p.position, &dir);
        const float sp = cfg_.speed.Sample(rng_);
        p.velocity = dir * sp;
        p.lifetime = cfg_.lifetime.Sample(rng_);
        p.rotation0 = cfg_.rotation.Sample(rng_);
        p.rotation = p.rotation0;
        p.spin0 = cfg_.rotation_speed.Sample(rng_);
        p.size0 = cfg_.size_start.Sample(rng_);
        p.frame_phase = cfg_.start_frame_random ? rng_.Next01() : 0.0f;
        p.seed = static_cast<uint32_t>(rng_.NextU64());
        p.age = 0.0f;
        return p;
    }

    Particle MakeParticle(const Vec3f& position, const Vec3f& velocity) {
        Particle p;
        p.position = position;
        p.velocity = velocity;
        p.lifetime = cfg_.lifetime.Sample(rng_);
        p.rotation0 = cfg_.rotation.Sample(rng_);
        p.rotation = p.rotation0;
        p.spin0 = cfg_.rotation_speed.Sample(rng_);
        p.size0 = cfg_.size_start.Sample(rng_);
        p.frame_phase = cfg_.start_frame_random ? rng_.Next01() : 0.0f;
        p.seed = static_cast<uint32_t>(rng_.NextU64());
        p.age = 0.0f;
        return p;
    }

    float ResolveFrame(const Particle& p) const {
        if (!cfg_.flipbook) {
            return 0.0f;
        }
        const int total = cfg_.tiles_x * cfg_.tiles_y;
        const float t = Clamp01(p.age / std::max(p.lifetime, 1e-6f));
        float phase = 0.0f;
        switch (cfg_.sheet_time_mode) {
            case SheetTimeMode::kLifetime: {
                const float f = cfg_.frame_curve.Eval(t) * cfg_.sheet_cycles;
                phase = f - std::floor(f);
                break;
            }
            case SheetTimeMode::kFps: {
                const float f = p.age * cfg_.sheet_fps / static_cast<float>(total) +
                                p.frame_phase;
                phase = f - std::floor(f);
                break;
            }
            case SheetTimeMode::kSpeed: {
                const float sp = p.velocity.Norm();
                const float f = sp * 0.5f + p.frame_phase;
                phase = f - std::floor(f);
                break;
            }
            case SheetTimeMode::kPairMorph: {
                const int plen = (cfg_.pair_len < 2) ? 2 : cfg_.pair_len;
                const int pairs = std::max(1, total / plen);
                int k = static_cast<int>(p.frame_phase * static_cast<float>(pairs));
                k = (k < 0) ? 0 : (k >= pairs ? pairs - 1 : k);
                const float f = static_cast<float>(k * plen) +
                                t * static_cast<float>(plen - 1);
                const float fmax = static_cast<float>(total - 1);
                return (f > fmax) ? fmax : f;
            }
            case SheetTimeMode::kRandomStatic:
                break;
        }
        float frame = phase * static_cast<float>(total);
        if (frame >= static_cast<float>(total)) {
            frame = static_cast<float>(total - 1);
        }
        return frame;
    }

    static constexpr float kPi = 3.14159265358979323846f;

    EmitterConfig cfg_;
    Rng rng_{0};
    std::vector<Particle> particles_;
    float spawn_accumulator_ = 0.0f;
    bool primed_ = false;
};

}  // namespace demo_particles

#endif  // JPOV_RELEASE_DEMOS_PARTICLES_VIEWER_PARTICLES_H_
