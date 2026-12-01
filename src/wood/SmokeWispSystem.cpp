#include "SmokeWispSystem.h"
#include "../flame/FlamePalette.h"
#include "../flame/VelocityField.h"
#include <string.h>

namespace wood {

namespace {

inline float clampf(float v, float lo, float hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

} // namespace

SmokeWispSystem::SmokeWispSystem()
    : timePhaseQ8_(0),
      rngState_(0x93D765DDu) {
    reset();
}

void SmokeWispSystem::reset() {
    memset(wisps_, 0, sizeof(wisps_));
    timePhaseQ8_ = 0;
}

uint32_t SmokeWispSystem::nextRand() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return x;
}

float SmokeWispSystem::randFloat(float lo, float hi) {
    const float t = static_cast<float>(nextRand() & 0xFFFFu) / 65535.0f;
    return lo + (hi - lo) * t;
}

uint16_t SmokeWispSystem::alphaBlend565(uint16_t bg, uint8_t r, uint8_t g, uint8_t b, uint8_t alphaQ8, bool swapped) {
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

void SmokeWispSystem::spawnWisp(float cx, float cy, int16_t windXQ8, uint8_t alphaMax) {
    for (size_t i = 0; i < kMaxWisps; ++i) {
        if (!wisps_[i].active) {
            Wisp& w = wisps_[i];
            const float windPx = static_cast<float>(windXQ8) * 0.04f;
            w.x         = cx + randFloat(-3.0f, 3.0f);
            w.y         = cy + randFloat(-2.0f, 1.5f);
            w.vx        = windPx + randFloat(-3.8f, 3.8f);
            w.vy        = randFloat(-19.0f, -11.5f); // 缓慢轻盈上升
            w.width     = randFloat(1.8f, 2.8f);
            w.lifeMs    = 0u;
            w.maxLifeMs = static_cast<uint16_t>(1800u + (nextRand() % 1600u));
            const uint8_t base = (alphaMax > 32u) ? static_cast<uint8_t>(alphaMax - 20u) : alphaMax;
            w.baseAlpha = static_cast<uint8_t>(base + (nextRand() % 28u));
            w.driftSeed = static_cast<uint8_t>(nextRand() & 0xFFu);
            w.active    = true;
            return;
        }
    }
}

void SmokeWispSystem::spawnPuff(float cx, float cy, uint8_t count, int16_t windXQ8) {
    if (count > 5u) {
        count = 5u;
    }
    for (uint8_t i = 0u; i < count; ++i) {
        spawnWisp(cx + randFloat(-10.0f, 10.0f), cy + randFloat(-2.0f, 2.0f), windXQ8, 76u);
    }
}

void SmokeWispSystem::update(uint32_t dtMs, int16_t windXQ8, float buoyX, float buoyY) {
    if (dtMs > 100u) {
        dtMs = 100u;
    }

    const float dtSec = static_cast<float>(dtMs) / 1000.0f;
    timePhaseQ8_ += static_cast<int32_t>((82u * dtMs) / 1000u);
    if (timePhaseQ8_ >= (1 << 20)) {
        timePhaseQ8_ -= (1 << 20);
    }

    const float windDrift = static_cast<float>(windXQ8) * 0.055f;
    // 真实重力反方向浮力目标速度（正向握持 buoyX=0, buoyY=-1；倾斜时烟气朝现实世界正上方飘散）
    const float buoyTargetVx = buoyX * 16.5f;
    const float buoyTargetVy = buoyY * 16.5f;

    for (size_t i = 0; i < kMaxWisps; ++i) {
        Wisp& w = wisps_[i];
        if (!w.active) {
            continue;
        }
        w.lifeMs = static_cast<uint16_t>(w.lifeMs + dtMs);
        if (w.lifeMs >= w.maxLifeMs) {
            w.active = false;
            continue;
        }

        // 连续柔和扭曲漂移（沿垂直于浮力的方向轻柔摆动）
        const int32_t n = flame::VelocityField::sampleSmoothNoise2D(
            static_cast<int32_t>(w.y * 5.0f) + timePhaseQ8_,
            static_cast<int32_t>(w.driftSeed) << 4,
            877u + w.driftSeed
        );
        const float curl = (static_cast<float>(n) / 256.0f) * 12.5f;
        const float targetVx = windDrift + buoyTargetVx - buoyY * curl;
        const float targetVy = buoyTargetVy + buoyX * curl * 0.45f;
        w.vx += (targetVx - w.vx) * (2.4f * dtSec);
        w.vy += (targetVy - w.vy) * (2.0f * dtSec);

        // 缓慢扩散变宽
        w.x  += w.vx * dtSec;
        w.y  += w.vy * dtSec;
        w.width = clampf(w.width + 1.8f * dtSec, 1.8f, 7.2f);

        if (w.y < -10.0f || w.y > 255.0f || w.x < -10.0f || w.x > 250.0f) {
            w.active = false;
        }
    }
}

void SmokeWispSystem::draw(M5Canvas& canvas, bool byteSwap) const {
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t w = canvas.width();
    const int32_t h = canvas.height();
    if (frameBuf == nullptr || w <= 0 || h <= 0) {
        return;
    }

    for (size_t i = 0; i < kMaxWisps; ++i) {
        const Wisp& s = wisps_[i];
        if (!s.active) {
            continue;
        }

        const float lifeNorm = static_cast<float>(s.lifeMs) / static_cast<float>(s.maxLifeMs);
        const float fade = (lifeNorm < 0.16f)
                               ? (lifeNorm / 0.16f)
                               : ((1.0f - lifeNorm) / 0.84f);
        const uint8_t alpha = static_cast<uint8_t>(static_cast<float>(s.baseAlpha) * fade * fade);
        if (alpha < 6u) {
            continue;
        }

        const int32_t cx = static_cast<int32_t>(s.x);
        const int32_t cy = static_cast<int32_t>(s.y);
        const int32_t rx = static_cast<int32_t>(s.width);
        const int32_t ry = 2;
        const int32_t tilt = ((s.driftSeed & 1u) != 0u) ? 1 : -1;

        for (int32_t dy = -ry; dy <= ry; ++dy) {
            const int32_t py = cy + dy;
            if (py < 0 || py >= h) continue;
            uint16_t* row = frameBuf + static_cast<uint32_t>(py) * static_cast<uint32_t>(w);
            const int32_t rowShift = dy * tilt;
            for (int32_t dx = -rx; dx <= rx; ++dx) {
                const int32_t px = cx + dx + rowShift;
                if (px < 0 || px >= w) continue;
                const float nx = static_cast<float>(dx) / (static_cast<float>(rx) + 0.6f);
                const float ny = static_cast<float>(dy) / (static_cast<float>(ry) + 0.6f);
                const float d2 = nx * nx + ny * ny;
                if (d2 >= 1.0f) continue;

                const uint8_t pixAlpha = static_cast<uint8_t>(static_cast<float>(alpha) * (1.0f - d2));
                if (pixAlpha < 5u) continue;

                // 克制暖灰褐烟丝（绝不发光、不抢火焰风头）
                row[px] = alphaBlend565(row[px], 108u, 103u, 100u, pixAlpha, byteSwap);
            }
        }
    }
}

} // namespace wood
