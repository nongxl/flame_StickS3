#include "IgnitionEffects.h"
#include "../flame/FlamePalette.h"
#include "../flame/VelocityField.h"
#include <math.h>
#include <string.h>

namespace atmosphere {

namespace {

inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline float smoothstep(float t) {
    const float k = clampf(t, 0.0f, 1.0f);
    return k * k * (3.0f - 2.0f * k);
}

} // namespace

// ─────────────────────────────────────────────────────────────
//  Polish A1: IgnitionSmoke
// ─────────────────────────────────────────────────────────────

IgnitionSmoke::IgnitionSmoke()
    : noisePhaseQ8_(0),
      rngState_(0x6A09E667u) {
    reset();
}

void IgnitionSmoke::reset() {
    memset(particles_, 0, sizeof(particles_));
    noisePhaseQ8_ = 0;
}

uint32_t IgnitionSmoke::nextRand() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return x;
}

float IgnitionSmoke::randFloat(float lo, float hi) {
    const float t = static_cast<float>(nextRand() & 0xFFFFu) / 65535.0f;
    return lo + (hi - lo) * t;
}

uint16_t IgnitionSmoke::alphaBlend565(uint16_t bg, uint8_t r, uint8_t g, uint8_t b, uint8_t alphaQ8, bool swapped) {
    if (alphaQ8 == 0u) {
        return bg;
    }
    if (swapped) {
        bg = flame::FlamePalette::swap16(bg);
    }
    const uint32_t bgR = ((bg >> 11) & 0x1Fu) << 3;
    const uint32_t bgG = ((bg >>  5) & 0x3Fu) << 2;
    const uint32_t bgB = ( bg        & 0x1Fu) << 3;
    const uint32_t inv = 256u - alphaQ8;

    const uint8_t outR = static_cast<uint8_t>((bgR * inv + static_cast<uint32_t>(r) * alphaQ8) >> 8);
    const uint8_t outG = static_cast<uint8_t>((bgG * inv + static_cast<uint32_t>(g) * alphaQ8) >> 8);
    const uint8_t outB = static_cast<uint8_t>((bgB * inv + static_cast<uint32_t>(b) * alphaQ8) >> 8);

    uint16_t out = flame::FlamePalette::rgb565(outR, outG, outB);
    return swapped ? flame::FlamePalette::swap16(out) : out;
}

bool IgnitionSmoke::hasActiveParticles() const {
    for (size_t i = 0; i < kMaxParticles; ++i) {
        if (particles_[i].active) {
            return true;
        }
    }
    return false;
}

void IgnitionSmoke::emit(float cx,
                         float cy,
                         IgnitionSmokePreset preset,
                         float buoyX,
                         float buoyY,
                         float intensityMul) {
    if (intensityMul <= 0.05f) {
        return;
    }

    IgnitionSmokeParticle* slot = nullptr;
    for (size_t i = 0; i < kMaxParticles; ++i) {
        if (!particles_[i].active) {
            slot = &particles_[i];
            break;
        }
    }
    if (slot == nullptr) {
        return;
    }

    const bool isMatch = (preset == IgnitionSmokePreset::MATCHSTICK);
    const float initSpd = isMatch ? randFloat(22.0f, 34.0f) : randFloat(11.0f, 17.0f);

    slot->initX         = cx + randFloat(isMatch ? -2.6f : -1.6f, isMatch ? 2.6f : 1.6f);
    slot->initY         = cy + randFloat(isMatch ? -2.0f : -1.2f, isMatch ? 1.8f : 1.2f);
    slot->x             = slot->initX;
    slot->y             = slot->initY;
    slot->vx            = buoyX * initSpd + randFloat(isMatch ? -6.5f : -3.2f, isMatch ? 6.5f : 3.2f);
    slot->vy            = buoyY * initSpd + randFloat(isMatch ? -3.8f : -2.0f, isMatch ? 3.8f : 2.0f);
    slot->ageMs         = 0u;
    slot->lifetimeMs    = static_cast<uint16_t>(isMatch ? (1050u + (nextRand() % 750u))
                                                        : (1050u + (nextRand() % 700u)));
    slot->width         = isMatch ? randFloat(2.6f, 4.0f) : randFloat(1.0f, 1.6f);
    slot->height        = isMatch ? randFloat(3.2f, 4.8f) : randFloat(1.6f, 2.4f);
    // 淡白烟透明度：火柴刚点燃喷薄更明显饱满，蜡烛保持细微克制
    const float baseOp  = isMatch ? randFloat(0.38f, 0.54f) : randFloat(0.14f, 0.23f);
    slot->opacity       = clampf(baseOp * intensityMul, 0.06f, isMatch ? 0.62f : 0.42f);
    slot->expansion     = isMatch ? randFloat(3.2f, 4.8f) : randFloat(1.2f, 2.0f);
    slot->rotation      = randFloat(-1.0f, 1.0f);
    slot->variationSeed = static_cast<uint8_t>(nextRand() & 0xFFu);
    slot->active        = true;
}

void IgnitionSmoke::update(uint32_t dtMs, float buoyX, float buoyY, float envDisturb) {
    if (dtMs > 100u) {
        dtMs = 100u;
    }
    const float dtSec = static_cast<float>(dtMs) / 1000.0f;

    noisePhaseQ8_ += static_cast<int32_t>((92u * dtMs) / 1000u);
    if (noisePhaseQ8_ >= (1 << 20)) {
        noisePhaseQ8_ -= (1 << 20);
    }

    const float bLen = sqrtf(buoyX * buoyX + buoyY * buoyY);
    const float bx   = (bLen > 0.15f) ? (buoyX / bLen) : 0.0f;
    const float by   = (bLen > 0.15f) ? (buoyY / bLen) : -1.0f;

    for (size_t i = 0; i < kMaxParticles; ++i) {
        IgnitionSmokeParticle& p = particles_[i];
        if (!p.active) {
            continue;
        }
        p.ageMs = static_cast<uint16_t>(p.ageMs + dtMs);
        if (p.ageMs >= p.lifetimeMs) {
            p.active = false;
            continue;
        }

        const float lifeNorm = static_cast<float>(p.ageMs) / static_cast<float>(p.lifetimeMs);
        const int32_t n = flame::VelocityField::sampleSmoothNoise2D(
            static_cast<int32_t>(p.y * 5.0f) + noisePhaseQ8_,
            static_cast<int32_t>(p.variationSeed) << 4,
            1423u + p.variationSeed
        );
        const float curl = (static_cast<float>(n) / 256.0f) * (10.5f + envDisturb * 8.0f);
        const float riseSpd = 17.5f * (1.0f - lifeNorm * 0.35f);

        // 沿真实重力反方向飘升 + 垂直于浮力的柔和随机湍流扭曲
        const float targetVx = bx * riseSpd - by * curl;
        const float targetVy = by * riseSpd + bx * curl * 0.45f;
        p.vx += (targetVx - p.vx) * clampf(2.6f * dtSec, 0.0f, 1.0f);
        p.vy += (targetVy - p.vy) * clampf(2.2f * dtSec, 0.0f, 1.0f);

        p.x      += p.vx * dtSec;
        p.y      += p.vy * dtSec;
        p.width   = clampf(p.width  + p.expansion * dtSec, 1.0f, 9.2f);
        p.height  = clampf(p.height + p.expansion * 0.72f * dtSec, 1.4f, 7.2f);

        if (p.y < -10.0f || p.y > 255.0f || p.x < -12.0f || p.x > 252.0f) {
            p.active = false;
        }
    }
}

void IgnitionSmoke::draw(M5Canvas& canvas, bool byteSwap) const {
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t w = canvas.width();
    const int32_t h = canvas.height();
    if (frameBuf == nullptr || w <= 0 || h <= 0) {
        return;
    }

    for (size_t i = 0; i < kMaxParticles; ++i) {
        const IgnitionSmokeParticle& p = particles_[i];
        if (!p.active) {
            continue;
        }

        const float lifeNorm = static_cast<float>(p.ageMs) / static_cast<float>(p.lifetimeMs);
        // 柔和出现（前 14%）与平滑二次淡出（后 86%），绝不硬切
        const float env = (lifeNorm < 0.14f)
                              ? (lifeNorm / 0.14f)
                              : ((1.0f - lifeNorm) / 0.86f);
        const uint8_t alphaMax = static_cast<uint8_t>(clampf(p.opacity * env * env * 255.0f, 0.0f, 156.0f));
        if (alphaMax < 5u) {
            continue;
        }

        const int32_t cx = static_cast<int32_t>(p.x);
        const int32_t cy = static_cast<int32_t>(p.y);
        const int32_t rx = static_cast<int32_t>(p.width + 0.5f);
        const int32_t ry = static_cast<int32_t>(p.height + 0.5f);
        if (rx < 1 || ry < 1) {
            continue;
        }

        // 斜向扭曲丝状烟缕（非规则圆气泡）
        const float tilt = p.rotation * 0.75f;
        for (int32_t dy = -ry; dy <= ry; ++dy) {
            const int32_t py = cy + dy;
            if (py < 0 || py >= h) continue;
            uint16_t* row = frameBuf + static_cast<uint32_t>(py) * static_cast<uint32_t>(w);
            const int32_t shiftX = static_cast<int32_t>(static_cast<float>(dy) * tilt);

            for (int32_t dx = -rx; dx <= rx; ++dx) {
                const int32_t px = cx + dx + shiftX;
                if (px < 0 || px >= w) continue;

                const float nx = static_cast<float>(dx) / (static_cast<float>(rx) + 0.55f);
                const float ny = static_cast<float>(dy) / (static_cast<float>(ry) + 0.55f);
                const float d2 = nx * nx + ny * ny;
                if (d2 >= 1.0f) continue;

                const float fall = (1.0f - d2) * (1.0f - d2); // 柔边二次衰减
                const uint8_t pixA = static_cast<uint8_t>(static_cast<float>(alphaMax) * fall);
                if (pixA < 4u) continue;

                // 淡白 / 浅灰白（点燃不充分特征色，明显区别于深灰熄灭烟）
                row[px] = alphaBlend565(row[px], 216u, 214u, 208u, pixA, byteSwap);
            }
        }
    }
}

// ─────────────────────────────────────────────────────────────
//  Polish A2: FlameEstablishment
// ─────────────────────────────────────────────────────────────

FlameEstablishment::FlameEstablishment()
    : params_{},
      elapsedMs_(0u),
      ignitionMs_(650u),
      establishingMs_(950u),
      flickerPhaseQ8_(0) {
    reset();
}

void FlameEstablishment::reset() {
    params_.stage             = EstablishStage::IDLE;
    params_.flameHeight       = 0.0f;
    params_.flameWidth        = 0.0f;
    params_.flameIntensity    = 0.0f;
    params_.flameStability    = 0.0f;
    params_.turbulence        = 1.0f;
    params_.flameTipVariation = 0.0f;
    params_.luminosity        = 0.0f;
    elapsedMs_                = 0u;
    flickerPhaseQ8_           = 0;
}

void FlameEstablishment::begin(uint32_t ignitionMs, uint32_t establishingMs) {
    ignitionMs_     = (ignitionMs > 100u) ? ignitionMs : 100u;
    establishingMs_ = (establishingMs > 100u) ? establishingMs : 100u;
    elapsedMs_      = 0u;
    params_.stage   = EstablishStage::IGNITION;
    update(0u);
}

void FlameEstablishment::forceStable() {
    params_.stage             = EstablishStage::STABLE;
    params_.flameHeight       = 1.0f;
    params_.flameWidth        = 1.0f;
    params_.flameIntensity    = 1.0f;
    params_.flameStability    = 1.0f;
    params_.turbulence        = 1.0f;
    params_.flameTipVariation = 0.0f;
    params_.luminosity        = 1.0f;
}

void FlameEstablishment::update(uint32_t dtMs) {
    if (params_.stage == EstablishStage::IDLE || params_.stage == EstablishStage::STABLE) {
        return;
    }

    if (dtMs > 100u) {
        dtMs = 100u;
    }
    elapsedMs_ += dtMs;
    flickerPhaseQ8_ += static_cast<int32_t>((280u * dtMs) / 1000u);
    if (flickerPhaseQ8_ >= (1 << 20)) {
        flickerPhaseQ8_ -= (1 << 20);
    }

    // 非周期微颤噪声：让初生火苗有真实的犹豫、摇曳与呼吸感
    const float jitter = static_cast<float>(
        flame::VelocityField::sampleSmoothNoise2D(flickerPhaseQ8_, 37, 1741u)
    ) / 256.0f; // [-1..+1]

    if (elapsedMs_ < ignitionMs_) {
        params_.stage = EstablishStage::IGNITION;
        const float u = static_cast<float>(elapsedMs_) / static_cast<float>(ignitionMs_);
        const float s = smoothstep(u);

        // 初期小火苗：高度短、窄、根部亮度较高、不稳定度高
        const float rawH = 0.22f + s * 0.30f + jitter * 0.09f * (1.0f - 0.3f * u);
        params_.flameHeight       = clampf(rawH, 0.16f, 0.62f);
        params_.flameWidth        = clampf(0.32f + s * 0.34f + jitter * 0.05f, 0.24f, 0.72f);
        params_.flameIntensity    = clampf(0.30f + s * 0.34f + jitter * 0.07f, 0.22f, 0.74f);
        params_.flameStability    = clampf(0.20f + s * 0.32f, 0.15f, 0.55f);
        params_.turbulence        = clampf(1.48f - s * 0.22f, 1.15f, 1.55f);
        params_.flameTipVariation = clampf(0.42f - s * 0.12f, 0.20f, 0.45f);
        params_.luminosity        = clampf(0.86f + s * 0.26f, 0.80f, 1.16f);
    } else if (elapsedMs_ < ignitionMs_ + establishingMs_) {
        params_.stage = EstablishStage::ESTABLISHING;
        const float u = static_cast<float>(elapsedMs_ - ignitionMs_) / static_cast<float>(establishingMs_);
        const float s = smoothstep(u);
        const float remUnstable = 1.0f - s;

        // 建立过程：高度和轮廓逐渐完整、湍流收敛、完全平滑过渡到 1.0 稳态
        params_.flameHeight       = clampf(0.52f + s * 0.48f + jitter * 0.06f * remUnstable, 0.45f, 1.06f);
        params_.flameWidth        = clampf(0.66f + s * 0.34f + jitter * 0.03f * remUnstable, 0.60f, 1.03f);
        params_.flameIntensity    = clampf(0.64f + s * 0.36f + jitter * 0.04f * remUnstable, 0.58f, 1.04f);
        params_.flameStability    = clampf(0.52f + s * 0.48f, 0.50f, 1.0f);
        params_.turbulence        = clampf(1.26f - s * 0.26f, 1.0f, 1.30f);
        params_.flameTipVariation = clampf(0.30f * remUnstable, 0.0f, 0.35f);
        params_.luminosity        = clampf(1.12f - s * 0.12f, 1.0f, 1.14f);
    } else {
        forceStable();
    }
}

} // namespace atmosphere
