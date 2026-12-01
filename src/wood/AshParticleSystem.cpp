#include "AshParticleSystem.h"
#include "EmberBed.h"
#include "../flame/VelocityField.h"
#include <string.h>

namespace wood {

AshParticleSystem::AshParticleSystem()
    : rngState_(0x6C8E9CF5u),
      timePhaseQ8_(0) {
    reset();
}

void AshParticleSystem::reset() {
    memset(flakes_, 0, sizeof(flakes_));
    timePhaseQ8_ = 0;
}

uint32_t AshParticleSystem::nextRand() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return x;
}

float AshParticleSystem::randFloat(float minV, float maxV) {
    const float t = static_cast<float>(nextRand() & 0xFFFFu) / 65535.0f;
    return minV + (maxV - minV) * t;
}

uint8_t AshParticleSystem::activeCount() const {
    uint8_t c = 0u;
    for (size_t i = 0; i < MAX_ASH_PARTICLES; ++i) {
        if (flakes_[i].active) {
            ++c;
        }
    }
    return c;
}

void AshParticleSystem::spawnFlake(float px, float py, int16_t windXQ8, bool gentlePuff) {
    AshFlake* slot = nullptr;
    for (size_t i = 0; i < MAX_ASH_PARTICLES; ++i) {
        if (!flakes_[i].active) {
            slot = &flakes_[i];
            break;
        }
    }
    if (slot == nullptr) {
        return;
    }

    const float windPx = static_cast<float>(windXQ8) * 0.04f;
    slot->x         = px + randFloat(-2.5f, 2.5f);
    slot->y         = py + randFloat(-1.0f, 1.5f);
    slot->vx        = windPx + randFloat(gentlePuff ? -10.0f : -4.0f, gentlePuff ? 10.0f : 4.0f);
    // 主要向下缓慢飘落，少量扰动粒子允许极短瞬间悬浮后再下落
    slot->vy        = gentlePuff ? randFloat(-5.0f, 9.0f) : randFloat(5.5f, 15.0f);
    slot->lifeMs    = 0u;
    slot->maxLifeMs = static_cast<uint16_t>(1100u + (nextRand() % 1700u));
    slot->shade     = static_cast<uint8_t>(120u + (nextRand() % 95u)); // 灰褐到浅灰白，避免纯白
    slot->size      = ((nextRand() & 0xFFu) > 205u) ? 2u : 1u;
    slot->driftSeed = static_cast<uint8_t>(nextRand() & 0xFFu);
    slot->active    = true;
}

void AshParticleSystem::spawnDisturbance(float cx, float cy, uint8_t count, int16_t windXQ8) {
    if (count > 8u) {
        count = 8u;
    }
    for (uint8_t i = 0; i < count; ++i) {
        spawnFlake(cx + randFloat(-12.0f, 12.0f), cy + randFloat(-2.0f, 3.0f), windXQ8, true);
    }
}

void AshParticleSystem::update(uint32_t dtMs, int16_t windXQ8, EmberBed& bed) {
    if (dtMs > 100u) {
        dtMs = 100u;
    }

    const float dtSec = static_cast<float>(dtMs) / 1000.0f;
    timePhaseQ8_ += static_cast<int32_t>((110u * dtMs) / 1000u);
    if (timePhaseQ8_ >= (1 << 20)) {
        timePhaseQ8_ -= (1 << 20);
    }

    const float windDrift = static_cast<float>(windXQ8) * 0.05f;

    for (size_t i = 0; i < MAX_ASH_PARTICLES; ++i) {
        AshFlake& f = flakes_[i];
        if (!f.active) {
            continue;
        }

        f.lifeMs = static_cast<uint16_t>(f.lifeMs + dtMs);
        if (f.lifeMs >= f.maxLifeMs) {
            f.active = false;
            continue;
        }

        // 轻质空气阻力 + 温和重力（终端下落速度约 14 px/s）
        f.vy += 22.0f * dtSec;
        if (f.vy > 16.0f) {
            f.vy = 16.0f;
        }

        // 连续柔和横向飘动（绝不逐帧随机跳动）
        const int32_t n = flame::VelocityField::sampleSmoothNoise2D(
            static_cast<int32_t>(f.y * 8.0f) + timePhaseQ8_,
            static_cast<int32_t>(f.driftSeed) << 5,
            541u + f.driftSeed
        );
        const float targetVx = windDrift + (static_cast<float>(n) / 256.0f) * 9.0f;
        f.vx += (targetVx - f.vx) * (2.5f * dtSec);

        f.x += f.vx * dtSec;
        f.y += f.vy * dtSec;

        if (f.x < 10.0f || f.x > 230.0f || f.y < 10.0f) {
            f.active = false;
            continue;
        }

        // 近似落地检测：触及底部余烬床表面后转为灰烬沉积
        const float floorY = bed.surfaceYAt(f.x);
        if (f.y >= floorY) {
            bed.depositAsh(f.x, (f.size > 1u) ? 0.34f : 0.22f);
            f.active = false;
        }
    }
}

void AshParticleSystem::draw(lgfx::LovyanGFX& dst) const {
    const int32_t w = dst.width();
    const int32_t h = dst.height();

    for (size_t i = 0; i < MAX_ASH_PARTICLES; ++i) {
        const AshFlake& f = flakes_[i];
        if (!f.active) {
            continue;
        }

        const int32_t px = static_cast<int32_t>(f.x);
        const int32_t py = static_cast<int32_t>(f.y);
        if (px < 0 || px >= w || py < 0 || py >= h) {
            continue;
        }

        // 灰白 / 浅灰 / 灰褐色（避免纯白）
        const uint8_t s = f.shade;
        const uint8_t r = static_cast<uint8_t>((static_cast<uint16_t>(s) * 98u) / 100u);
        const uint8_t g = static_cast<uint8_t>((static_cast<uint16_t>(s) * 93u) / 100u);
        const uint8_t b = static_cast<uint8_t>((static_cast<uint16_t>(s) * 88u) / 100u);
        const uint16_t col = lgfx::color565(r, g, b);

        dst.drawPixel(px, py, col);
        if (f.size >= 2u && px + 1 < w) {
            dst.drawPixel(px + 1, py, lgfx::color565(r >> 1, g >> 1, b >> 1));
        }
    }
}

} // namespace wood
