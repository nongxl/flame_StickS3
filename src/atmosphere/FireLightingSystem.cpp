#include "FireLightingSystem.h"
#include "../flame/FlamePalette.h"
#include "../flame/VelocityField.h"
#include <string.h>

namespace atmosphere {

namespace {

inline float clampf(float v, float lo, float hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

} // namespace

FireLightingSystem::FireLightingSystem()
    : profile_(LightingProfile::FIREPLACE),
      atmo_(AtmosphereParams::makeFireplace()),
      state_{},
      maskW_(60u),
      maskH_(34u),
      glowStartY_(20u),
      shiftXCells_(0.0f),
      dynamicOffsetXCells_(0.0f),
      dynamicOffsetYCells_(0.0f),
      targetDynOffsetXCells_(0.0f),
      targetDynOffsetYCells_(0.0f),
      targetBuoyX_(0.0f),
      targetBuoyY_(-1.0f),
      smoothBuoyX_(0.0f),
      smoothBuoyY_(-1.0f),
      edgeNoisePhaseQ8_(0),
      externalScaleQ8_(256u),
      lutBuilt_(false),
      lutSwapped_(false),
      lutProfile_(LightingProfile::FIREPLACE) {
    memset(mask_, 0, sizeof(mask_));
    memset(colorLut_, 0, sizeof(colorLut_));
    state_.flameGlow       = 0.85f;
    state_.ambientGlow     = 0.80f;
    state_.surfaceLighting = 0.82f;
    state_.emberGlow       = 0.65f;
    state_.lightEnergy     = 0.82f;
    configure(LightingProfile::FIREPLACE, AtmosphereParams::makeFireplace());
}

float FireLightingSystem::smoothExp(float cur, float target, float dtSec, float tauSec) {
    const float alpha = dtSec / (tauSec + dtSec);
    return cur + (target - cur) * alpha;
}

void FireLightingSystem::configure(LightingProfile profile, const AtmosphereParams& atmo) {
    profile_             = profile;
    atmo_                = atmo;
    lutBuilt_            = false;
    shiftXCells_           = 0.0f;
    dynamicOffsetXCells_   = 0.0f;
    dynamicOffsetYCells_   = 0.0f;
    targetDynOffsetXCells_ = 0.0f;
    targetDynOffsetYCells_ = 0.0f;
    targetBuoyX_           = 0.0f;
    targetBuoyY_           = -1.0f;
    smoothBuoyX_           = 0.0f;
    smoothBuoyY_           = -1.0f;

    if (profile_ == LightingProfile::FIREPLACE) {
        maskW_      = 60u; // 240 / 4
        maskH_      = 34u; // ceil(135 / 4)
        glowStartY_ = 20u;
        buildFireplaceMask();
    } else {
        maskW_      = 34u; // ceil(135 / 4)
        maskH_      = 60u; // 240 / 4
        glowStartY_ = 0u;  // 竖屏火柴光晕随燃烧前沿移动，覆盖全屏纵向范围
        buildMatchstickMask();
    }
}

void FireLightingSystem::buildFireplaceMask() {
    // 双椭圆柔和融合：火焰中下部近场光晕 + 壁炉底部广角暖反光，顶部与四角严格归零保持深黑
    constexpr float cx   = 29.5f;
    constexpr float cyF  = 22.5f; // 火焰主体中心 (~y=90)
    constexpr float rxF  = 24.0f;
    constexpr float ryF  = 18.5f;

    constexpr float cyB  = 29.0f; // 壁炉底部暖反光 (~y=116)
    constexpr float rxB  = 28.5f;
    constexpr float ryB  = 11.5f;

    for (uint16_t my = 0; my < maskH_; ++my) {
        const float y = static_cast<float>(my) + 0.5f;
        uint8_t* row = mask_ + static_cast<uint32_t>(my) * maskW_;

        for (uint16_t mx = 0; mx < maskW_; ++mx) {
            const float x = static_cast<float>(mx) + 0.5f;

            const float nxF = (x - cx) / rxF;
            const float nyF = (y - cyF) / ryF;
            const float d2F = nxF * nxF + nyF * nyF;
            float wF = 0.0f;
            if (d2F < 1.0f) {
                const float t = 1.0f - d2F;
                wF = t * t * t; // 三次平滑衰减，杜绝硬边
            }

            const float nxB = (x - cx) / rxB;
            const float nyB = (y - cyB) / ryB;
            const float d2B = nxB * nxB + nyB * nyB;
            float wB = 0.0f;
            if (d2B < 1.0f) {
                const float t = 1.0f - d2B;
                wB = t * t * t * 0.72f;
            }

            const float combined = clampf(wF + wB * (1.0f - wF * 0.5f), 0.0f, 1.0f);
            row[mx] = static_cast<uint8_t>(combined * 255.0f);
        }
    }
}

void FireLightingSystem::buildMatchstickMask() {
    // 竖屏火柴（135x240 -> 34x60 粗网格）：
    // 基准中心在火柴头与初燃火焰附近 (cx=17.5 -> x=70, cy=25.5 -> y=102)，
    // 运行时通过 dynamicOffsetX/YCells_ 平滑跟随燃烧前沿沿木杆向下移动。
    constexpr float cx = 17.5f;
    constexpr float cy = 25.5f;
    constexpr float rx = 14.0f; // ~56px 水平半径
    constexpr float ry = 17.5f; // ~70px 垂直半径

    for (uint16_t my = 0; my < maskH_; ++my) {
        const float y = static_cast<float>(my) + 0.5f;
        uint8_t* row = mask_ + static_cast<uint32_t>(my) * maskW_;

        for (uint16_t mx = 0; mx < maskW_; ++mx) {
            const float x = static_cast<float>(mx) + 0.5f;
            const float nx = (x - cx) / rx;
            const float ny = (y - cy) / ry;
            const float d2 = nx * nx + ny * ny;

            if (d2 >= 1.0f) {
                row[mx] = 0u;
            } else {
                const float t = 1.0f - d2;
                const float w = t * t * t;
                row[mx] = static_cast<uint8_t>(clampf(w, 0.0f, 1.0f) * 255.0f);
            }
        }
    }
}

void FireLightingSystem::rebuildColorLut(bool byteSwap) const {
    if (lutBuilt_ && lutSwapped_ == byteSwap && lutProfile_ == profile_) {
        return;
    }

    // 克制、低饱和暖色环境光表（绝不出现大面积纯黄或霓虹橙）
    const float peakR = (profile_ == LightingProfile::MATCHSTICK) ? 54.0f : 52.0f;
    const float peakG = (profile_ == LightingProfile::MATCHSTICK) ? 21.0f : 17.0f;
    const float peakB = (profile_ == LightingProfile::MATCHSTICK) ?  4.0f :  2.5f;

    colorLut_[0] = 0u;
    for (uint32_t i = 1u; i < 64u; ++i) {
        const float t = static_cast<float>(i) / 63.0f;
        const uint8_t r = static_cast<uint8_t>(t * peakR * atmo_.ambientWarmth);
        const uint8_t g = static_cast<uint8_t>(t * t * peakG * atmo_.ambientWarmth);
        const uint8_t b = static_cast<uint8_t>(t * peakB);
        uint16_t c = flame::FlamePalette::rgb565(r, g, b);
        if (byteSwap) {
            c = flame::FlamePalette::swap16(c);
        }
        colorLut_[i] = c;
    }

    lutBuilt_   = true;
    lutSwapped_ = byteSwap;
    lutProfile_ = profile_;
}

void FireLightingSystem::update(uint32_t dtMs,
                                const FireBreathParams& breath,
                                uint8_t leftHeatQ8,
                                uint8_t centerHeatQ8,
                                uint8_t rightHeatQ8,
                                uint8_t emberHeatQ8) {
    if (dtMs > 100u) {
        dtMs = 100u;
    }
    const float dtSec = static_cast<float>(dtMs) / 1000.0f;
    atmo_.breathEnergy = breath.flameEnergy;

    // 1. 分层时间常数更新：近场光晕略慢于火焰、环境光更慢、表面受光滞后、余烬独立极慢
    const float heatAvg = (static_cast<float>(centerHeatQ8) * 2.0f +
                           static_cast<float>(leftHeatQ8) +
                           static_cast<float>(rightHeatQ8)) / (4.0f * 255.0f);
    const float extScale = static_cast<float>(externalScaleQ8_) / 256.0f;
    const float emberNorm = static_cast<float>(emberHeatQ8) / 255.0f;

    const float targetFlameGlow = clampf(heatAvg * breath.glowFactor * atmo_.atmosphereIntensity * extScale, 0.0f, 1.35f);
    const float targetAmbient   = clampf((heatAvg * 0.78f + emberNorm * 0.22f) * breath.glowFactor * atmo_.atmosphereIntensity * extScale, 0.0f, 1.30f);
    const float targetSurface   = clampf((heatAvg * 0.85f + emberNorm * 0.15f) * breath.brightnessFactor * extScale, 0.0f, 1.30f);
    const float targetEmber     = clampf(emberNorm * (0.92f + breath.breathIntensity * 0.12f), 0.0f, 1.0f);

    const bool isMatch = (profile_ == LightingProfile::MATCHSTICK);
    state_.flameGlow       = smoothExp(state_.flameGlow,       targetFlameGlow, dtSec, isMatch ? 0.16f : 0.36f);
    state_.ambientGlow     = smoothExp(state_.ambientGlow,     targetAmbient,   dtSec, isMatch ? 0.26f : 0.72f);
    state_.surfaceLighting = smoothExp(state_.surfaceLighting, targetSurface,   dtSec, isMatch ? 0.22f : 0.48f);
    state_.emberGlow       = smoothExp(state_.emberGlow,       targetEmber,     dtSec, 1.75f);
    state_.lightEnergy     = clampf(state_.flameGlow * 0.45f + state_.ambientGlow * 0.40f + state_.emberGlow * 0.15f, 0.0f, 1.3f);

    // 2. 光晕水平重心缓慢跟随火焰重心或蜡烛尖端微摆
    float targetShift = 0.0f;
    if (profile_ == LightingProfile::FIREPLACE) {
        const float bal = (static_cast<float>(rightHeatQ8) - static_cast<float>(leftHeatQ8)) / 255.0f;
        targetShift = bal * 2.2f;
    } else {
        targetShift = breath.tipSwayNorm * 0.9f;
    }
    // IMU 本身已做低通滤波，此处仅保留极短平滑（~45ms）消除微抖，让光晕与火焰近乎同步线性跟随
    shiftXCells_         = smoothExp(shiftXCells_,         targetShift,            dtSec, 0.35f);
    dynamicOffsetXCells_ = smoothExp(dynamicOffsetXCells_, targetDynOffsetXCells_, dtSec, 0.045f);
    dynamicOffsetYCells_ = smoothExp(dynamicOffsetYCells_, targetDynOffsetYCells_, dtSec, 0.045f);
    smoothBuoyX_         = smoothExp(smoothBuoyX_,         targetBuoyX_,           dtSec, 0.045f);
    smoothBuoyY_         = smoothExp(smoothBuoyY_,         targetBuoyY_,           dtSec, 0.045f);

    // 3. 光晕边缘非周期微幅起伏相位（Phase 4D 微弱环境动态）
    edgeNoisePhaseQ8_ += static_cast<int32_t>((72u * dtMs) / 1000u);
    if (edgeNoisePhaseQ8_ >= (1 << 20)) {
        edgeNoisePhaseQ8_ -= (1 << 20);
    }
}

void FireLightingSystem::drawBackgroundGlow(uint16_t* dstRgb565,
                                            uint16_t dstW,
                                            uint16_t dstH,
                                            bool byteSwap,
                                            uint16_t& outStartY) const {
    outStartY = (glowStartY_ < dstH) ? glowStartY_ : dstH;
    if (dstRgb565 == nullptr || dstW == 0u || dstH == 0u) {
        return;
    }

    rebuildColorLut(byteSwap);

    // 结合非周期慢速噪声对光晕边缘施加轻微自然呼吸（±8%）
    const int32_t n = flame::VelocityField::sampleSmoothNoise2D(edgeNoisePhaseQ8_, 103, 733u);
    const float edgeBreath = 1.0f + (static_cast<float>(n) / 256.0f) * (0.09f * (1.2f - atmo_.visualStability * 0.4f));

    int32_t gainQ8 = static_cast<int32_t>(clampf(state_.ambientGlow * atmo_.lightDiffusion * edgeBreath, 0.0f, 1.25f) * 255.0f);
    if (gainQ8 > 255) gainQ8 = 255;

    const float baseShiftX = shiftXCells_ + dynamicOffsetXCells_;
    const int32_t shiftYQ8 = static_cast<int32_t>(dynamicOffsetYCells_ * 256.0f);
    // 随火焰浮力方向对光晕做亚像素逐行剪切倾斜：底座锚定火源，越靠近火舌尖端偏斜越明显
    const float pivotRow = (profile_ == LightingProfile::FIREPLACE)
                               ? static_cast<float>(maskH_ - 4u)
                               : (25.5f + dynamicOffsetYCells_);
    const float shearK   = smoothBuoyX_ * ((profile_ == LightingProfile::FIREPLACE) ? 0.55f : 0.45f);

    const int32_t maxMx = static_cast<int32_t>(maskW_) - 1;
    const int32_t maxMy = static_cast<int32_t>(maskH_) - 1;

    // 逐像素 Q8.8 双线性插值采样 1/4 分辨率掩码，彻底消除 4 像素整数阶梯跳变
    for (uint16_t dy = outStartY; dy < dstH; ++dy) {
        uint16_t* outRow = dstRgb565 + static_cast<uint32_t>(dy) * dstW;
        if (gainQ8 <= 1) {
            memset(outRow, 0, static_cast<size_t>(dstW) * sizeof(uint16_t));
            continue;
        }

        // dy / 4 的 Q8.8 表示为 (dy << 6)
        const int32_t maskYQ8 = (static_cast<int32_t>(dy) << 6) - shiftYQ8;
        const int32_t sy0     = maskYQ8 >> 8;
        if (sy0 < -1 || sy0 > maxMy) {
            memset(outRow, 0, static_cast<size_t>(dstW) * sizeof(uint16_t));
            continue;
        }

        const int32_t sy0c = (sy0 < 0) ? 0 : sy0;
        const int32_t sy1c = (sy0 + 1 <= maxMy) ? ((sy0 + 1 < 0) ? 0 : (sy0 + 1)) : maxMy;
        const int32_t fy   = maskYQ8 & 0xFF;
        const int32_t invFy = 256 - fy;

        const uint8_t* mRow0 = mask_ + static_cast<uint32_t>(sy0c) * maskW_;
        const uint8_t* mRow1 = mask_ + static_cast<uint32_t>(sy1c) * maskW_;

        const float curMaskY      = static_cast<float>(dy) * 0.25f;
        const float distFromPivot = pivotRow - curMaskY;
        const int32_t rowShiftXQ8 = static_cast<int32_t>((baseShiftX + distFromPivot * shearK) * 256.0f);

        int32_t maskXQ8 = -rowShiftXQ8;
        for (uint16_t dx = 0u; dx < dstW; ++dx, maskXQ8 += 64) {
            const int32_t sx0 = maskXQ8 >> 8;
            if (sx0 < 0 || sx0 >= maxMx) {
                outRow[dx] = 0u;
                continue;
            }
            const int32_t fx    = maskXQ8 & 0xFF;
            const int32_t invFx = 256 - fx;

            const int32_t top = static_cast<int32_t>(mRow0[sx0]) * invFx + static_cast<int32_t>(mRow0[sx0 + 1]) * fx;
            const int32_t bot = static_cast<int32_t>(mRow1[sx0]) * invFx + static_cast<int32_t>(mRow1[sx0 + 1]) * fx;
            const uint32_t m  = static_cast<uint32_t>((top * invFy + bot * fy) >> 16);

            if (m > 0u) {
                const uint32_t idx = (m * static_cast<uint32_t>(gainQ8)) >> 10;
                outRow[dx] = colorLut_[(idx < 64u) ? idx : 63u];
            } else {
                outRow[dx] = 0u;
            }
        }
    }
}

} // namespace atmosphere
