#include "FireplaceHeatSources.h"
#include "../flame/FlameEngine.h"
#include "../flame/VelocityField.h"
#include <string.h>

namespace scene {

FireplaceHeatSources::FireplaceHeatSources()
    : count_(MAX_FIREPLACE_SOURCES),
      intensityPct_(100),
      pulseRatePct_(100),
      rngState_(0x5A3C91E7u) {
    memset(configs_, 0, sizeof(configs_));
    memset(states_, 0, sizeof(states_));
    memset(runtimes_, 0, sizeof(runtimes_));
    loadDefaultLayout();
}

uint32_t FireplaceHeatSources::nextRand() {
    // Xorshift32：极轻量的确定性伪随机，仅用于脉冲间隔触发，绝不用于逐像素噪点
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return x;
}

uint32_t FireplaceHeatSources::randRange(uint32_t minVal, uint32_t maxVal) {
    if (maxVal <= minVal) {
        return minVal;
    }
    return minVal + (nextRand() % (maxVal - minVal + 1u));
}

void FireplaceHeatSources::loadDefaultLayout() {
    count_ = MAX_FIREPLACE_SOURCES;

    // 刻意打破左右镜像对称，并增大横向半径与游走幅度使相邻热源在底部与中段充分重叠合并：
    // 5 个热源聚拢在木柴堆核心区 (24% ~ 73%)，通过连续 2D 噪声随机游走，形成有机合并燃烧感。

    // 0: 主核心热源（略偏左 45.3%，宽厚饱满，大幅慢速游走）
    configs_[0] = {
        116,   // baseXNormQ8 (~45.3%)
        790,   // baseYFromBottomQ8
        3100,  // radiusXQ8 (~12.1 cells，与左右热源充分重叠融合)
        960,   // radiusYQ8 (~3.75 cells)
        58500, // baseIntensity
        6800,  // intensityAmp
        1180,  // swayAmpXQ8 (~4.6 cells 连续有机游走)
        560,   // widthAmpQ8
        211,   // phaseSpeedQ8
        17,    // phaseOffset
        130,   // flicker
        131u,  // noiseSeed
        8200,  // pulseBoost
        540,   // pulseRadiusYBoostQ8
        150,   // pulseAttackMs
        560,   // pulseDecayMs
        2200,  // pulseMinIntervalMs
        4900   // pulseMaxIntervalMs
    };

    // 1: 中右主力副热源（59.4%，与主核心大面积融合，时而合并为巨焰、时而分叉）
    configs_[1] = {
        152,   // baseXNormQ8 (~59.4%)
        760,
        2800,  // ~10.9 cells
        900,   // ~3.5 cells
        55000,
        7800,
        1080,  // ~4.2 cells
        500,
        283,
        93,
        135,
        257u,
        9200,
        560,
        145,
        520,
        2600,
        5800
    };

    // 2: 左中活跃副热源（33.2%，与主核心紧密搭接，节奏偏快）
    configs_[2] = {
        85,    // baseXNormQ8 (~33.2%)
        690,
        2500,  // ~9.8 cells
        840,   // ~3.3 cells
        50500,
        8400,
        1020,  // ~4.0 cells
        480,
        179,
        167,
        135,
        389u,
        9600,
        520,
        160,
        490,
        2800,
        6200
    };

    // 3: 右外侧舔舐小火苗（72.7%，不规则间歇窜高）
    configs_[3] = {
        186,   // baseXNormQ8 (~72.7%)
        600,
        2050,  // ~8.0 cells
        700,   // ~2.7 cells
        43000,
        9200,
        820,   // ~3.2 cells
        380,
        337,
        214,
        140,
        521u,
        11000,
        460,
        135,
        440,
        3400,
        7400
    };

    // 4: 左外侧弱余火（24.2%，明显弱于右侧且节奏独立，彻底消除左右对称感）
    configs_[4] = {
        62,    // baseXNormQ8 (~24.2%)
        560,
        1850,  // ~7.2 cells
        660,   // ~2.6 cells
        38500,
        9800,
        760,   // ~3.0 cells
        360,
        149,
        129,
        140,
        647u,
        11800,
        440,
        140,
        460,
        3800,
        8200
    };

    for (size_t i = 0; i < count_; ++i) {
        states_[i].phaseQ8         = static_cast<int32_t>(configs_[i].phaseOffset) << flame::FP_SHIFT;
        states_[i].secPhaseQ8      = static_cast<int32_t>((configs_[i].phaseOffset * 3 + 37) & 0xFF) << flame::FP_SHIFT;
        states_[i].pulseActive     = false;
        states_[i].pulseElapsedMs  = 0;
        states_[i].pulseEnvQ8      = 0;
        states_[i].nextPulseWaitMs = randRange(configs_[i].pulseMinIntervalMs / 2u,
                                               configs_[i].pulseMaxIntervalMs);
    }
}

bool FireplaceHeatSources::setSourceConfig(size_t index, const FireplaceSourceConfig& cfg) {
    if (index >= count_) {
        return false;
    }
    configs_[index] = cfg;
    return true;
}

FireplaceSourceConfig* FireplaceHeatSources::sourceConfig(size_t index) {
    return (index < count_) ? &configs_[index] : nullptr;
}

const FireplaceSourceConfig* FireplaceHeatSources::sourceConfig(size_t index) const {
    return (index < count_) ? &configs_[index] : nullptr;
}

void FireplaceHeatSources::setGlobalScale(uint8_t intensityPct, uint8_t pulseRatePct) {
    intensityPct_ = (intensityPct < 40u) ? 40u : ((intensityPct > 140u) ? 140u : intensityPct);
    pulseRatePct_ = (pulseRatePct < 25u) ? 25u : ((pulseRatePct > 250u) ? 250u : pulseRatePct);
}

void FireplaceHeatSources::triggerPulse(size_t index) {
    if (count_ == 0) {
        return;
    }
    if (index >= count_) {
        index = nextRand() % count_;
    }
    states_[index].pulseActive    = true;
    states_[index].pulseElapsedMs = 0;
}

void FireplaceHeatSources::update(uint32_t dtMs, uint16_t simWidth, uint16_t simHeight) {
    if (simWidth == 0 || simHeight == 0) {
        return;
    }
    if (dtMs > 100u) {
        dtMs = 100u;
    }

    const int32_t maxXQ8 = static_cast<int32_t>(simWidth  - 1) << flame::FP_SHIFT;
    const int32_t maxYQ8 = static_cast<int32_t>(simHeight - 1) << flame::FP_SHIFT;
    constexpr int32_t PHASE_WRAP = (1 << 20);

    for (size_t i = 0; i < count_; ++i) {
        const FireplaceSourceConfig& c = configs_[i];
        InternalState& s = states_[i];

        // 1. 推进双非谐波连续相位（缓慢、平滑、非周期性重复）
        const int32_t stepMain = static_cast<int32_t>((static_cast<uint64_t>(c.phaseSpeedQ8) * dtMs) / 1000u);
        const int32_t stepSec  = static_cast<int32_t>((static_cast<uint64_t>(c.phaseSpeedQ8) * 163u * dtMs) / 100000u);
        s.phaseQ8    += stepMain;
        s.secPhaseQ8 += stepSec;
        if (s.phaseQ8    >= PHASE_WRAP) s.phaseQ8    -= PHASE_WRAP;
        if (s.secPhaseQ8 >= PHASE_WRAP) s.secPhaseQ8 -= PHASE_WRAP;

        // 2. 更新平滑热量脉冲包络（Attack-Decay，无瞬时跳变）
        if (s.pulseActive) {
            s.pulseElapsedMs += dtMs;
            const uint32_t attack = (c.pulseAttackMs > 0) ? c.pulseAttackMs : 1u;
            const uint32_t decay  = (c.pulseDecayMs  > 0) ? c.pulseDecayMs  : 1u;

            if (s.pulseElapsedMs < attack) {
                // 平滑上升
                const uint32_t t = (s.pulseElapsedMs * 255u) / attack;
                s.pulseEnvQ8 = static_cast<uint8_t>((t * (510u - t)) >> 8); // 缓出曲线
            } else if (s.pulseElapsedMs < attack + decay) {
                // 平滑回落（二次衰减，火舌窜高后自然回落）
                const uint32_t rem = (attack + decay) - s.pulseElapsedMs;
                const uint32_t t   = (rem * 255u) / decay;
                s.pulseEnvQ8 = static_cast<uint8_t>((t * t) >> 8);
            } else {
                s.pulseActive    = false;
                s.pulseElapsedMs = 0;
                s.pulseEnvQ8     = 0;
                uint32_t waitMs = randRange(c.pulseMinIntervalMs, c.pulseMaxIntervalMs);
                waitMs = (waitMs * 100u) / pulseRatePct_;
                s.nextPulseWaitMs = waitMs;
            }
        } else {
            s.pulseEnvQ8 = 0;
            if (dtMs >= s.nextPulseWaitMs) {
                s.pulseActive    = true;
                s.pulseElapsedMs = 0;
            } else {
                s.nextPulseWaitMs -= dtMs;
            }
        }

        // 3. 使用连续 2D 平滑值噪声驱动位置、宽度与强度（非周期、真正有机随机感且无跳变）
        const int32_t tMain = s.phaseQ8;
        const int32_t tSec  = s.secPhaseQ8;
        const uint32_t seed = c.noiseSeed;

        const int32_t swayWave  = flame::VelocityField::sampleSmoothNoise2D(tMain, tSec >> 1, seed + 17u);
        const int32_t widthWave = flame::VelocityField::sampleSmoothNoise2D(tSec,  tMain >> 1, seed + 43u);
        const int32_t heatWave  = flame::VelocityField::sampleSmoothNoise2D(tMain + (tSec >> 2), tSec, seed + 89u);

        // 基准 X 位置 + 平滑摆动
        int32_t cx = (maxXQ8 * static_cast<int32_t>(c.baseXNormQ8)) >> 8;
        cx += (swayWave * static_cast<int32_t>(c.swayAmpXQ8)) >> 8;
        if (cx < flame::FP_ONE) cx = flame::FP_ONE;
        if (cx > maxXQ8 - flame::FP_ONE) cx = maxXQ8 - flame::FP_ONE;

        // 基准 Y 位置（底部锚定，脉冲时略微抬升 0.3~0.5 格帮助火舌向上冲出）
        int32_t cy = maxYQ8 - static_cast<int32_t>(c.baseYFromBottomQ8)
                     - ((static_cast<int32_t>(s.pulseEnvQ8) * 96) >> 8);
        if (cy < 0) cy = 0;
        if (cy > maxYQ8) cy = maxYQ8;

        // 动态半径
        int32_t rx = static_cast<int32_t>(c.radiusXQ8) + ((widthWave * static_cast<int32_t>(c.widthAmpQ8)) >> 8);
        if (rx < flame::FP_ONE * 2) rx = flame::FP_ONE * 2;

        int32_t ry = static_cast<int32_t>(c.radiusYQ8)
                     + ((static_cast<int32_t>(s.pulseEnvQ8) * static_cast<int32_t>(c.pulseRadiusYBoostQ8)) >> 8);
        if (ry < flame::FP_ONE) ry = flame::FP_ONE;

        // 动态温度强度 + 脉冲增益 + 全局倍率
        int32_t intensity = static_cast<int32_t>(c.baseIntensity)
                            + ((heatWave * static_cast<int32_t>(c.intensityAmp)) >> 8)
                            + ((static_cast<int32_t>(s.pulseEnvQ8) * static_cast<int32_t>(c.pulseBoost)) >> 8);
        intensity = (intensity * static_cast<int32_t>(intensityPct_)) / 100;
        if (intensity < 0) intensity = 0;
        if (intensity > flame::TEMP_MAX) intensity = flame::TEMP_MAX;

        flame::HeatSource& hs = runtimes_[i].currentSource;
        hs.centerX   = static_cast<int16_t>(cx);
        hs.centerY   = static_cast<int16_t>(cy);
        hs.radiusX   = static_cast<int16_t>(rx);
        hs.radiusY   = static_cast<int16_t>(ry);
        hs.intensity = static_cast<uint16_t>(intensity);
        hs.flicker   = c.flicker;
        hs.noiseSeed = c.noiseSeed;

        runtimes_[i].pulseEnvQ8 = s.pulseEnvQ8;
        runtimes_[i].pulsing    = s.pulseActive;
    }
}

void FireplaceHeatSources::injectAll(flame::FlameEngine& engine) const {
    for (size_t i = 0; i < count_; ++i) {
        engine.injectHeat(runtimes_[i].currentSource);
    }
}

const FireplaceSourceRuntime& FireplaceHeatSources::runtime(size_t index) const {
    return runtimes_[(index < count_) ? index : 0];
}

} // namespace scene
