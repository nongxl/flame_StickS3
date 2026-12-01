#include "SparkSystem.h"
#include "FireplaceHeatSources.h"
#include "../flame/VelocityField.h"
#include <string.h>

namespace scene {

namespace {

struct SpawnAnchor {
    int16_t x;
    int16_t y;
    uint8_t jitterX;
    uint8_t jitterY;
};

// 火星产生锚点：集中于木柴接触交错区与余烬高温区，避免在屏幕底边均匀产生
static constexpr SpawnAnchor kLogContactAnchors[] = {
    {  96, 117, 10, 3 }, // 左前木柴迎火裂纹区
    { 114, 115, 12, 3 }, // 左右前景木柴交错核心缝隙
    { 134, 119, 12, 3 }, // 右前木柴迎火裂纹区
    { 108, 110, 14, 3 }, // 后景木柴中央燃烧裂纹
    { 148, 113, 10, 3 }, // 后景木柴右侧裂纹
};
static constexpr size_t kLogAnchorCount = sizeof(kLogContactAnchors) / sizeof(kLogContactAnchors[0]);

static constexpr SpawnAnchor kEmberHotAnchors[] = {
    {  84, 127, 10, 3 }, // 左中高温炭床
    { 116, 126, 14, 3 }, // 中央炽热炭心
    { 144, 127, 12, 3 }, // 中右高温炭床
    { 166, 128,  8, 2 }, // 右侧炭缝
};
static constexpr size_t kEmberAnchorCount = sizeof(kEmberHotAnchors) / sizeof(kEmberHotAnchors[0]);

inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return lgfx::color565(r, g, b);
}

} // namespace

SparkSystem::SparkSystem()
    : rngState_(0xA511E9B3u),
      timePhaseQ8_(0),
      nextAmbientMs_(700u),
      popEventPending_(false),
      nextBurstMs_(4800u),
      burstCooldownMs_(0u),
      prevPulseMask_(0u) {
    reset();
}

void SparkSystem::reset() {
    memset(sparks_, 0, sizeof(sparks_));
    timePhaseQ8_     = 0;
    nextAmbientMs_   = randRange(4500u, 9000u);
    popEventPending_ = false;
    nextBurstMs_     = randRange(10500u, 20000u);
    burstCooldownMs_ = 0u;
    prevPulseMask_   = 0u;
}

uint32_t SparkSystem::nextRand() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return x;
}

uint32_t SparkSystem::randRange(uint32_t minVal, uint32_t maxVal) {
    if (maxVal <= minVal) {
        return minVal;
    }
    return minVal + (nextRand() % (maxVal - minVal + 1u));
}

int32_t SparkSystem::randSigned(int32_t minVal, int32_t maxVal) {
    if (maxVal <= minVal) {
        return minVal;
    }
    const uint32_t span = static_cast<uint32_t>(maxVal - minVal);
    return minVal + static_cast<int32_t>(nextRand() % (span + 1u));
}

uint8_t SparkSystem::activeCount() const {
    uint8_t n = 0;
    for (size_t i = 0; i < MAX_SPARKS; ++i) {
        if (sparks_[i].flags & kFlagActive) {
            ++n;
        }
    }
    return n;
}

SparkSystem::Spark* SparkSystem::allocateSlot(bool allowRecycle) {
    for (size_t i = 0; i < MAX_SPARKS; ++i) {
        if ((sparks_[i].flags & kFlagActive) == 0u) {
            return &sparks_[i];
        }
    }
    if (!allowRecycle) {
        return nullptr;
    }
    // 池满回收策略（Phase 7）：仅回收已存活超过 65% 且剩余寿命最短的衰减旧火星，绝不覆盖刚生成的亮火星
    Spark* oldest = nullptr;
    uint32_t minRem = 0xFFFFFFFFu;
    for (size_t i = 0; i < MAX_SPARKS; ++i) {
        Spark& s = sparks_[i];
        if (s.maxLife > 0u && (static_cast<uint32_t>(s.life) * 100u) >= (static_cast<uint32_t>(s.maxLife) * 65u)) {
            const uint32_t rem = (s.maxLife > s.life) ? (s.maxLife - s.life) : 0u;
            if (rem < minRem) {
                minRem = rem;
                oldest = &s;
            }
        }
    }
    return oldest;
}

void SparkSystem::spawnOne(int16_t px, int16_t py, bool burstMode, int16_t windXQ8, bool emberDrift) {
    Spark* slot = allocateSlot(burstMode);
    if (slot == nullptr) {
        return;
    }

    slot->xQ8  = static_cast<int32_t>(px) << 8;
    slot->yQ8  = static_cast<int32_t>(py) << 8;
    slot->life = 0u;

    // 初始速度主要向上（Q8.8 像素/秒，向上为负）；EMBER 态余烬微粒上升更轻缓
    const int32_t upSpeedPx = emberDrift
                                  ? static_cast<int32_t>(randRange(14u, 26u))
                                  : (burstMode
                                         ? static_cast<int32_t>(randRange(42u, 76u))
                                         : static_cast<int32_t>(randRange(26u, 52u)));
    const int32_t sidePx    = emberDrift
                                  ? randSigned(-6, 6)
                                  : (burstMode ? randSigned(-22, 22) : randSigned(-10, 10));

    // 叠加轻微风力偏向
    const int32_t windPx = (static_cast<int32_t>(windXQ8) * 18) >> 8;

    slot->vxQ8 = static_cast<int16_t>((sidePx + windPx) << 8);
    slot->vyQ8 = static_cast<int16_t>(-(upSpeedPx << 8));

    slot->maxLife = static_cast<uint16_t>(emberDrift
                                              ? randRange(900u, 1650u)
                                              : (burstMode
                                                     ? randRange(950u, 2000u)
                                                     : randRange(1100u, 2400u)));

    // 亮度分布：EMBER 态为微弱暗红/暗橙余烬颗粒；正常燃烧为橙黄主体 + 少量炽热近白
    if (emberDrift) {
        slot->brightness = static_cast<uint8_t>(randRange(110u, 165u));
    } else {
        const uint32_t rBright = nextRand() & 0xFFu;
        if (rBright > 224u) {
            slot->brightness = static_cast<uint8_t>(randRange(242u, 255u)); // 少量近白高温火星
        } else {
            slot->brightness = static_cast<uint8_t>(randRange(170u, 232u)); // 橙色/黄色主体
        }
    }

    // 尺寸分布：EMBER 态全单像素，正常态 ~82% 单像素、~18% 两像素
    slot->size      = (!emberDrift && (nextRand() & 0xFFu) > 208u) ? 2u : 1u;
    slot->swirlSeed = static_cast<uint8_t>(nextRand() & 0xFFu);

    uint8_t flags = kFlagActive;
    if (!emberDrift && upSpeedPx >= 48 && ((nextRand() & 0xFFu) > 135u)) {
        flags |= kFlagTrail;
    }
    if (!emberDrift && (nextRand() & 0xFFu) > 198u) {
        flags |= kFlagZigzag;
    }
    slot->flags = flags;
}

void SparkSystem::spawnAmbient(int16_t windXQ8, bool emberOnly) {
    const SpawnAnchor* anchor = nullptr;
    if (!emberOnly && (nextRand() % 100u) < 65u) {
        anchor = &kLogContactAnchors[nextRand() % kLogAnchorCount];
    } else {
        anchor = &kEmberHotAnchors[nextRand() % kEmberAnchorCount];
    }

    const int16_t px = static_cast<int16_t>(anchor->x + randSigned(-anchor->jitterX, anchor->jitterX));
    const int16_t py = static_cast<int16_t>(anchor->y + randSigned(-anchor->jitterY, anchor->jitterY));
    spawnOne(px, py, false, windXQ8, emberOnly);
}

void SparkSystem::spawnBurst(int16_t centerPx, int16_t centerPy, int16_t windXQ8) {
    popEventPending_ = true;
    const uint32_t count = randRange(3u, 6u);
    for (uint32_t i = 0; i < count; ++i) {
        const int16_t px = static_cast<int16_t>(centerPx + randSigned(-8, 8));
        const int16_t py = static_cast<int16_t>(centerPy + randSigned(-3, 3));
        spawnOne(px, py, true, windXQ8);
    }
}

void SparkSystem::triggerIgnitionBurst(int16_t centerPx, int16_t centerPy, int16_t windXQ8) {
    spawnBurst(centerPx, centerPy, windXQ8);
}

void SparkSystem::triggerImpactBurst(int16_t centerPx, int16_t centerPy, float strength, int16_t windXQ8) {
    popEventPending_ = true;
    if (strength < 0.0f) strength = 0.0f;
    if (strength > 1.0f) strength = 1.0f;

    const uint32_t count = static_cast<uint32_t>(8.0f + strength * 12.0f); // 8~20 颗撞击火花
    const int32_t windPx = (static_cast<int32_t>(windXQ8) * 18) >> 8;

    for (uint32_t n = 0u; n < count; ++n) {
        Spark* slot = allocateSlot(true);
        if (slot == nullptr) {
            break;
        }

        const int16_t px = static_cast<int16_t>(centerPx + randSigned(-16, 16));
        const int16_t py = static_cast<int16_t>(centerPy + randSigned(-4, 3));
        slot->xQ8  = static_cast<int32_t>(px) << 8;
        slot->yQ8  = static_cast<int32_t>(py) << 8;
        slot->life = 0u;

        // 宽扇面高速四溅 + 强烈向上冲势
        const int32_t minUp = static_cast<int32_t>(48.0f + strength * 24.0f);
        const int32_t maxUp = static_cast<int32_t>(78.0f + strength * 32.0f);
        const int32_t upSpeedPx = static_cast<int32_t>(randRange(static_cast<uint32_t>(minUp),
                                                                 static_cast<uint32_t>(maxUp)));
        const int32_t spreadMax = static_cast<int32_t>(30.0f + strength * 26.0f);
        const int32_t sidePx    = randSigned(-spreadMax, spreadMax);

        slot->vxQ8 = static_cast<int16_t>((sidePx + windPx) << 8);
        slot->vyQ8 = static_cast<int16_t>(-(upSpeedPx << 8));

        slot->maxLife    = static_cast<uint16_t>(randRange(750u, 1750u));
        slot->brightness = static_cast<uint8_t>(randRange(205u, 255u)); // 更炽亮的金黄/近白火花
        slot->size       = ((nextRand() & 0xFFu) > 155u) ? 2u : 1u;     // 更高比例 2px 亮火花
        slot->swirlSeed  = static_cast<uint8_t>(nextRand() & 0xFFu);

        uint8_t flags = kFlagActive;
        if (upSpeedPx >= 54 && ((nextRand() & 0xFFu) > 90u)) {
            flags |= kFlagTrail; // 明显的高速火花拖尾
        }
        if ((nextRand() & 0xFFu) > 170u) {
            flags |= kFlagZigzag;
        }
        slot->flags = flags;
    }
}

void SparkSystem::update(uint32_t dtMs,
                         const FireplaceHeatSources& sources,
                         int16_t windXQ8,
                         uint8_t sparkRatePct,
                         uint16_t screenW,
                         uint16_t screenH) {
    if (dtMs > 100u) {
        dtMs = 100u;
    }

    // 连续扰动时间相位推进
    timePhaseQ8_ += static_cast<int32_t>((190u * dtMs) / 1000u);
    if (timePhaseQ8_ >= (1 << 20)) {
        timePhaseQ8_ -= (1 << 20);
    }

    if (burstCooldownMs_ > dtMs) {
        burstCooldownMs_ -= dtMs;
    } else {
        burstCooldownMs_ = 0u;
    }

    // 1. 监听热源脉冲上升沿：极低概率触发偶发木头炸裂（平时保持宁静，不频繁刷屏）
    uint8_t curPulseMask = 0u;
    for (size_t i = 0; i < sources.count() && i < 8u; ++i) {
        const FireplaceSourceRuntime& rt = sources.runtime(i);
        if (rt.pulsing) {
            curPulseMask |= static_cast<uint8_t>(1u << i);
            if (((prevPulseMask_ & (1u << i)) == 0u) && burstCooldownMs_ == 0u && sparkRatePct >= 45u) {
                const uint32_t burstChance = (8u * static_cast<uint32_t>(sparkRatePct)) / 100u;
                if ((nextRand() % 100u) < burstChance) {
                    int16_t sx = static_cast<int16_t>((static_cast<int32_t>(rt.currentSource.centerX) * 3) >> 8);
                    if (sx < 56)  sx = 56;
                    if (sx > 184) sx = 184;
                    spawnBurst(sx, 117, windXQ8);
                    burstCooldownMs_ = randRange(8000u, 16000u);
                }
            }
        }
    }
    prevPulseMask_ = curPulseMask;

    // 2. 偶发木头炸裂计时器（仅在正常燃烧时极稀疏触发，平时以宁静为主，大迸发留给添柴与木头断裂）
    if (sparkRatePct >= 40u) {
        if (dtMs >= nextBurstMs_) {
            if (burstCooldownMs_ == 0u) {
                const SpawnAnchor& a = kLogContactAnchors[nextRand() % kLogAnchorCount];
                spawnBurst(a.x, a.y, windXQ8);
                burstCooldownMs_ = randRange(9000u, 17000u);
            }
            uint32_t minB = (11000u * 100u) / sparkRatePct;
            uint32_t maxB = (22000u * 100u) / sparkRatePct;
            if (minB < 5500u)  minB = 5500u;
            if (maxB < 12000u) maxB = 12000u;
            nextBurstMs_ = randRange(minB, maxB);
        } else {
            nextBurstMs_ -= dtMs;
        }
    }

    // 3. 极稀疏游离火星（彻底杜绝“烧开水气泡”感：Gentle 每 4.5~9.5s 一颗，Roaring 每 1.8~4.2s，Ember 每 7~14s）
    if (dtMs >= nextAmbientMs_) {
        if (sparkRatePct >= 20u) {
            spawnAmbient(windXQ8, false);
            uint32_t minGap = (4500u * 100u) / sparkRatePct;
            uint32_t maxGap = (9500u * 100u) / sparkRatePct;
            if (minGap < 1800u) minGap = 1800u;
            if (maxGap < 4200u) maxGap = 4200u;
            nextAmbientMs_ = randRange(minGap, maxGap);
        } else {
            spawnAmbient(windXQ8, true);
            nextAmbientMs_ = randRange(7000u, 14000u);
        }
    } else {
        nextAmbientMs_ -= dtMs;
    }

    // 4. 更新全部活跃粒子的连续扰动运动
    const int32_t windAccelQ8 = (static_cast<int32_t>(windXQ8) * 14) >> 8; // 风力横向加速度
    const int32_t maxXQ8      = static_cast<int32_t>(screenW) << 8;
    const int32_t maxYQ8      = static_cast<int32_t>(screenH) << 8;

    for (size_t i = 0; i < MAX_SPARKS; ++i) {
        Spark& s = sparks_[i];
        if ((s.flags & kFlagActive) == 0u) {
            continue;
        }

        s.life = static_cast<uint16_t>(s.life + dtMs);
        if (s.life >= s.maxLife) {
            s.flags = 0u;
            continue;
        }

        // 连续二维平滑噪声驱动水平与微弱垂直气流扰动（无逐帧随机跳向）
        const int32_t nx = (s.yQ8 >> 4) + timePhaseQ8_;
        const int32_t ny = (s.xQ8 >> 5) + (static_cast<int32_t>(s.swirlSeed) << 5);
        const int32_t swirlX = flame::VelocityField::sampleSmoothNoise2D(nx, ny, 311u + s.swirlSeed);
        const int32_t swirlY = flame::VelocityField::sampleSmoothNoise2D(nx, ny, 419u + s.swirlSeed);

        // 少量粒子在生命 25%~55% 区间允许短暂改变水平方向
        if ((s.flags & kFlagZigzag) && !(s.flags & kFlagZigzagDone)) {
            if (s.life > (s.maxLife >> 2)) {
                s.vxQ8 = static_cast<int16_t>(-s.vxQ8 + (randSigned(-14, 14) << 8));
                s.flags |= kFlagZigzagDone;
            }
        }

        // 速度更新（Q8.8 定点积分，先乘后除以保留亚像素精度，避免 30 FPS 下整数截断）
        const int32_t dt = static_cast<int32_t>(dtMs);
        const int32_t dvxQ8 = ((swirlX * 26 + windAccelQ8 * 16) * dt) / 1000;
        // 轻微空气阻力（约 0.32/s）+ 连续纵向气流微扰，使火星越升越轻缓
        const int32_t dragYQ8  = ((-static_cast<int32_t>(s.vyQ8)) * 32 * dt) / 100000;
        const int32_t swirlYQ8 = (swirlY * 14 * dt) / 1000;
        const int32_t dvyQ8    = dragYQ8 + swirlYQ8;

        int32_t newVx = static_cast<int32_t>(s.vxQ8) + dvxQ8;
        int32_t newVy = static_cast<int32_t>(s.vyQ8) + dvyQ8;

        // 限幅保证自然飘升（放宽上限以保留撞击火花的高速喷射感）
        if (newVx < -(72 << 8)) newVx = -(72 << 8);
        if (newVx >  (72 << 8)) newVx =  (72 << 8);
        if (newVy < -(115 << 8)) newVy = -(115 << 8);
        if (newVy > -(10 << 8)) newVy = -(10 << 8);

        s.vxQ8 = static_cast<int16_t>(newVx);
        s.vyQ8 = static_cast<int16_t>(newVy);

        // 位置积分（Q8.8）
        s.xQ8 += (static_cast<int32_t>(s.vxQ8) * static_cast<int32_t>(dtMs)) / 1000;
        s.yQ8 += (static_cast<int32_t>(s.vyQ8) * static_cast<int32_t>(dtMs)) / 1000;

        // 飞出屏幕边界即回收
        if (s.yQ8 < -(4 << 8) || s.xQ8 < -(4 << 8) || s.xQ8 >= maxXQ8 + (4 << 8) || s.yQ8 >= maxYQ8 + (4 << 8)) {
            s.flags = 0u;
        }
    }
}

uint16_t SparkSystem::sparkColorFromBrightness(uint8_t brightQ8) {
    // 暗红橙 -> 鲜橙 -> 亮黄 -> 极少量近白
    if (brightQ8 >= 236u) {
        const uint8_t t = static_cast<uint8_t>((static_cast<uint32_t>(brightQ8 - 236u) * 255u) / 19u);
        const uint8_t b = static_cast<uint8_t>(110u + ((static_cast<uint32_t>(t) * 125u) >> 8));
        return rgb565(255u, 244u, b);
    } else if (brightQ8 >= 165u) {
        const uint8_t t = static_cast<uint8_t>((static_cast<uint32_t>(brightQ8 - 165u) * 255u) / 71u);
        const uint8_t g = static_cast<uint8_t>(135u + ((static_cast<uint32_t>(t) * 105u) >> 8));
        const uint8_t b = static_cast<uint8_t>(18u  + ((static_cast<uint32_t>(t) * 76u)  >> 8));
        return rgb565(255u, g, b);
    } else {
        const uint8_t r = static_cast<uint8_t>(55u + ((static_cast<uint32_t>(brightQ8) * 200u) / 165u));
        const uint8_t g = static_cast<uint8_t>((static_cast<uint32_t>(brightQ8) * 130u) / 165u);
        const uint8_t b = static_cast<uint8_t>((static_cast<uint32_t>(brightQ8) * 16u)  / 165u);
        return rgb565(r, g, b);
    }
}

void SparkSystem::draw(lgfx::LovyanGFX& dst) const {
    const int32_t w = dst.width();
    const int32_t h = dst.height();

    for (size_t i = 0; i < MAX_SPARKS; ++i) {
        const Spark& s = sparks_[i];
        if ((s.flags & kFlagActive) == 0u) {
            continue;
        }

        const int32_t px = s.xQ8 >> 8;
        const int32_t py = s.yQ8 >> 8;
        if (px < 0 || px >= w || py < 0 || py >= h) {
            continue;
        }

        // 1. 生命周期淡出（后 45% 平滑渐隐）
        uint32_t lifeFadeQ8 = 256u;
        const uint32_t fadeStart = (static_cast<uint32_t>(s.maxLife) * 55u) / 100u;
        if (s.life > fadeStart && s.maxLife > fadeStart) {
            const uint32_t rem = s.maxLife - s.life;
            lifeFadeQ8 = (rem << 8) / (s.maxLife - fadeStart);
        }

        // 2. 随高度逐渐减弱亮度（底部饱满，接近顶部柔和淡出）
        uint32_t heightFadeQ8 = 256u;
        if (py < 96) {
            // y=96 -> 256, y=0 -> 64
            heightFadeQ8 = 64u + ((static_cast<uint32_t>(py) * 192u) / 96u);
        }

        const uint32_t bright = (static_cast<uint32_t>(s.brightness) * lifeFadeQ8 * heightFadeQ8) >> 16;
        if (bright < 22u) {
            continue;
        }

        const uint16_t coreCol = sparkColorFromBrightness(static_cast<uint8_t>(bright));

        // 3. 极少数高速粒子绘制 1~2 像素极短拖尾（无大面积光晕）
        if ((s.flags & kFlagTrail) && bright > 75u) {
            const int32_t tx = px - (s.vxQ8 >> 13);
            const int32_t ty = py + 1;
            if (tx >= 0 && tx < w && ty >= 0 && ty < h) {
                const uint16_t trailCol = sparkColorFromBrightness(static_cast<uint8_t>(bright >> 1));
                dst.drawPixel(tx, ty, trailCol);
            }
        }

        // 4. 绘制粒子本体（大部分单像素，少数 2 像素）
        dst.drawPixel(px, py, coreCol);
        if (s.size >= 2u && bright > 95u) {
            const uint16_t subCol = sparkColorFromBrightness(static_cast<uint8_t>((bright * 3u) >> 2));
            if (px + 1 < w) {
                dst.drawPixel(px + 1, py, subCol);
            }
            if (py + 1 < h && bright > 175u) {
                dst.drawPixel(px, py + 1, subCol);
            }
        }
    }
}

} // namespace scene
