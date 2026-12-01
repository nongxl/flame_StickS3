#include "WoodFragmentSystem.h"
#include "EmberBed.h"
#include "AshParticleSystem.h"
#include <math.h>
#include <string.h>

namespace wood {

namespace {

inline float clampf(float v, float lo, float hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return lgfx::color565(r, g, b);
}

} // namespace

WoodFragmentSystem::WoodFragmentSystem()
    : rngState_(0x3C6EF35Fu),
      coolAccumMs_(0u) {
    reset();
}

void WoodFragmentSystem::reset() {
    memset(frags_, 0, sizeof(frags_));
    coolAccumMs_ = 0u;
}

uint32_t WoodFragmentSystem::nextRand() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return x;
}

uint8_t WoodFragmentSystem::activeCount() const {
    uint8_t n = 0u;
    for (size_t i = 0; i < MAX_FRAGMENTS; ++i) {
        if (frags_[i].state != FragState::INACTIVE) {
            ++n;
        }
    }
    return n;
}

size_t WoodFragmentSystem::allocateSlot() {
    // 优先找空闲槽位
    for (size_t i = 0; i < MAX_FRAGMENTS; ++i) {
        if (frags_[i].state == FragState::INACTIVE) {
            return i;
        }
    }
    // 满池时仅回收最冷且已稳定的旧炭块，保留高视觉价值的炙热炭块
    size_t coldestIdx = 0u;
    float  minTemp    = 99.0f;
    for (size_t i = 0; i < MAX_FRAGMENTS; ++i) {
        if (frags_[i].state == FragState::SETTLED && frags_[i].temperature < minTemp) {
            minTemp    = frags_[i].temperature;
            coldestIdx = i;
        }
    }
    return coldestIdx;
}

void WoodFragmentSystem::spawnFromSegment(float cx, float cy,
                                          float halfLen, float radius,
                                          float initialAngleRad,
                                          float charLevel, float ashCoverage,
                                          float temperature, float rollDir) {
    const size_t idx = allocateSlot();
    WoodFragment& f = frags_[idx];

    f.x             = cx;
    f.y             = cy;
    f.vx            = rollDir * (4.5f + static_cast<float>(nextRand() % 80u) * 0.1f);
    f.vy            = 2.0f;
    f.angle         = initialAngleRad;
    f.angVel        = rollDir * (0.9f + static_cast<float>(nextRand() % 110u) * 0.01f);
    f.halfLen       = clampf(halfLen, 5.0f, 18.0f);
    f.radius        = clampf(radius, 3.0f, 6.5f);
    f.charLevel     = clampf(charLevel, 0.45f, 1.0f);
    f.ashCoverage   = clampf(ashCoverage, 0.0f, 1.0f);
    f.temperature   = clampf(temperature, 0.35f, 1.0f);
    f.impactFlash   = 0.25f;
    f.coolMul       = 0.75f + static_cast<float>(nextRand() % 55u) * 0.01f;
    f.jaggedSeed    = static_cast<uint8_t>(nextRand() & 0xFFu);
    f.mergedIntoBed = false;
    f.state         = FragState::DROPPING;
}

void WoodFragmentSystem::update(uint32_t dtMs,
                                bool hasFlame,
                                float coolRate,
                                float maxAshHeightPx,
                                EmberBed& bed,
                                AshParticleSystem& ash) {
    if (dtMs > 100u) {
        dtMs = 100u;
    }
    const float dtSec = static_cast<float>(dtMs) / 1000.0f;

    // 稳定炭块采用低频冷却更新（每 200ms 更新一次，降低 CPU 占用）
    coolAccumMs_ += dtMs;
    const bool doSettledCool = (coolAccumMs_ >= 200u);
    const float settledDtSec = doSettledCool ? (static_cast<float>(coolAccumMs_) / 1000.0f) : 0.0f;
    if (doSettledCool) {
        coolAccumMs_ = 0u;
    }

    for (size_t i = 0; i < MAX_FRAGMENTS; ++i) {
        WoodFragment& f = frags_[i];
        if (f.state == FragState::INACTIVE) {
            continue;
        }

        if (f.impactFlash > 0.0f) {
            f.impactFlash -= 0.75f * dtSec;
            if (f.impactFlash < 0.0f) f.impactFlash = 0.0f;
        }

        if (f.state == FragState::DROPPING) {
            // 轻量重力下落 + 轻微旋转
            f.vy    += 74.0f * dtSec;
            f.x     += f.vx * dtSec;
            f.y     += f.vy * dtSec;
            f.angle += f.angVel * dtSec;

            // 边界约束，防止飞出壁炉区域
            if (f.x < 34.0f)  { f.x = 34.0f;  f.vx = -f.vx * 0.3f; }
            if (f.x > 206.0f) { f.x = 206.0f; f.vx = -f.vx * 0.3f; }

            // 接触余烬床表面：触发短暂余烬增强、带起少量灰屑并转入短暂滚落稳定
            const float floorY = bed.surfaceYAt(f.x) - f.radius * 0.35f;
            if (f.y >= floorY) {
                f.y           = floorY;
                f.vy          = 0.0f;
                f.vx         *= 0.45f;
                f.angVel     *= 0.35f;
                f.impactFlash = 0.65f;
                f.state       = FragState::ROLLING;

                if (!f.mergedIntoBed) {
                    f.mergedIntoBed = true;
                    bed.addCharMass(f.x, 0.28f, f.temperature * 0.32f, maxAshHeightPx);
                    ash.spawnDisturbance(f.x, f.y, 4u, 0);
                }
            }
        } else if (f.state == FragState::ROLLING) {
            // 落地后阻尼滚动，迅速稳定，绝不无限抖动
            f.x     += f.vx * dtSec;
            f.angle += f.angVel * dtSec;
            f.vx    *= (1.0f - clampf(4.2f * dtSec, 0.0f, 0.85f));
            f.angVel *= (1.0f - clampf(4.8f * dtSec, 0.0f, 0.85f));

            const float floorY = bed.surfaceYAt(f.x) - f.radius * 0.35f;
            f.y = clampf(floorY, 118.0f, 132.0f);

            if (f.x < 34.0f)  { f.x = 34.0f;  f.vx = 0.0f; }
            if (f.x > 206.0f) { f.x = 206.0f; f.vx = 0.0f; }

            if (fabsf(f.vx) < 0.8f && fabsf(f.angVel) < 0.12f) {
                f.vx     = 0.0f;
                f.angVel = 0.0f;
                f.state  = FragState::SETTLED;
            }
        } else if (f.state == FragState::SETTLED) {
            // 稳定后仅随余烬床高度缓慢贴合，低频冷却
            if (doSettledCool) {
                const float targetMin = hasFlame ? 0.28f : 0.08f;
                const float insul = 1.0f - f.ashCoverage * 0.45f;
                f.temperature -= coolRate * f.coolMul * insul * settledDtSec;
                if (f.temperature < targetMin) {
                    f.temperature = targetMin;
                }
                // 缓慢增加表层灰白度
                if (f.ashCoverage < 0.78f) {
                    f.ashCoverage = clampf(f.ashCoverage + 0.002f * settledDtSec, 0.0f, 0.78f);
                }
            }
        }
    }
}

void WoodFragmentSystem::draw(lgfx::LovyanGFX& dst) const {
    for (size_t i = 0; i < MAX_FRAGMENTS; ++i) {
        const WoodFragment& f = frags_[i];
        if (f.state == FragState::INACTIVE) {
            continue;
        }

        // 计算旋转后不规则炭块端点（仅最多 12 块，cosf/sinf 开销极小）
        const float ca = cosf(f.angle);
        const float sa = sinf(f.angle);
        const float dx = ca * f.halfLen;
        const float dy = sa * f.halfLen;
        const float nx = -sa * f.radius;
        const float ny =  ca * f.radius;

        // 四个角点加入固定随机锯齿偏移，避免断面呈整齐矩形切口
        const float j0 = static_cast<float>(static_cast<int>(f.jaggedSeed & 3u) - 1) * 0.8f;
        const float j1 = static_cast<float>(static_cast<int>((f.jaggedSeed >> 2) & 3u) - 1) * 0.8f;

        const int16_t p0x = static_cast<int16_t>(f.x - dx + nx + j0);
        const int16_t p0y = static_cast<int16_t>(f.y - dy + ny);
        const int16_t p1x = static_cast<int16_t>(f.x + dx + nx - j1);
        const int16_t p1y = static_cast<int16_t>(f.y + dy + ny);
        const int16_t p2x = static_cast<int16_t>(f.x + dx - nx + j1);
        const int16_t p2y = static_cast<int16_t>(f.y + dy - ny);
        const int16_t p3x = static_cast<int16_t>(f.x - dx - nx - j0);
        const int16_t p3y = static_cast<int16_t>(f.y - dy - ny);

        // 1. 深黑炭质主体
        const uint16_t colChar   = rgb565(13, 8, 7);
        const uint16_t colEdge   = rgb565(24, 14, 11);
        dst.fillTriangle(p0x, p0y, p1x, p1y, p2x, p2y, colChar);
        dst.fillTriangle(p0x, p0y, p2x, p2y, p3x, p3y, colEdge);

        // 不规则断裂端头
        dst.fillEllipse(static_cast<int16_t>(f.x - dx), static_cast<int16_t>(f.y - dy),
                        static_cast<int16_t>(f.radius * 0.7f), static_cast<int16_t>(f.radius * 0.85f), colChar);
        dst.fillEllipse(static_cast<int16_t>(f.x + dx), static_cast<int16_t>(f.y + dy),
                        static_cast<int16_t>(f.radius * 0.75f), static_cast<int16_t>(f.radius * 0.85f), colChar);

        // 2. 断裂口局部暗红余烬（随温度和落地闪光变化）
        const float glow = clampf(f.temperature + f.impactFlash * 0.6f, 0.0f, 1.0f);
        if (glow > 0.16f) {
            const uint8_t r = static_cast<uint8_t>(68.0f + glow * 175.0f);
            const uint8_t g = static_cast<uint8_t>(6.0f  + glow * glow * 72.0f);
            const uint8_t b = static_cast<uint8_t>(2.0f  + glow * 10.0f);
            const uint16_t colGlow = rgb565(r, g, b);
            dst.drawLine(static_cast<int16_t>(f.x - dx * 0.8f), static_cast<int16_t>(f.y - dy * 0.8f),
                         static_cast<int16_t>(f.x - dx * 0.1f), static_cast<int16_t>(f.y - dy * 0.1f),
                         colGlow);
            dst.drawPixel(static_cast<int16_t>(f.x + dx * 0.6f), static_cast<int16_t>(f.y + dy * 0.6f), colGlow);
        }

        // 3. 外缘灰白灰烬薄壳
        if (f.ashCoverage > 0.25f) {
            const uint8_t a = static_cast<uint8_t>(68.0f + f.ashCoverage * 108.0f);
            const uint16_t colAsh = rgb565(a, static_cast<uint8_t>(a * 95u / 100u), static_cast<uint8_t>(a * 90u / 100u));
            dst.drawLine(p0x, p0y, p1x, p1y, colAsh);
        }
    }
}

} // namespace wood
