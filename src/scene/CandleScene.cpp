#include "CandleScene.h"
#include "CandlePixelRenderer.h"
#include "../audio/SoundEffectPlayer.h"
#include "../config.h"
#include "../flame/FlameEngine.h"
#include "../flame/FlamePalette.h"
#include "../flame/VelocityField.h"
#include "../interaction/AmbientSoundAnalyzer.h"
#include "../atmosphere/FireBreathingController.h"
#include "../atmosphere/FireLightingSystem.h"
#include "../render/PixelRenderTarget.h"
#include <Arduino.h>
#include <math.h>
#include <string.h>

namespace scene {

namespace {

inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return lgfx::color565(r, g, b);
}

inline uint16_t addBlend565(uint16_t bg, uint8_t r, uint8_t g, uint8_t b, bool swapped) {
    if (swapped) {
        bg = flame::FlamePalette::swap16(bg);
    }
    uint32_t nr = ((bg >> 11) & 0x1Fu) + (r >> 3);
    uint32_t ng = ((bg >>  5) & 0x3Fu) + (g >> 2);
    uint32_t nb = ( bg        & 0x1Fu) + (b >> 3);
    if (nr > 31u) nr = 31u;
    if (ng > 63u) ng = 63u;
    if (nb > 31u) nb = 31u;
    uint16_t out = static_cast<uint16_t>((nr << 11) | (ng << 5) | nb);
    return swapped ? flame::FlamePalette::swap16(out) : out;
}

inline uint16_t alphaBlend565(uint16_t bg, uint8_t r, uint8_t g, uint8_t b, uint8_t alphaQ8, bool swapped) {
    if (alphaQ8 == 0u) return bg;
    if (alphaQ8 >= 255u) {
        uint16_t c = flame::FlamePalette::rgb565(r, g, b);
        return swapped ? flame::FlamePalette::swap16(c) : c;
    }
    if (swapped) bg = flame::FlamePalette::swap16(bg);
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

inline uint16_t lerpRgb565(uint8_t r0, uint8_t g0, uint8_t b0,
                           uint8_t r1, uint8_t g1, uint8_t b1,
                           float t) {
    const float k = clampf(t, 0.0f, 1.0f);
    const uint8_t r = static_cast<uint8_t>(static_cast<float>(r0) + (static_cast<float>(r1) - static_cast<float>(r0)) * k);
    const uint8_t g = static_cast<uint8_t>(static_cast<float>(g0) + (static_cast<float>(g1) - static_cast<float>(g0)) * k);
    const uint8_t b = static_cast<uint8_t>(static_cast<float>(b0) + (static_cast<float>(b1) - static_cast<float>(b0)) * k);
    return rgb565(r, g, b);
}

} // namespace

CandleScene::CandleScene()
    : cfg_(CandleConfig::makeDefault()),
      baseFlameCfg_(flame::FlameConfig::makeCandle()),
      candle_{},
      nextIgnSmokeMs_(0u),
      stateElapsedMs_(0u),
      nextSmokeMs_(180u),
      nextDripTimerSec_(8.0f),
      nextDripId_(1u),
      flameDynPhaseQ8_(0),
      poolShimmerPhaseQ8_(0),
      poolLightShiftX_(0.0f),
      rngState_(0xC4AD1E53u),
      initialized_(false),
      fastDemo_(false),
      gravX_(0.0f),
      gravY_(1.0f),
      gravZ_(0.0f),
      buoyX_(0.0f),
      buoyY_(-1.0f),
      prevBuoyX_(0.0f),
      tiltWindX_(0.0f),
      blowOutAccumMs_(0u) {
    memset(drips_, 0, sizeof(drips_));
    // 适度提升烛火灵动感（保持瘦长柔和形态同时减少阻尼滞后）
    baseFlameCfg_.velocity.upwardSpeed   = static_cast<int16_t>((static_cast<int32_t>(baseFlameCfg_.velocity.upwardSpeed) * 110) / 100);
    baseFlameCfg_.velocity.swayAmpX      = static_cast<int16_t>((static_cast<int32_t>(baseFlameCfg_.velocity.swayAmpX) * 125) / 100);
    baseFlameCfg_.velocity.lowFreqSpeed  = static_cast<uint16_t>((static_cast<uint32_t>(baseFlameCfg_.velocity.lowFreqSpeed) * 120u) / 100u);
    baseFlameCfg_.velocity.highFreqSpeed = static_cast<uint16_t>((static_cast<uint32_t>(baseFlameCfg_.velocity.highFreqSpeed) * 120u) / 100u);
}

uint32_t CandleScene::nextRand() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return x;
}

float CandleScene::randFloat(float lo, float hi) {
    const float t = static_cast<float>(nextRand() & 0xFFFFu) / 65535.0f;
    return lo + (hi - lo) * t;
}

void CandleScene::initCandleEntity(bool autoIgnite) {
    memset(&candle_, 0, sizeof(candle_));
    memset(drips_, 0, sizeof(drips_));
    smokeSystem_.reset();
    ignitionSmoke_.reset();
    nextIgnSmokeMs_ = 0u;
    if (autoIgnite) {
        flameEstablish_.begin(cfg_.ignitionDurationMs, 1150u);
    } else {
        flameEstablish_.reset();
    }

    candle_.state            = autoIgnite ? CandleState::IGNITION : CandleState::UNLIT;
    candle_.initialHeight    = cfg_.initialHeightPx;
    candle_.remainingHeight  = cfg_.initialHeightPx;
    candle_.radius           = cfg_.candleRadiusPx;
    candle_.centerX          = 67.5f;
    candle_.baseY            = 224.0f;

    candle_.waxRemaining     = 1.0f;
    candle_.waxTemperature   = 0.05f;
    candle_.meltPoolLevel    = 0.0f;

    candle_.wickLength       = 10.5f;
    candle_.wickCharProgress = 0.05f;
    candle_.wickCurl         = randFloat(-0.12f, 0.12f);
    candle_.wickGlow         = 0.0f;

    candle_.burnTime         = 0.0f;
    candle_.burnRate         = 1.0f;
    candle_.flameIntensity   = 0.0f;
    candle_.temperature      = 0.05f;
    candle_.accumulatedWax   = 0.0f;
    candle_.seed             = nextRand();
    candle_.topLipBulge      = 0.0f;

    // 创建期一次性生成顶部不规则基础轮廓与两侧壁柔和微起伏，并经 1-2-1 平滑滤波消除尖锐锯齿
    for (size_t i = 0; i < kCandleRimPoints; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kCandleRimPoints - 1u);
        const float centerWeight = 1.0f - 4.0f * (u - 0.5f) * (u - 0.5f);
        candle_.rimNoise[i]     = randFloat(-0.75f, 0.85f) - centerWeight * 0.45f;
        candle_.rimMeltDepth[i] = 0.0f;
    }
    for (size_t pass = 0; pass < 2u; ++pass) {
        float tmp[kCandleRimPoints];
        for (size_t i = 0; i < kCandleRimPoints; ++i) {
            const float l = candle_.rimNoise[(i > 0u) ? (i - 1u) : 0u];
            const float c = candle_.rimNoise[i];
            const float r = candle_.rimNoise[(i + 1u < kCandleRimPoints) ? (i + 1u) : (kCandleRimPoints - 1u)];
            tmp[i] = (l + c * 2.0f + r) * 0.25f;
        }
        memcpy(candle_.rimNoise, tmp, sizeof(tmp));
    }
    for (size_t i = 0; i < kCandleRimPoints; ++i) {
        candle_.rimHeight[i]    = cfg_.initialHeightPx + candle_.rimNoise[i] * 0.75f;
        candle_.rimMeltDepth[i] = 0.0f;
    }

    for (size_t i = 0; i < kCandleSidePoints; ++i) {
        candle_.sideWallL[i] = randFloat(-0.65f, 0.65f);
        candle_.sideWallR[i] = randFloat(-0.65f, 0.65f);
    }
    for (size_t pass = 0; pass < 2u; ++pass) {
        float tmpL[kCandleSidePoints], tmpR[kCandleSidePoints];
        for (size_t i = 0; i < kCandleSidePoints; ++i) {
            const size_t iL = (i > 0u) ? (i - 1u) : 0u;
            const size_t iR = (i + 1u < kCandleSidePoints) ? (i + 1u) : (kCandleSidePoints - 1u);
            tmpL[i] = (candle_.sideWallL[iL] + candle_.sideWallL[i] * 2.0f + candle_.sideWallL[iR]) * 0.25f;
            tmpR[i] = (candle_.sideWallR[iL] + candle_.sideWallR[i] * 2.0f + candle_.sideWallR[iR]) * 0.25f;
        }
        memcpy(candle_.sideWallL, tmpL, sizeof(tmpL));
        memcpy(candle_.sideWallR, tmpR, sizeof(tmpR));
    }

    stateElapsedMs_   = 0u;
    nextSmokeMs_      = 180u;
    nextDripId_       = 1u;
    nextDripTimerSec_ = randFloat(cfg_.dripMinIntervalSec, cfg_.dripMaxIntervalSec);
}

void CandleScene::resetCandle(SceneContext& ctx, bool autoIgnite) {
    initCandleEntity(autoIgnite);
    if (ctx.engine != nullptr) {
        ctx.engine->clear();
    }
    if (ctx.lighting != nullptr && !autoIgnite) {
        ctx.lighting->setExternalScaleQ8(0u);
    }
}

void CandleScene::enter(SceneContext& ctx) {
    if (ctx.engine != nullptr) {
        ctx.engine->init(FLAME_SIM_W_P, FLAME_SIM_H_P, baseFlameCfg_);
        ctx.engine->palette().loadCandle();
        ctx.engine->clear();
    }

    if (ctx.breathing != nullptr) {
        ctx.breathing->setProfile(atmosphere::BreathProfile::MATCHSTICK);
    }

    if (ctx.lighting != nullptr) {
        ctx.lighting->configure(atmosphere::LightingProfile::MATCHSTICK,
                                atmosphere::AtmosphereParams::makeCandle());
    }

    // 首次进入自动点燃呈现活体蜡烛；后续通过 BtnB 切换回来时完整保留已有蜡烛燃烧与蜡液状态
    if (!initialized_) {
        initCandleEntity(/*autoIgnite=*/true);
        initialized_ = true;
    }
}

void CandleScene::exit(SceneContext& ctx) {
    (void)ctx;
    // 离开时暂停更新，完整保留蜡烛高度、蜡池、凝固蜡痕与棉芯状态
}

void CandleScene::onOrientationChanged(SceneContext& ctx, uint16_t width, uint16_t height) {
    (void)width;
    (void)height;
    enter(ctx);
}

void CandleScene::onBtnAClick(SceneContext& ctx) {
    // BtnA 在 CandleScene 专职重置蜡烛至全新 Unlit 状态；若已处于 Unlit 则可再次按 BtnA 点燃
    if (candle_.state == CandleState::UNLIT) {
        candle_.state   = CandleState::IGNITION;
        stateElapsedMs_ = 0u;
        ignitionSmoke_.reset();
        nextIgnSmokeMs_ = 0u;
        flameEstablish_.begin(cfg_.ignitionDurationMs, 1150u);
        if (ctx.engine != nullptr) {
            ctx.engine->clear();
        }
    } else {
        resetCandle(ctx, /*autoIgnite=*/false);
    }
}

void CandleScene::onBtnBHold(SceneContext& ctx) {
    (void)ctx;
    // 长按 BtnB 切换 1x 自然速率 <-> 15x 蜡烛燃烧与流蜡观察速率（无屏幕文字）
    fastDemo_ = !fastDemo_;
    cfg_.timeScale = fastDemo_ ? 15.0f : 1.0f;
}

float CandleScene::sampleRimHeight(float nx) const {
    const float clamped = clampf(nx, -1.0f, 1.0f);
    const float u  = (clamped + 1.0f) * 0.5f * static_cast<float>(kCandleRimPoints - 1u);
    const size_t i0 = static_cast<size_t>(clampf(u, 0.0f, static_cast<float>(kCandleRimPoints - 1u)));
    const size_t i1 = (i0 + 1u < kCandleRimPoints) ? (i0 + 1u) : i0;
    const float frac = u - static_cast<float>(i0);
    return candle_.rimHeight[i0] + (candle_.rimHeight[i1] - candle_.rimHeight[i0]) * frac;
}

float CandleScene::sampleFrontTopY(float nx) const {
    const float h = sampleRimHeight(nx);
    // 顶部两侧圆润厚实的软蜡圆肩（二次曲线过渡，消除折角）
    const float edgeNorm     = clampf((fabsf(nx) - 0.68f) / 0.32f, 0.0f, 1.0f);
    const float shoulderDrop = edgeNorm * edgeNorm * 3.4f;
    return candle_.baseY - h + shoulderDrop;
}

float CandleScene::sampleBackTopY(float nx) const {
    const float clamped  = clampf(nx, -1.0f, 1.0f);
    const float cylShade = sqrtf(clampf(1.0f - clamped * clamped, 0.0f, 1.0f));
    // 后壁高度跟随该侧的真实烧蚀高度（与中心外侧柔和过渡），在中心凹陷时露出立体杯口内壁
    const float hLocal = sampleRimHeight(clamped);
    const float hOuter = sampleRimHeight(clamped * 0.65f + (clamped >= 0.0f ? 0.35f : -0.35f));
    const float hBack  = hLocal * 0.62f + hOuter * 0.38f;
    const float perspLift = cylShade * (3.4f + candle_.meltPoolLevel * 1.4f);
    const float edgeNorm  = clampf((fabsf(clamped) - 0.72f) / 0.28f, 0.0f, 1.0f);
    const float shoulderDrop = edgeNorm * edgeNorm * 2.8f;
    return candle_.baseY - hBack - perspLift + shoulderDrop;
}

void CandleScene::computeWickTip(float& outBaseX, float& outBaseY, float& outTipX, float& outTipY) const {
    const float centerTopY = sampleFrontTopY(0.0f);
    outBaseX = candle_.centerX;
    outBaseY = centerTopY + 1.2f;
    outTipX  = outBaseX + candle_.wickCurl * 4.5f;
    outTipY  = outBaseY - candle_.wickLength;
}

void CandleScene::updateStateMachine(uint32_t dtMs, float soundAct) {
    stateElapsedMs_ += dtMs;
    const float dtSec = static_cast<float>(dtMs) / 1000.0f;

    switch (candle_.state) {
        case CandleState::UNLIT: {
            candle_.flameIntensity = 0.0f;
            candle_.wickGlow       = 0.0f;
            candle_.temperature   += (0.04f - candle_.temperature) * (dtSec / (2.5f + dtSec));
            break;
        }

        case CandleState::IGNITION: {
            const float dur = (cfg_.ignitionDurationMs > 0u) ? static_cast<float>(cfg_.ignitionDurationMs) : 1100.0f;
            const float t   = clampf(static_cast<float>(stateElapsedMs_) / dur, 0.0f, 1.0f);
            const float smooth = t * t * (3.0f - 2.0f * t);

            candle_.flameIntensity = clampf(0.18f + smooth * 0.80f, 0.0f, 1.0f);
            candle_.temperature    = clampf(candle_.temperature + dtSec * 0.45f, 0.0f, 0.85f);
            candle_.wickGlow       = clampf(smooth * 0.65f, 0.0f, 0.8f);

            if (stateElapsedMs_ >= cfg_.ignitionDurationMs) {
                candle_.state   = CandleState::BURNING;
                stateElapsedMs_ = 0u;
            }
            break;
        }

        case CandleState::BURNING: {
            // 火焰强度由蜡池温度、剩余蜡量尾段与克制的环境声活跃度共同决定（不因高度下降直接等比缩小）
            const float tailWax  = (candle_.waxRemaining < 0.12f)
                                       ? clampf(candle_.waxRemaining / 0.12f, 0.18f, 1.0f)
                                       : 1.0f;
            const float poolSupp = 0.82f + 0.22f * candle_.meltPoolLevel;
            const float soundMod = 1.0f + clampf(soundAct, 0.0f, 1.0f) * 0.14f;
            const float targetI  = clampf(0.92f * poolSupp * tailWax * soundMod, 0.20f, 1.15f);

            candle_.flameIntensity += (targetI - candle_.flameIntensity) * (dtSec / (0.65f + dtSec));
            candle_.temperature    += (clampf(0.78f + candle_.meltPoolLevel * 0.22f, 0.0f, 1.0f) - candle_.temperature) *
                                      (dtSec / (1.8f + dtSec));
            candle_.wickGlow        = clampf(0.42f + candle_.wickCharProgress * 0.35f, 0.3f, 0.85f);

            // 仅当真实蜡量耗尽才进入 Extinguishing（绝不按固定计时强行结束）
            if (candle_.waxRemaining <= 0.01f) {
                candle_.state   = CandleState::EXTINGUISHING;
                stateElapsedMs_ = 0u;
            }
            break;
        }

        case CandleState::EXTINGUISHING: {
            const float dur = (cfg_.extinguishDurationMs > 0u) ? static_cast<float>(cfg_.extinguishDurationMs) : 2200.0f;
            const float t   = clampf(static_cast<float>(stateElapsedMs_) / dur, 0.0f, 1.0f);
            const float rem = 1.0f - t;

            candle_.flameIntensity = rem * rem * 0.68f;
            candle_.temperature   += (0.18f - candle_.temperature) * (dtSec / (2.2f + dtSec));
            // 熄灭瞬间棉芯顶端短暂保持暗红余热
            candle_.wickGlow       = clampf(rem * 0.78f, 0.0f, 0.85f);

            if (stateElapsedMs_ >= cfg_.extinguishDurationMs) {
                candle_.state          = CandleState::SPENT;
                stateElapsedMs_        = 0u;
                candle_.flameIntensity = 0.0f;
            }
            break;
        }

        case CandleState::SPENT: {
            candle_.flameIntensity = 0.0f;
            candle_.wickGlow       = clampf(candle_.wickGlow - dtSec * 0.24f, 0.0f, 1.0f);
            candle_.temperature   += (0.04f - candle_.temperature) * (dtSec / (3.5f + dtSec));
            break;
        }
    }
}

void CandleScene::updateWaxAndPool(float realDtSec, float lifeDtSec, float soundAct) {
    const bool lit = (candle_.state == CandleState::IGNITION || candle_.state == CandleState::BURNING);

    // 1. 蜡体顶部温度热惯性
    const float targetWaxT = lit ? clampf(0.45f + candle_.flameIntensity * 0.55f, 0.0f, 1.0f) : 0.04f;
    const float waxTau     = (targetWaxT >= candle_.waxTemperature) ? 4.5f : 7.5f;
    candle_.waxTemperature += (targetWaxT - candle_.waxTemperature) * (realDtSec / (waxTau + realDtSec));

    // 2. 顶部液态蜡池发育与顶部受热逐列真实烧蚀演化（直接从上往下烧出凹碗、斜坡与缺口）
    const float span = candle_.initialHeight - cfg_.minRemainingHeightPx;
    if (lit && candle_.waxTemperature > 0.20f) {
        const float targetPool = clampf((candle_.waxTemperature - 0.18f) / 0.74f, 0.0f, 1.0f);
        candle_.meltPoolLevel += (targetPool - candle_.meltPoolLevel) * clampf(cfg_.meltPoolGrowRate * lifeDtSec * 1.6f, 0.0f, 1.0f);

        // 顶部蜡缘受热微软外膨
        const float targetLip = clampf(candle_.meltPoolLevel * 1.55f, 0.0f, 1.75f);
        candle_.topLipBulge += (targetLip - candle_.topLipBulge) * clampf(0.22f * lifeDtSec, 0.0f, 1.0f);
    } else {
        candle_.meltPoolLevel = clampf(candle_.meltPoolLevel - realDtSec * 0.035f, 0.0f, 1.0f);
    }

    // 3. 真实从上往下烧蚀（每一列独立消耗，倾斜时火焰炙烤侧显著融塌，由顶部剖面反推剩余高度与蜡量）
    if ((candle_.state == CandleState::BURNING || candle_.state == CandleState::IGNITION) &&
        candle_.waxRemaining > 0.0f) {
        const float soundMul = 1.0f + clampf(soundAct, 0.0f, 1.0f) * 0.26f;
        const float tiltMag  = clampf((fabsf(buoyX_) - 0.14f) / 0.72f, 0.0f, 1.0f);
        const float tiltMul  = 1.0f + tiltMag * 0.35f;
        candle_.burnRate     = soundMul * tiltMul;
        if (candle_.state == CandleState::BURNING) {
            candle_.burnTime += lifeDtSec;
        }

        // 基础垂直烧蚀速率（px/s），与总燃烧时长匹配
        const float ignScale      = (candle_.state == CandleState::IGNITION) ? 0.45f : 1.0f;
        const float basePxPerS    = span * cfg_.baseWaxBurnRate * candle_.burnRate *
                                    (0.75f + 0.35f * candle_.meltPoolLevel) * ignScale;
        const float uprightFactor = 1.0f - tiltMag;
        const float centerH       = (candle_.rimHeight[6] + candle_.rimHeight[7] +
                                     candle_.rimHeight[8] + candle_.rimHeight[9]) * 0.25f;
        const float rimEdgeH      = (candle_.rimHeight[0] + candle_.rimHeight[1] +
                                     candle_.rimHeight[kCandleRimPoints - 2u] + candle_.rimHeight[kCandleRimPoints - 1u]) * 0.25f;
        const float curCupDepth   = clampf(rimEdgeH - centerH, 0.0f, 12.0f);

        for (size_t i = 0; i < kCandleRimPoints; ++i) {
            const float u   = static_cast<float>(i) / static_cast<float>(kCandleRimPoints - 1u);
            const float nx  = (u - 0.5f) * 2.0f; // [-1..+1]
            const float r2  = nx * nx;

            // (a) 宽缓浅 U 形自然平衡杯口（中间大面积平缓，仅最外缘略高 ~3.2px，绝不挖成窄 V 形）
            const float idealWallRise = r2 * r2 * 2.6f + r2 * 0.55f;
            const float idealH        = centerH + idealWallRise;
            // excessH > 0：该处燃烧落后、凸起更高，更靠近炽热外焰；< 0：已烧得更低，远离外焰受蜡池保护
            const float excessH       = candle_.rimHeight[i] - idealH;

            // 高度负反馈调制基础烧蚀：高处略快、低处放缓，自然维持宽缓浅 U 形
            const float heightMod     = clampf(1.0f + excessH * 0.18f, 0.35f, 1.85f);

            // 点燃初期宽平开碗（浅于 2.8px 时平缓压低内池区域，不集中挖中心点）
            const float cupCarve      = (curCupDepth < 2.8f)
                                            ? (clampf(1.0f - r2 * r2, 0.0f, 1.0f) * 0.16f * candle_.flameIntensity)
                                            : 0.0f;

            // (b) 恢复直立时，燃烧落后的高凸部位因靠近外焰而加速融化，逐步追上整体燃烧进度
            const float outerFlameCatchUp = (excessH > 0.15f)
                                                ? (uprightFactor * clampf(excessH - 0.15f, 0.0f, 10.0f) * 0.26f * candle_.flameIntensity)
                                                : 0.0f;

            // (c) 倾斜火焰直接炙烤偏烧：火焰偏向 buoyX_ 一侧直接烤融该侧蜡缘，几秒内可见斜塌缺口
            const float flameSide     = clampf(nx * buoyX_ * 1.30f + 0.10f * tiltMag, 0.0f, 1.0f);
            const float localDrop     = centerH - candle_.rimHeight[i];
            const float slopeCap      = clampf(1.0f - (localDrop / 10.5f), 0.08f, 1.0f);
            const float tiltBurn      = tiltMag * flameSide * (0.40f + 1.55f * flameSide) *
                                        candle_.flameIntensity * slopeCap;

            // (d) 重力低侧因热液态蜡汇聚带来的温和溢流软化
            const float poolPourSide  = clampf(nx * gravX_, 0.0f, 1.0f);
            const float pourSoften    = tiltMag * poolPourSide * 0.20f * candle_.meltPoolLevel * slopeCap;

            // 固有轻微不均匀性（保持手工蜡烛自然非对称）
            const float irreg         = clampf(0.90f + candle_.rimNoise[i] * 0.18f, 0.72f, 1.20f);

            const float dynamicMul    = fastDemo_ ? 3.5f : 1.0f;
            const float colBurnPx     = (basePxPerS * heightMod * lifeDtSec +
                                         (cupCarve + outerFlameCatchUp + tiltBurn + pourSoften) * realDtSec * dynamicMul) * irreg;

            candle_.rimHeight[i] = clampf(candle_.rimHeight[i] - colBurnPx,
                                          cfg_.minRemainingHeightPx,
                                          candle_.initialHeight + 2.0f);
        }

        // 热蜡软化柔和扩散（模拟受热黏稠蜡缘圆润塌陷，避免尖刺锯齿与窄 V 凹角）
        const float relax = clampf(0.75f * realDtSec, 0.0f, 0.16f);
        if (relax > 0.0001f) {
            float tmpH[kCandleRimPoints];
            for (size_t i = 0; i < kCandleRimPoints; ++i) {
                const float l = candle_.rimHeight[(i > 0u) ? (i - 1u) : 0u];
                const float c = candle_.rimHeight[i];
                const float r = candle_.rimHeight[(i + 1u < kCandleRimPoints) ? (i + 1u) : (kCandleRimPoints - 1u)];
                const float avgNeighbor = (l + r) * 0.5f;
                tmpH[i] = c + (avgNeighbor - c) * relax;
            }
            memcpy(candle_.rimHeight, tmpH, sizeof(tmpH));
        }

        // 由真实逐列高度剖面反推整体剩余高度、局部下陷深度与剩余蜡量
        float sumH = 0.0f;
        float maxH = cfg_.minRemainingHeightPx;
        for (size_t i = 0; i < kCandleRimPoints; ++i) {
            sumH += candle_.rimHeight[i];
            if (candle_.rimHeight[i] > maxH) {
                maxH = candle_.rimHeight[i];
            }
        }
        const float avgH = sumH / static_cast<float>(kCandleRimPoints);
        for (size_t i = 0; i < kCandleRimPoints; ++i) {
            candle_.rimMeltDepth[i] = clampf(maxH - candle_.rimHeight[i], 0.0f, 18.0f);
        }
        candle_.remainingHeight = clampf(avgH, cfg_.minRemainingHeightPx, candle_.initialHeight + 2.0f);
        candle_.waxRemaining    = clampf((avgH - cfg_.minRemainingHeightPx) / ((span > 1.0f) ? span : 1.0f), 0.0f, 1.0f);
    }
}

void CandleScene::spawnWaxDrip() {
    WaxDrip* slot = nullptr;
    for (size_t i = 0; i < kMaxWaxDrips; ++i) {
        if (!drips_[i].active) {
            slot = &drips_[i];
            break;
        }
    }
    if (slot == nullptr) {
        // 池满时仅回收最老的一条已凝固浅痕，绝不覆盖正在流动的液态蜡
        uint16_t oldestId = 0xFFFFu;
        for (size_t i = 0; i < kMaxWaxDrips; ++i) {
            if (drips_[i].solidified && drips_[i].id < oldestId) {
                oldestId = drips_[i].id;
                slot     = &drips_[i];
            }
        }
        if (slot == nullptr) {
            return;
        }
    }

    // 优先从已被烧低的顶部缺口或倾斜较低一侧的融化边缘溢出，自然衔接真实轮廓
    size_t lowestIdx = 0u;
    float  lowestScore = 1e9f;
    for (size_t i = 1u; i + 1u < kCandleRimPoints; ++i) {
        const float nx = (static_cast<float>(i) / static_cast<float>(kCandleRimPoints - 1u)) * 2.0f - 1.0f;
        // 越低、越靠近重力低侧得分越低（越容易溢出）
        const float score = candle_.rimHeight[i] - nx * gravX_ * 6.0f + randFloat(-1.2f, 1.2f);
        if (score < lowestScore) {
            lowestScore = score;
            lowestIdx   = i;
        }
    }
    const float notchNorm = (static_cast<float>(lowestIdx) / static_cast<float>(kCandleRimPoints - 1u)) * 2.0f - 1.0f;
    float side = clampf(notchNorm + randFloat(-0.15f, 0.15f), -0.76f, 0.76f);

    const float startX = candle_.centerX + side * (candle_.radius - 2.0f);
    const float startY = sampleFrontTopY(side) - 0.4f;

    memset(slot, 0, sizeof(WaxDrip));
    if (nextDripId_ == 0u) nextDripId_ = 1u;
    slot->active        = true;
    slot->id            = nextDripId_++;
    slot->state         = WaxDripState::LIQUID;
    slot->solidified    = false;
    slot->sideNorm      = side;
    slot->startX        = startX;
    slot->startY        = startY;
    slot->headX         = startX;
    slot->headY         = startY + 1.0f;
    slot->xOffset       = 0.0f;
    slot->length        = 1.0f;

    // 三档自然流长分布：约 45% 中途凝固，35% 较长优雅蜡痕，20% 热涌长流可延伸至蜡烛底部
    const float roll = randFloat(0.0f, 1.0f);
    const float availH = clampf(candle_.baseY - startY, 18.0f, 110.0f);
    if (roll < 0.22f) {
        // 偶尔出现的较热长流：黏度略低，可缓缓延伸到蜡烛底部形成完整长蜡痕
        slot->targetMaxLen = availH + 4.0f;
        slot->viscosity    = randFloat(0.68f, 0.88f);
        slot->temp         = clampf(0.92f + candle_.waxTemperature * 0.08f, 0.88f, 1.0f);
        slot->width        = randFloat(2.0f, 3.0f);
    } else if (roll < 0.58f) {
        slot->targetMaxLen = randFloat(availH * 0.45f, availH * 0.82f);
        slot->viscosity    = randFloat(0.85f, 1.15f);
        slot->temp         = clampf(0.84f + candle_.waxTemperature * 0.16f, 0.78f, 1.0f);
        slot->width        = randFloat(1.7f, 2.7f);
    } else {
        slot->targetMaxLen = randFloat(14.0f, clampf(availH * 0.42f, 18.0f, 44.0f));
        slot->viscosity    = randFloat(1.05f, 1.38f);
        slot->temp         = clampf(0.76f + candle_.waxTemperature * 0.20f, 0.72f, 0.96f);
        slot->width        = randFloat(1.5f, 2.5f);
    }
    slot->thickness     = randFloat(0.78f, 1.30f);
    slot->flowProgress  = 0.0f;
    slot->solidProgress = 0.0f;
    slot->flowSpeed     = randFloat(2.0f, 3.5f) / slot->viscosity; // 黏稠缓流，绝不像水
    slot->dirSmoothX    = gravX_ * 0.48f + randFloat(-0.15f, 0.15f);
    slot->seed          = nextRand();

    slot->pathX[0]      = startX;
    slot->pathY[0]      = startY;
    slot->pathX[1]      = slot->headX;
    slot->pathY[1]      = slot->headY;
    slot->nodeCount     = 2u;
}

void CandleScene::updateWaxDrips(float realDtSec, float lifeDtSec) {
    // 1. 依据蜡池发育度、温度与设备倾角触发新蜡液（倾斜时低侧蜡池溢出，明显加速滴下蜡泪）
    const float tiltMag = fabsf(gravX_);
    const bool  tiltedPour = (tiltMag > 0.25f) && (candle_.meltPoolLevel > 0.14f) && (candle_.waxTemperature > 0.22f);
    if (candle_.state == CandleState::BURNING &&
        ((candle_.meltPoolLevel > 0.32f && candle_.waxTemperature > 0.36f) || tiltedPour)) {
        const float tiltRateBoost = (tiltMag > 0.22f) ? (1.0f + clampf((tiltMag - 0.22f) * 4.5f, 0.0f, 3.5f)) : 1.0f;
        nextDripTimerSec_ -= lifeDtSec * tiltRateBoost;
        if (nextDripTimerSec_ <= 0.0f) {
            spawnWaxDrip();
            const float tiltSpeedup = 1.0f - clampf(tiltMag * 0.55f, 0.0f, 0.55f);
            nextDripTimerSec_ = randFloat(cfg_.dripMinIntervalSec, cfg_.dripMaxIntervalSec) * tiltSpeedup;
        }
    }

    const float minWallX = candle_.centerX - candle_.radius + 1.5f;
    const float maxWallX = candle_.centerX + candle_.radius - 1.5f;

    // 2. 推进三态生命周期（Liquid -> Cooling -> Solidified），严格约束在蜡烛外壁表面
    for (size_t i = 0; i < kMaxWaxDrips; ++i) {
        WaxDrip& d = drips_[i];
        if (!d.active) {
            continue;
        }

        // 若该列蜡烛顶部已烧到该蜡痕起点以下，沿真实顶部融化曲线平滑裁短起点（避免蜡痕悬空）
        const float localTopY = sampleFrontTopY(d.sideNorm) + 0.8f;
        if (d.startY < localTopY) {
            d.startY = localTopY;
            if (d.nodeCount > 0u && d.pathY[0] < d.startY) {
                d.pathY[0] = d.startY;
            }
            if (d.headY <= d.startY + 1.2f) {
                d.active = false;
                continue;
            }
            d.length = d.headY - d.startY;
        }

        if (d.state == WaxDripState::SOLIDIFIED || d.solidified) {
            // 已凝固蜡痕永久锁定在原表面路径上，绝不因后续倾斜重新流动
            continue;
        }

        // 冷却速率随离热池距离、黏稠度与熄火状态递增（较长流目标更耐冷，可缓缓到达底部）
        const float reachRatio = clampf(d.length / (d.targetMaxLen > 4.0f ? d.targetMaxLen : 20.0f), 0.0f, 1.2f);
        const float longRunCool = (d.targetMaxLen > candle_.remainingHeight * 0.90f) ? 0.55f : 1.0f;
        const float coolRate    = (0.026f + reachRatio * 0.068f) * d.viscosity * longRunCool +
                                  (candle_.state != CandleState::BURNING ? 0.16f : 0.0f);
        d.temp          = clampf(d.temp - coolRate * lifeDtSec, 0.0f, 1.0f);
        d.solidProgress = clampf(1.0f - d.temp, 0.0f, 1.0f);
        d.flowProgress  = clampf(reachRatio, 0.0f, 1.0f);

        if (d.solidProgress >= 0.90f || d.length >= d.targetMaxLen) {
            d.state         = WaxDripState::SOLIDIFIED;
            d.solidified    = true;
            d.solidProgress = 1.0f;
            continue;
        } else if (d.solidProgress >= 0.35f) {
            d.state = WaxDripState::COOLING;
        } else {
            d.state = WaxDripState::LIQUID;
        }

        // 黏稠流速：冷却期呈二次减速
        const float viscMul  = clampf((d.temp - 0.10f) / 0.90f, 0.0f, 1.0f);
        const float effSpeed = d.flowSpeed * viscMul * viscMul;

        if (effSpeed > 0.06f) {
            // 平滑跟踪共享重力横向分量 + 极轻微自然表面蜿蜒（绝不跳变、绝不脱离蜡体）
            const float wander = sinf(d.length * 0.18f + static_cast<float>(d.seed & 63u)) * 0.18f;
            const float targetDirX = clampf(gravX_ * 0.72f + wander, -0.85f, 0.85f);
            d.dirSmoothX += (targetDirX - d.dirSmoothX) * clampf(realDtSec / (0.35f + realDtSec), 0.0f, 1.0f);

            const float downFactor = clampf(gravY_, 0.22f, 1.0f);
            const float dy = effSpeed * downFactor * lifeDtSec;
            const float dx = effSpeed * d.dirSmoothX * 0.65f * lifeDtSec;

            d.headY   += dy;
            d.headX    = clampf(d.headX + dx, minWallX, maxWallX);
            d.xOffset  = d.headX - d.startX;
            d.length   = d.headY - d.startY;

            // 记录弯曲表面路径节点（每前进 ~8px 固化一个中间拐点）
            if (d.nodeCount >= 2u) {
                const uint8_t lastIdx = d.nodeCount - 1u;
                d.pathX[lastIdx] = d.headX;
                d.pathY[lastIdx] = d.headY;

                const float segDy = d.headY - d.pathY[lastIdx - 1u];
                if (segDy >= 8.5f && d.nodeCount < kWaxDripNodes) {
                    d.pathX[d.nodeCount] = d.headX;
                    d.pathY[d.nodeCount] = d.headY;
                    ++d.nodeCount;
                }
            }

            if (d.headY >= candle_.baseY - 1.0f) {
                d.headY         = candle_.baseY - 1.0f;
                d.length        = d.headY - d.startY;
                d.state         = WaxDripState::SOLIDIFIED;
                d.solidified    = true;
                d.solidProgress = 1.0f;
                if (d.nodeCount >= 1u) {
                    d.pathY[d.nodeCount - 1u] = d.headY;
                }
                candle_.accumulatedWax = clampf(candle_.accumulatedWax + 0.11f, 0.0f, 1.0f);
            }
        } else {
            d.state         = WaxDripState::SOLIDIFIED;
            d.solidified    = true;
            d.solidProgress = 1.0f;
        }
    }
}

void CandleScene::updateWick(float realDtSec, float lifeDtSec, float swayNorm) {
    const bool lit = (candle_.state == CandleState::IGNITION || candle_.state == CandleState::BURNING);

    if (lit) {
        // 棉芯不可逆炭化
        candle_.wickCharProgress = clampf(candle_.wickCharProgress + 0.022f * lifeDtSec,
                                          candle_.wickCharProgress, 1.0f);
        // 燃烧过程中棉芯长度略微变化（自修剪在 8.5~11.5px 之间）
        const float targetLen = 9.0f + 1.8f * (1.0f - candle_.wickCharProgress * 0.45f);
        candle_.wickLength += (targetLen - candle_.wickLength) * clampf(0.3f * lifeDtSec, 0.0f, 1.0f);

        // 棉芯卷曲：随炭化加深向一侧卷成细小弯钩，叠加极慢惯性的重力与火焰摆动偏置（绝不随 IMU 抖动）
        const float baseDir = ((candle_.seed & 1u) != 0u) ? 1.0f : -1.0f;
        const float targetCurl = clampf(
            baseDir * (0.15f + candle_.wickCharProgress * 0.58f) +
            buoyX_ * 0.26f +
            swayNorm * 0.10f,
            -0.95f, 0.95f
        );
        candle_.wickCurl += (targetCurl - candle_.wickCurl) * (realDtSec / (4.2f + realDtSec));
    }
}

void CandleScene::updateFlameAndLighting(SceneContext& ctx, uint32_t dtMs, float soundAct) {
    if (ctx.engine == nullptr) {
        return;
    }

    atmosphere::FireBreathParams bp{};
    if (ctx.breathing != nullptr) {
        ctx.breathing->update(dtMs, interaction::FireMode::GENTLE, soundAct * 0.55f);
        bp = ctx.breathing->params();
    } else {
        bp.flameEnergy      = 1.0f;
        bp.brightnessFactor = 1.0f;
        bp.heightFactor     = 1.0f;
        bp.heatFactor       = 1.0f;
        bp.glowFactor       = 1.0f;
        bp.tipSwayNorm      = 0.0f;
    }

    flameDynPhaseQ8_ += static_cast<int32_t>((95u * dtMs) / 1000u);
    if (flameDynPhaseQ8_ >= (1 << 20)) {
        flameDynPhaseQ8_ -= (1 << 20);
    }
    const float stretchNoise = static_cast<float>(
        flame::VelocityField::sampleSmoothNoise2D(flameDynPhaseQ8_, 59, 1327u)
    ) / 256.0f;

    float wickBaseX = 0.0f, wickBaseY = 0.0f, wickTipX = 0.0f, wickTipY = 0.0f;
    computeWickTip(wickBaseX, wickBaseY, wickTipX, wickTipY);

    const atmosphere::FlameEstablishParams& ep = flameEstablish_.params();
    const bool estActive = flameEstablish_.isEstablishing();
    const float estH     = estActive ? ep.flameHeight    : 1.0f;
    const float estW     = estActive ? ep.flameWidth     : 1.0f;
    const float estInt   = estActive ? ep.flameIntensity : 1.0f;
    const float estTurb  = estActive ? ep.turbulence     : 1.0f;
    const float estLum   = estActive ? ep.luminosity     : 1.0f;

    // 1. 火焰方向严格朝向真实重力反方向 (buoyX_, buoyY_)
    flame::FlameConfig engCfg = baseFlameCfg_;
    engCfg.velocity.buoyancyDirXQ8 = static_cast<int16_t>(buoyX_ * 256.0f);
    engCfg.velocity.buoyancyDirYQ8 = static_cast<int16_t>(buoyY_ * 256.0f);
    engCfg.velocity.windX          = static_cast<int16_t>(bp.tipSwayNorm * (38.0f * estTurb) + tiltWindX_);
    engCfg.velocity.lowFreqAmpX    = static_cast<int16_t>(static_cast<float>(baseFlameCfg_.velocity.lowFreqAmpX) * estTurb);
    engCfg.velocity.highFreqAmpX   = static_cast<int16_t>(static_cast<float>(baseFlameCfg_.velocity.highFreqAmpX) * estTurb);

    const float stretchMul = 1.0f + stretchNoise * (0.11f + (estActive ? ep.flameTipVariation * 0.35f : 0.0f));
    const float hScale     = clampf(bp.heightFactor * stretchMul * (0.62f + candle_.flameIntensity * 0.42f) * estH, 0.26f, 1.24f);
    engCfg.velocity.upwardSpeed = static_cast<int16_t>(static_cast<float>(baseFlameCfg_.velocity.upwardSpeed) * hScale);

    if (candle_.state == CandleState::EXTINGUISHING || candle_.state == CandleState::SPENT) {
        engCfg.field.coolingLinear = static_cast<uint16_t>(baseFlameCfg_.field.coolingLinear + 360u);
    }
    ctx.engine->setConfig(engCfg);

    // 2. 单一水滴热源紧贴棉芯顶端注入（受 FlameEstablishment 形态与亮度过渡调制）
    if (candle_.flameIntensity > 0.05f) {
        const float gridX = wickTipX / 3.0f;
        const float gridY = (wickTipY - 2.0f) / 3.0f;

        flame::HeatSource src{};
        src.centerX   = static_cast<int16_t>(gridX * static_cast<float>(flame::FP_ONE));
        src.centerY   = static_cast<int16_t>(gridY * static_cast<float>(flame::FP_ONE));
        src.radiusX   = static_cast<int16_t>((2.7f + candle_.flameIntensity * 1.15f) * estW * static_cast<float>(flame::FP_ONE));
        src.radiusY   = static_cast<int16_t>((3.2f + candle_.flameIntensity * 1.65f) * estH * static_cast<float>(flame::FP_ONE));
        uint32_t inten = static_cast<uint32_t>(
            61000.0f * candle_.flameIntensity * estInt * estLum * bp.heatFactor * bp.brightnessFactor
        );
        src.intensity = static_cast<uint16_t>((inten > flame::TEMP_MAX) ? flame::TEMP_MAX : inten);
        src.flicker   = 62u;
        src.noiseSeed = 709u + (candle_.seed & 0xFFu);

        ctx.engine->injectHeat(src);
    }

    if (candle_.state != CandleState::UNLIT) {
        ctx.engine->step(dtMs);
    }

    // 3. 联动统一环境光照系统（光晕中心随棉芯高度下降与重力方向实时线性跟随）
    if (ctx.lighting != nullptr) {
        ctx.lighting->setBuoyancyTilt(buoyX_, buoyY_);
        ctx.lighting->setDynamicOffsetPx((wickTipX + buoyX_ * 18.0f) - 70.0f,
                                         (wickTipY + buoyY_ * 18.0f) - 102.0f);
        const float glowOut = clampf(candle_.flameIntensity * 0.95f + candle_.wickGlow * 0.14f, 0.0f, 1.20f);
        ctx.lighting->setExternalScaleQ8(static_cast<uint16_t>(glowOut * 256.0f));

        const uint8_t flameQ8 = static_cast<uint8_t>(clampf(candle_.flameIntensity * 225.0f, 0.0f, 255.0f));
        const uint8_t emberQ8 = static_cast<uint8_t>(clampf(candle_.wickGlow * 140.0f, 0.0f, 255.0f));
        ctx.lighting->update(dtMs, bp, flameQ8, flameQ8, flameQ8, emberQ8);
    }
}

void CandleScene::updateSmoke(uint32_t dtMs) {
    // 熄灭中后半段与 Spent 初期从棉芯顶端升起轻柔细烟，沿真实反重力方向飘散
    const bool allowSmoke =
        (candle_.state == CandleState::EXTINGUISHING && stateElapsedMs_ > (cfg_.extinguishDurationMs / 3u)) ||
        (candle_.state == CandleState::SPENT && stateElapsedMs_ < cfg_.smokeAfterburnMs);

    if (allowSmoke) {
        if (dtMs >= nextSmokeMs_) {
            float bx = 0.0f, by = 0.0f, tx = 0.0f, ty = 0.0f;
            computeWickTip(bx, by, tx, ty);
            const uint8_t alpha = (candle_.state == CandleState::SPENT)
                                      ? static_cast<uint8_t>(clampf(66.0f * (1.0f - static_cast<float>(stateElapsedMs_) / static_cast<float>(cfg_.smokeAfterburnMs + 1u)), 20.0f, 66.0f))
                                      : 68u;
            smokeSystem_.spawnWisp(tx, ty - 1.0f, 0, alpha);
            nextSmokeMs_ = 160u + (nextRand() % 180u);
        } else {
            nextSmokeMs_ -= dtMs;
        }
    }

    smokeSystem_.update(dtMs, 0, buoyX_, buoyY_);
}

void CandleScene::update(SceneContext& ctx, uint32_t dtMs) {
    if (dtMs > 100u) {
        dtMs = 100u;
    }

    const float realDtSec = static_cast<float>(dtMs) / 1000.0f;
    const float lifeDtSec = realDtSec * cfg_.timeScale;

    // 1. 同步共享 IMU 屏幕重力并平滑浮力方向（平放桌面时退化为柔和向上浮力，绝不除零）
    const float rawGx = ctx.imuReady ? ctx.gravityX : 0.0f;
    const float rawGy = ctx.imuReady ? ctx.gravityY : 1.0f;
    const float rawGz = ctx.imuReady ? ctx.gravityZ : 0.0f;

    const float gAlpha = realDtSec / (0.022f + realDtSec);
    gravX_ += (rawGx - gravX_) * gAlpha;
    gravY_ += (rawGy - gravY_) * gAlpha;
    gravZ_ += (rawGz - gravZ_) * gAlpha;

    const float gPlanar = sqrtf(gravX_ * gravX_ + gravY_ * gravY_);
    if (gPlanar > 0.22f) {
        buoyX_ = -gravX_ / gPlanar;
        buoyY_ = -gravY_ / gPlanar;
    } else {
        buoyX_ = 0.0f;
        buoyY_ = -0.78f;
    }
    const float dBuoyX = clampf((buoyX_ - prevBuoyX_) / (realDtSec > 0.005f ? realDtSec : 0.033f), -5.0f, 5.0f);
    prevBuoyX_ = buoyX_;
    tiltWindX_ = clampf(dBuoyX * 14.0f, -72.0f, 72.0f);

    const float soundAct = (ctx.sound != nullptr) ? ctx.sound->activity() : 0.0f;
    const float swayNorm = (ctx.breathing != nullptr) ? ctx.breathing->params().tipSwayNorm : 0.0f;

    // 麦克风交互深化：持续吹气可直接吹灭烛火（轻吹则仅摇曳）
    if (candle_.state == CandleState::BURNING && soundAct > 0.42f) {
        blowOutAccumMs_ += dtMs;
        if (blowOutAccumMs_ >= 220u) {
            blowOutAccumMs_ = 0u;
            candle_.state = CandleState::EXTINGUISHING;
            stateElapsedMs_ = 0u;
            candle_.wickGlow = 0.72f;
            if (ctx.sfx != nullptr) {
                ctx.sfx->play(audio::SoundEffect::MATCH_WHOOSH_OUT, 0.72f);
            }
        }
    } else {
        blowOutAccumMs_ = 0u;
    }

    // 蜡烛燃烧轻柔白噪音（代码保持打开，由半双工仲裁自动与麦克风协调）
    if (ctx.sfx != nullptr &&
        (candle_.state == CandleState::BURNING || candle_.state == CandleState::IGNITION)) {
        const float ambVol = clampf(0.12f + candle_.flameIntensity * 0.10f, 0.10f, 0.22f);
        ctx.sfx->play(audio::SoundEffect::FIRE_AMBIENT, ambVol);
    }

    // 低频推进液态蜡池微动相位与方向性高光水平偏移（平滑跟随火焰摆动与重力偏转，绝不跳动）
    poolShimmerPhaseQ8_ += static_cast<int32_t>((46u * dtMs) / 1000u);
    if (poolShimmerPhaseQ8_ >= (1 << 20)) {
        poolShimmerPhaseQ8_ -= (1 << 20);
    }
    const float targetPoolShift = clampf(buoyX_ * 3.8f + swayNorm * 2.2f + candle_.wickCurl * 2.0f, -5.5f, 5.5f);
    poolLightShiftX_ += (targetPoolShift - poolLightShiftX_) * (realDtSec / (0.28f + realDtSec));

    // 2. 独立蜡烛生命周期与子系统按序更新
    updateStateMachine(dtMs, soundAct);
    flameEstablish_.update(dtMs);
    updateWaxAndPool(realDtSec, lifeDtSec, soundAct);
    updateWaxDrips(realDtSec, lifeDtSec);
    updateWick(realDtSec, lifeDtSec, swayNorm);
    updateFlameAndLighting(ctx, dtMs, soundAct);
    updateSmoke(dtMs);

    // Polish A1：蜡烛点燃初期极细微淡白烟（随棉芯成功引燃迅速停止产生）
    if (candle_.state == CandleState::IGNITION) {
        if (dtMs >= nextIgnSmokeMs_) {
            float bx = 0.0f, by = 0.0f, tx = 0.0f, ty = 0.0f;
            computeWickTip(bx, by, tx, ty);
            const float fade = clampf(1.0f - (static_cast<float>(stateElapsedMs_) / static_cast<float>(cfg_.ignitionDurationMs + 1u)), 0.15f, 1.0f);
            ignitionSmoke_.emit(tx, ty - 1.0f, atmosphere::IgnitionSmokePreset::CANDLE,
                                buoyX_, buoyY_, fade);
            nextIgnSmokeMs_ = 160u + (nextRand() % 110u);
        } else {
            nextIgnSmokeMs_ -= dtMs;
        }
    }
    ignitionSmoke_.update(dtMs, buoyX_, buoyY_, soundAct * 0.25f);
}

void CandleScene::drawCandleBackRim(M5Canvas& canvas, float surfaceLight, float flameGlow, bool byteSwap) const {
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t dstW = canvas.width();
    const int32_t dstH = canvas.height();
    if (frameBuf == nullptr || dstW <= 0 || dstH <= 0) {
        return;
    }

    const int32_t cx      = static_cast<int32_t>(candle_.centerX);
    const float   radF    = candle_.radius;
    const int32_t drawRad = static_cast<int32_t>(radF) + 1;
    const int32_t botY    = static_cast<int32_t>(candle_.baseY);
    const float   litAmt  = clampf(surfaceLight * (0.26f + candle_.flameIntensity * 0.86f), 0.14f, 1.15f);
    const float   innerWarm = clampf(candle_.flameIntensity * (0.45f + flameGlow * 0.65f), 0.0f, 1.25f);

    for (int32_t dx = -drawRad; dx <= drawRad; ++dx) {
        const int32_t px = cx + dx;
        if (px < 0 || px >= dstW) continue;

        const float absDx = fabsf(static_cast<float>(dx));
        const float sideCov = clampf(radF - absDx + 0.45f, 0.0f, 1.0f);
        if (sideCov <= 0.04f) continue;

        const float nx       = clampf(static_cast<float>(dx) / radF, -1.0f, 1.0f);
        const float cylShade = sqrtf(clampf(1.0f - nx * nx, 0.0f, 1.0f));
        const float backYF   = sampleBackTopY(nx);
        const float frontYF  = sampleFrontTopY(nx);

        const int32_t yStart = static_cast<int32_t>(floorf(backYF));
        const int32_t yEnd   = static_cast<int32_t>(ceilf(frontYF)) + 5;
        if (yEnd <= yStart) continue;

        const float wallSpan = clampf(frontYF - backYF + 4.0f, 3.0f, 24.0f);

        for (int32_t y = yStart; y <= yEnd; ++y) {
            if (y < 0 || y >= dstH || y >= botY) continue;

            float cov = sideCov;
            if (y == yStart) {
                cov *= clampf(1.0f - (backYF - static_cast<float>(yStart)), 0.0f, 1.0f);
            }
            if (cov <= 0.04f) continue;

            // 后壁内侧：上缘略浅奶白，向下进入凹坑内部受火焰直接照亮呈深暖琥珀象牙色
            const float depthT = clampf((static_cast<float>(y) - backYF) / wallSpan, 0.0f, 1.0f);
            const float rimLight = clampf(0.45f + cylShade * 0.52f, 0.30f, 1.0f);
            const float warmBoost = (0.35f + depthT * 0.65f) * (0.45f + cylShade * 0.55f) * innerWarm;

            const uint8_t r = static_cast<uint8_t>(clampf((176.0f * rimLight) * litAmt + 24.0f + warmBoost * 68.0f, 24.0f, 252.0f));
            const uint8_t g = static_cast<uint8_t>(clampf((156.0f * rimLight) * litAmt + 18.0f + warmBoost * 34.0f, 20.0f, 224.0f));
            const uint8_t b = static_cast<uint8_t>(clampf((122.0f * rimLight) * litAmt + 14.0f - warmBoost * 10.0f, 14.0f, 178.0f));

            uint16_t& dstPix = frameBuf[static_cast<uint32_t>(y) * static_cast<uint32_t>(dstW) + static_cast<uint32_t>(px)];
            dstPix = alphaBlend565(dstPix, r, g, b, static_cast<uint8_t>(cov * 255.0f), byteSwap);
        }
    }
}

void CandleScene::drawCandleBody(M5Canvas& canvas, float surfaceLight, bool byteSwap) const {
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t dstW = canvas.width();
    const int32_t dstH = canvas.height();
    if (frameBuf == nullptr || dstW <= 0 || dstH <= 0) {
        return;
    }

    const int32_t cx   = static_cast<int32_t>(candle_.centerX);
    const float   radF = candle_.radius;
    const int32_t rad  = static_cast<int32_t>(radF);
    const int32_t botY = static_cast<int32_t>(candle_.baseY);

    const float litAmt  = clampf(surfaceLight * (0.25f + candle_.flameIntensity * 0.85f), 0.14f, 1.15f);
    const float tiltMag = clampf((fabsf(buoyX_) - 0.14f) / 0.72f, 0.0f, 1.0f);

    // D1：动态火焰光源方向（靠近火焰一侧暖亮、背光一侧柔暗，不再使用死板统一渐变）
    const float lightDirX = clampf(poolLightShiftX_ * 0.12f + buoyX_ * 0.42f, -0.78f, 0.78f);

    // 1. 底部少量凝固积蜡底座（位于蜡柱最底端外沿之下，不切割圆柱前壁）
    if (candle_.accumulatedWax > 0.04f) {
        const int32_t collarRx = rad + static_cast<int32_t>(2.0f + candle_.accumulatedWax * 6.5f);
        const int32_t collarRy = static_cast<int32_t>(2.0f + candle_.accumulatedWax * 2.4f);
        const uint8_t cr = static_cast<uint8_t>(clampf(122.0f * litAmt + 26.0f, 26.0f, 192.0f));
        const uint8_t cg = static_cast<uint8_t>(clampf(110.0f * litAmt + 22.0f, 22.0f, 178.0f));
        const uint8_t cb = static_cast<uint8_t>(clampf(92.0f  * litAmt + 18.0f, 18.0f, 150.0f));
        canvas.fillEllipse(cx, botY + 2, collarRx, collarRy, rgb565(cr, cg, cb));
    }

    // 2. 厚重柔软的手工圆柱蜡体前壁（真实底部下半弧透视 + D1 方向受光 + D2 局部次表面透光 + D3 克制微起伏）
    const int32_t drawRad = rad + 2;
    const float bodySpanY = (candle_.initialHeight > 1.0f) ? candle_.initialHeight : 104.0f;

    for (int32_t dx = -drawRad; dx <= drawRad; ++dx) {
        const int32_t px = cx + dx;
        if (px < 0 || px >= dstW) continue;

        const float nx = clampf(static_cast<float>(dx) / radF, -1.0f, 1.0f);
        const float cylShade = sqrtf(clampf(1.0f - nx * nx, 0.0f, 1.0f));

        // D1：圆柱曲面漫反射 + 动态火焰侧暖光/背光柔暗
        const float dirLight = clampf(nx * lightDirX, -0.85f, 0.85f);
        const float lightCyl = clampf(0.30f + cylShade * 0.64f + dirLight * 0.16f, 0.20f, 1.08f);

        const float colTopYF  = sampleFrontTopY(nx);
        // 正确俯视透视底边：仅绘制圆柱底部向下的柔和下半弧，绝不画整椭圆露出“底部圆圈”
        const float colBotYF  = static_cast<float>(botY) + cylShade * 2.8f;
        const int32_t colTopY = static_cast<int32_t>(floorf(colTopYF));
        const int32_t colBotY = static_cast<int32_t>(ceilf(colBotYF));
        const int32_t colH    = colBotY - colTopY;
        if (colH <= 0) continue;

        const int32_t subSurfH = (colH < 40) ? colH : 40;
        // 火焰倾斜炙烤侧增强上部半透明暖橙透光，直观体现局部受热软化
        const float heatSideBias = clampf(nx * buoyX_, 0.0f, 1.0f) * tiltMag * 0.45f;
        // D2：薄壁边缘次表面透光（外侧薄壁在火焰附近微微透出暖橙光，体现蜡的厚度而非塑料）
        const float rimThin = clampf((fabsf(nx) - 0.48f) / 0.48f, 0.0f, 1.0f);
        const float rimTrans = rimThin * (1.0f - rimThin * 0.35f) * (0.65f + clampf(dirLight, 0.0f, 0.8f) * 0.55f);
        const float glowPow  = candle_.flameIntensity * (0.42f + 0.52f * cylShade + heatSideBias + rimTrans * 0.48f);

        const float absDx = fabsf(static_cast<float>(dx));
        const bool checkSideAA = (absDx >= radF - 1.8f);

        for (int32_t y = colTopY; y <= colBotY; ++y) {
            if (y < 0 || y >= dstH) continue;

            // 亚像素覆盖率（同时平滑顶缘、左右侧壁与底部下半弧，彻底消除锯齿与硬折边）
            float cov = 1.0f;
            if (y == colTopY) {
                cov *= clampf(1.0f - (colTopYF - static_cast<float>(colTopY)), 0.0f, 1.0f);
            }
            if (y == colBotY) {
                cov *= clampf(colBotYF - static_cast<float>(colBotY - 1), 0.0f, 1.0f);
            }

            // D3：基于固定平滑轮廓数组的极克制纵向微起伏（绝无逐帧随机或噪点）
            const float v = clampf(static_cast<float>(colBotY - y) / bodySpanY, 0.0f, 1.0f);
            const float sv = v * static_cast<float>(kCandleSidePoints - 1u);
            const size_t s0 = static_cast<size_t>(sv);
            const size_t s1 = (s0 + 1u < kCandleSidePoints) ? (s0 + 1u) : s0;
            const float sf = sv - static_cast<float>(s0);
            const float sideOff = (dx < 0)
                                      ? (candle_.sideWallL[s0] + (candle_.sideWallL[s1] - candle_.sideWallL[s0]) * sf)
                                      : (candle_.sideWallR[s0] + (candle_.sideWallR[s1] - candle_.sideWallR[s0]) * sf);

            if (checkSideAA) {
                const float nearTop = clampf(1.0f - static_cast<float>(y - colTopY) / 16.0f, 0.0f, 1.0f);
                const float localRad = radF + sideOff + (candle_.topLipBulge + heatSideBias * 1.1f) * nearTop * nearTop * 0.50f;
                const float sideCov  = clampf(localRad - absDx + 0.65f, 0.0f, 1.0f);
                cov *= sideCov;
            }
            if (cov <= 0.04f) continue;

            const int32_t dy = y - colTopY;
            // D1：按到火焰的纵向真实距离柔和衰减受光 + 底部接触环境光遮蔽（Contact AO）
            const float distAtten = 1.0f - clampf(static_cast<float>(dy) / 155.0f, 0.0f, 0.34f);
            const float botDist   = static_cast<float>(colBotY - y);
            const float footAO    = (botDist < 10.0f) ? (0.68f + 0.32f * (botDist / 10.0f)) : 1.0f;
            // D3：极克制的局部手工厚薄微起伏明暗（±4%）
            const float microRelief = 1.0f + sideOff * 0.055f;
            const float effLight = lightCyl * distAtten * footAO * microRelief * litAmt;

            // 背光一侧略微偏暖灰沉、向光一侧偏温润奶油象牙
            const float warmShift = dirLight * 10.0f * candle_.flameIntensity;
            float rf = 198.0f * effLight + 24.0f + warmShift;
            float gf = 185.0f * effLight + 20.0f + warmShift * 0.5f;
            float bf = 156.0f * effLight + 16.0f - warmShift * 0.4f;

            // D2：火焰附近上部蜡体次表面暖橙透光（平滑二次衰减）
            if (dy < subSurfH) {
                const float g = 1.0f - (static_cast<float>(dy) / static_cast<float>(subSurfH));
                const float warm = g * g * glowPow;
                rf += warm * 78.0f;
                gf += warm * 38.0f;
                bf -= warm * 16.0f;
            }
            // 前缘圆润蜡唇微亮边（顶部 0..2px，清晰勾勒出真实融化凹陷与斜坡轮廓，同时柔和不生硬）
            if (dy <= 2) {
                const float lipK = (1.0f - static_cast<float>(dy) * 0.36f) * (0.28f + 0.72f * cylShade) * litAmt;
                rf += lipK * 24.0f;
                gf += lipK * 20.0f;
                bf += lipK * 14.0f;
            }

            const uint8_t r  = static_cast<uint8_t>(clampf(rf, 18.0f, 255.0f));
            const uint8_t gr = static_cast<uint8_t>(clampf(gf, 15.0f, 242.0f));
            const uint8_t b  = static_cast<uint8_t>(clampf(bf, 12.0f, 204.0f));

            uint16_t& dstPix = frameBuf[static_cast<uint32_t>(y) * static_cast<uint32_t>(dstW) + static_cast<uint32_t>(px)];
            dstPix = alphaBlend565(dstPix, r, gr, b, static_cast<uint8_t>(cov * 255.0f), byteSwap);
        }
    }
}

void CandleScene::drawWaxPool(M5Canvas& canvas, float surfaceLight, float flameGlow, bool byteSwap) const {
    if (candle_.meltPoolLevel <= 0.04f) {
        return;
    }
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t dstW = canvas.width();
    const int32_t dstH = canvas.height();
    if (frameBuf == nullptr || dstW <= 0 || dstH <= 0) {
        return;
    }

    const float cxF  = candle_.centerX;
    const float radF = candle_.radius;

    // 液态蜡池高度严格嵌入真实顶部凹坑内部（绝不用固定椭圆盖平顶部轮廓）
    const float centerFrontY = sampleFrontTopY(0.0f);
    const float centerBackY  = sampleBackTopY(0.0f);
    const float litAmt = clampf(surfaceLight * (0.28f + candle_.flameIntensity * 0.85f), 0.16f, 1.15f);
    // 液态光泽系数：火焰熄灭或蜡池冷却为半凝固态时，光泽与高光自然衰减
    const float liquidGloss = clampf(candle_.meltPoolLevel * (0.35f + flameGlow * 0.85f) * candle_.flameIntensity, 0.0f, 1.15f);

    // 五层液态蜡池材质（嵌入后壁与前壁之间的真实杯口，含不规则轮廓、底层深暖、火焰方向性橙暖反射、湿润柔边高光）
    const float poolRx = 4.8f + candle_.meltPoolLevel * (radF - 6.2f);
    const float poolRy = 2.6f + candle_.meltPoolLevel * 3.0f;
    // 蜡池中心略随重力向低侧微偏，绝非死板对称圆
    const float poolCx = cxF + clampf(gravX_ * 2.4f, -2.8f, 2.8f) + (((candle_.seed & 2u) != 0u) ? 0.6f : -0.6f);
    const float poolCyBase = (centerBackY + centerFrontY) * 0.5f + 0.8f;

    // 低频液面微光波动（非逐帧随机）
    const float shimmer = static_cast<float>(
        flame::VelocityField::sampleSmoothNoise2D(poolShimmerPhaseQ8_, 41, 1823u)
    ) / 256.0f; // [-1..+1]

    const int32_t yMin = static_cast<int32_t>(floorf(poolCyBase - poolRy - 3.5f));
    const int32_t yMax = static_cast<int32_t>(ceilf(poolCyBase + poolRy + 4.5f));
    const int32_t xMin = static_cast<int32_t>(floorf(poolCx - poolRx - 1.0f));
    const int32_t xMax = static_cast<int32_t>(ceilf(poolCx + poolRx + 1.0f));

    // 方向性高光与火焰反射锚点（随火焰摆动与重力缓慢平滑偏移）
    const float spec1X = poolCx + poolLightShiftX_ * 0.55f - poolRx * 0.28f;
    const float spec1Y = poolCyBase - poolRy * 0.18f;
    const float spec2X = poolCx + poolLightShiftX_ * 0.72f + poolRx * 0.34f;
    const float spec2Y = poolCyBase + poolRy * 0.22f;

    for (int32_t y = yMin; y <= yMax; ++y) {
        if (y < 0 || y >= dstH) continue;
        uint16_t* row = frameBuf + static_cast<uint32_t>(y) * static_cast<uint32_t>(dstW);

        for (int32_t x = xMin; x <= xMax; ++x) {
            if (x < 0 || x >= dstW) continue;
            const float bodyNx = (static_cast<float>(x) - cxF) / radF;
            if (fabsf(bodyNx) >= 0.96f) continue;

            // 液态蜡池不得越过真实后壁顶缘
            const float colBackY = sampleBackTopY(bodyNx);
            if (static_cast<float>(y) < colBackY + 0.8f) continue;

            // 液面随重力分量轻微倾斜（与真实重力低侧汇聚一致）
            const float localPoolCy = poolCyBase + (static_cast<float>(x) - cxF) * clampf(gravX_, -0.75f, 0.75f) * 0.12f;
            const float nx = (static_cast<float>(x) - poolCx) / poolRx;
            const float ny = (static_cast<float>(y) - localPoolCy) / poolRy;

            // 用固定种子 rimNoise 给蜡池轮廓加入柔和不规则扰动
            const float u   = clampf((nx + 1.0f) * 0.5f, 0.0f, 1.0f) * static_cast<float>(kCandleRimPoints - 1u);
            const size_t ri = static_cast<size_t>(u);
            const float rimMod = 1.0f + candle_.rimNoise[ri] * 0.12f;
            const float d2 = (nx * nx + ny * ny) / (rimMod * rimMod);
            if (d2 >= 1.15f) continue;

            // 亚像素柔边混合，保证蜡池与内壁自然衔接不生硬
            const float edgeCov = clampf((1.05f - d2) / 0.32f, 0.0f, 1.0f);
            if (edgeCov <= 0.03f) continue;

            // (a) 底层深暖 + 液态象牙主体（中央略深暖，外缘偏暖象牙乳白）
            const float depthT = clampf(1.0f - d2, 0.0f, 1.0f);
            const float coolToSolid = 1.0f - clampf(candle_.waxTemperature * 1.15f, 0.0f, 1.0f);
            float pr = (168.0f + (1.0f - depthT) * 44.0f) * litAmt + 22.0f;
            float pg = (132.0f + (1.0f - depthT) * 52.0f) * litAmt + 18.0f;
            float pb = (86.0f  + (1.0f - depthT) * 62.0f) * litAmt + 14.0f;

            // 半凝固态向乳白收敛
            pr += coolToSolid * 24.0f;
            pg += coolToSolid * 26.0f;
            pb += coolToSolid * 30.0f;

            // (b) 火焰方向性暖橙反射（靠近火焰偏斜一侧与蜡池内缘微暖橙反光）
            const float flameSide = clampf(0.55f + (nx * (poolLightShiftX_ * 0.18f)) + (1.0f - fabsf(ny)) * 0.35f, 0.0f, 1.0f);
            const float refl = flameSide * depthT * liquidGloss * (0.88f + shimmer * 0.12f);
            pr += refl * 62.0f;
            pg += refl * 26.0f;
            pb -= refl * 12.0f;

            // (c) 液态表面方向性湿润高光（主弯月反光斑 + 次微亮斑，绝不泛白成金属）
            const float s1dx = (static_cast<float>(x) - spec1X) / (poolRx * 0.42f + 1.0f);
            const float s1dy = (static_cast<float>(y) - spec1Y) / (poolRy * 0.42f + 0.6f);
            const float s1   = clampf(1.0f - (s1dx * s1dx + s1dy * s1dy), 0.0f, 1.0f);

            const float s2dx = (static_cast<float>(x) - spec2X) / (poolRx * 0.26f + 0.8f);
            const float s2dy = (static_cast<float>(y) - spec2Y) / (poolRy * 0.34f + 0.5f);
            const float s2   = clampf(1.0f - (s2dx * s2dx + s2dy * s2dy), 0.0f, 1.0f);

            const float specPow = (s1 * s1 * 0.78f + s2 * s2 * 0.46f) * liquidGloss * (0.90f + shimmer * 0.10f);
            pr += specPow * 96.0f;
            pg += specPow * 84.0f;
            pb += specPow * 52.0f;

            const uint8_t r8 = static_cast<uint8_t>(clampf(pr, 24.0f, 255.0f));
            const uint8_t g8 = static_cast<uint8_t>(clampf(pg, 20.0f, 248.0f));
            const uint8_t b8 = static_cast<uint8_t>(clampf(pb, 14.0f, 218.0f));

            row[x] = alphaBlend565(row[x], r8, g8, b8, static_cast<uint8_t>(edgeCov * 255.0f), byteSwap);
        }
    }
}

void CandleScene::drawWaxDrips(M5Canvas& canvas, float surfaceLight, float flameGlow, bool byteSwap) const {
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t dstW = canvas.width();
    const int32_t dstH = canvas.height();
    if (frameBuf == nullptr || dstW <= 0 || dstH <= 0) {
        return;
    }

    const float cxF       = candle_.centerX;
    const float radF      = candle_.radius;
    const float litAmt    = clampf(surfaceLight * (0.25f + candle_.flameIntensity * 0.85f), 0.14f, 1.15f);
    const float lightDirX = clampf(poolLightShiftX_ * 0.12f + buoyX_ * 0.42f, -0.78f, 0.78f);

    for (size_t i = 0; i < kMaxWaxDrips; ++i) {
        const WaxDrip& d = drips_[i];
        if (!d.active || d.length < 0.8f || d.nodeCount < 2u) {
            continue;
        }

        const float localTopY    = sampleFrontTopY(d.sideNorm);
        const float liquidFactor = clampf(1.0f - d.solidProgress, 0.0f, 1.0f);
        const float glossAmt     = liquidFactor * clampf(0.32f + flameGlow * 0.75f, 0.0f, 1.1f) * candle_.flameIntensity;
        const float halfWF       = clampf(d.width * 0.58f, 0.85f, 1.95f);

        // 沿弯曲表面路径逐段亚像素融合绘制（同源蜡柱明暗与次表面暖光，彻底消除贴图割裂感）
        for (uint8_t n = 0u; n + 1u < d.nodeCount; ++n) {
            const float x0 = d.pathX[n];
            const float y0 = d.pathY[n];
            const float x1 = d.pathX[n + 1u];
            const float y1 = d.pathY[n + 1u];

            const int32_t iy0 = static_cast<int32_t>(floorf(y0));
            const int32_t iy1 = static_cast<int32_t>(ceilf(y1));
            if (iy1 < iy0) continue;
            const float spanY = (y1 > y0 + 0.1f) ? (y1 - y0) : 1.0f;

            for (int32_t y = iy0; y <= iy1; ++y) {
                if (y < 0 || y >= dstH) continue;
                const float fy = static_cast<float>(y);
                const float t  = clampf((fy - y0) / spanY, 0.0f, 1.0f);
                const float xc = x0 + (x1 - x0) * t;

                const float bodyNx = clampf((xc - cxF) / radF, -0.98f, 0.98f);
                const float colTopY = sampleFrontTopY(bodyNx);
                const float colBotY = candle_.baseY + sqrtf(clampf(1.0f - bodyNx * bodyNx, 0.0f, 1.0f)) * 2.8f;
                if (fy < colTopY - 0.8f || fy > colBotY) continue;

                // 顶部溢流舌口：从蜡缘翻卷而下时略微加宽并向上柔和渐隐融入熔化蜡池，绝不“凭空出现”
                const float fromLip = clampf(fy - colTopY, 0.0f, 6.0f);
                const float lipBridge = 1.0f - (fromLip / 6.0f);
                const float rowHalfW = halfWF + lipBridge * 0.65f;
                const float lipFade  = clampf((fy - (colTopY - 0.8f)) / 1.8f, 0.25f, 1.0f);

                // 同源圆柱光照 + 纵向衰减 + 上部次表面暖透光
                const float cylShade  = sqrtf(clampf(1.0f - bodyNx * bodyNx, 0.0f, 1.0f));
                const float dirLight  = clampf(bodyNx * lightDirX, -0.85f, 0.85f);
                const float lightCyl  = clampf(0.32f + cylShade * 0.64f + dirLight * 0.16f, 0.22f, 1.08f);
                const float dyTop     = clampf(fy - colTopY, 0.0f, 160.0f);
                const float distAtten = 1.0f - clampf(dyTop / 155.0f, 0.0f, 0.34f);
                const float effLight  = lightCyl * distAtten * litAmt;

                // 同材质暖象牙底色（液态略暖透亮，凝固态略偏乳白厚实）
                float baseR = (206.0f + d.solidProgress * 14.0f + liquidFactor * 10.0f) * effLight + 24.0f;
                float baseG = (192.0f + d.solidProgress * 16.0f + liquidFactor *  4.0f) * effLight + 20.0f;
                float baseB = (160.0f + d.solidProgress * 22.0f - liquidFactor *  8.0f) * effLight + 16.0f;
                if (dyTop < 38.0f) {
                    const float g = 1.0f - (dyTop / 38.0f);
                    const float warm = g * g * candle_.flameIntensity * (0.45f + 0.50f * cylShade);
                    baseR += warm * 68.0f;
                    baseG += warm * 34.0f;
                    baseB -= warm * 14.0f;
                }

                uint16_t* row = frameBuf + static_cast<uint32_t>(y) * static_cast<uint32_t>(dstW);
                const int32_t xMin = static_cast<int32_t>(floorf(xc - rowHalfW - 1.2f));
                const int32_t xMax = static_cast<int32_t>(ceilf(xc + rowHalfW + 1.8f));

                for (int32_t x = xMin; x <= xMax; ++x) {
                    if (x < 0 || x >= dstW) continue;
                    const float pNx = (static_cast<float>(x) - cxF) / radF;
                    if (fabsf(pNx) > 0.99f) continue;

                    const float dxOff = static_cast<float>(x) - xc;
                    const float absD  = fabsf(dxOff);

                    // (1) 背光侧极柔和隆起投影（贴合蜡壁体现厚实隆起感，不画硬黑边）
                    if (dxOff > rowHalfW * 0.45f && dxOff <= rowHalfW + 1.45f) {
                        const float shCov = clampf(1.0f - fabsf(dxOff - (rowHalfW + 0.55f)) / 1.0f, 0.0f, 1.0f) *
                                            0.30f * d.thickness * lipFade;
                        if (shCov > 0.03f) {
                            const uint8_t sr = static_cast<uint8_t>(clampf(baseR * 0.62f, 14.0f, 180.0f));
                            const uint8_t sg = static_cast<uint8_t>(clampf(baseG * 0.60f, 12.0f, 168.0f));
                            const uint8_t sb = static_cast<uint8_t>(clampf(baseB * 0.58f, 10.0f, 144.0f));
                            row[x] = alphaBlend565(row[x], sr, sg, sb, static_cast<uint8_t>(shCov * 255.0f), byteSwap);
                        }
                    }

                    // (2) 蜡痕主体隆起剖面（亚像素柔边融合 + 圆柱弧面立体增亮 + 液态湿润脊线高光）
                    if (absD < rowHalfW + 0.65f) {
                        const float edgeCov = clampf((rowHalfW + 0.55f - absD) / 1.05f, 0.0f, 1.0f) * lipFade;
                        if (edgeCov <= 0.04f) continue;

                        const float ridge = clampf(1.0f - (absD / (rowHalfW + 0.25f)), 0.0f, 1.0f);
                        const float bump  = ridge * ridge * (0.14f + 0.10f * d.thickness);
                        const float spec  = ridge * ridge * ridge * glossAmt;

                        const uint8_t rr = static_cast<uint8_t>(clampf(baseR * (0.94f + bump) + spec * 56.0f, 20.0f, 255.0f));
                        const uint8_t rg = static_cast<uint8_t>(clampf(baseG * (0.94f + bump) + spec * 46.0f, 18.0f, 248.0f));
                        const uint8_t rb = static_cast<uint8_t>(clampf(baseB * (0.94f + bump) + spec * 24.0f, 14.0f, 220.0f));

                        // 凝固态半透明融合感柔和，液态更通透湿润
                        const float bodyAlpha = edgeCov * (0.68f + d.solidProgress * 0.22f);
                        row[x] = alphaBlend565(row[x], rr, rg, rb, static_cast<uint8_t>(clampf(bodyAlpha, 0.0f, 0.94f) * 255.0f), byteSwap);
                    }
                }
            }
        }

        // 末端圆润水滴状蜡珠（亚像素柔边融合 + 下沿柔和微影 + 液态高光点，无硬边圆块）
        const float hxF    = d.headX;
        const float hyF    = d.headY;
        const float beadR  = clampf(halfWF * (1.10f + 0.20f * d.thickness), 1.25f, 2.45f);
        const float hNx    = clampf((hxF - cxF) / radF, -0.96f, 0.96f);
        const float hCyl   = sqrtf(clampf(1.0f - hNx * hNx, 0.0f, 1.0f));
        const float hDir   = clampf(hNx * lightDirX, -0.85f, 0.85f);
        const float hDyTop = clampf(hyF - localTopY, 0.0f, 160.0f);
        const float hEff   = clampf(0.32f + hCyl * 0.64f + hDir * 0.16f, 0.22f, 1.08f) *
                             (1.0f - clampf(hDyTop / 155.0f, 0.0f, 0.34f)) * litAmt;

        float hBaseR = (210.0f + d.solidProgress * 14.0f + liquidFactor * 12.0f) * hEff + 24.0f;
        float hBaseG = (196.0f + d.solidProgress * 16.0f + liquidFactor *  6.0f) * hEff + 20.0f;
        float hBaseB = (164.0f + d.solidProgress * 22.0f - liquidFactor *  6.0f) * hEff + 16.0f;
        if (hDyTop < 38.0f) {
            const float g = 1.0f - (hDyTop / 38.0f);
            const float warm = g * g * candle_.flameIntensity * (0.45f + 0.50f * hCyl);
            hBaseR += warm * 68.0f;
            hBaseG += warm * 34.0f;
            hBaseB -= warm * 14.0f;
        }

        const int32_t byMin = static_cast<int32_t>(floorf(hyF - beadR - 1.0f));
        const int32_t byMax = static_cast<int32_t>(ceilf(hyF + beadR + 1.5f));
        const int32_t bxMin = static_cast<int32_t>(floorf(hxF - beadR - 1.0f));
        const int32_t bxMax = static_cast<int32_t>(ceilf(hxF + beadR + 1.5f));

        for (int32_t y = byMin; y <= byMax; ++y) {
            if (y < 0 || y >= dstH) continue;
            uint16_t* row = frameBuf + static_cast<uint32_t>(y) * static_cast<uint32_t>(dstW);
            const float dy = static_cast<float>(y) - hyF;

            for (int32_t x = bxMin; x <= bxMax; ++x) {
                if (x < 0 || x >= dstW) continue;
                const float pNx = (static_cast<float>(x) - cxF) / radF;
                if (fabsf(pNx) > 0.99f) continue;

                const float dx = static_cast<float>(x) - hxF;
                // 轻微下垂微影
                const float shDist = sqrtf((dx - 0.55f) * (dx - 0.55f) + (dy - 0.75f) * (dy - 0.75f));
                if (shDist < beadR + 0.5f && (dx > 0.0f || dy > 0.2f)) {
                    const float shCov = clampf((beadR + 0.5f - shDist) / 1.1f, 0.0f, 1.0f) * 0.28f;
                    if (shCov > 0.03f) {
                        row[x] = alphaBlend565(row[x],
                                               static_cast<uint8_t>(clampf(hBaseR * 0.58f, 12.0f, 175.0f)),
                                               static_cast<uint8_t>(clampf(hBaseG * 0.56f, 10.0f, 162.0f)),
                                               static_cast<uint8_t>(clampf(hBaseB * 0.54f,  8.0f, 140.0f)),
                                               static_cast<uint8_t>(shCov * 255.0f), byteSwap);
                    }
                }

                // 蜡珠本体（略微纵向拉长呈真实重力水滴感）
                const float dNorm = sqrtf((dx * dx) / (beadR * beadR) + (dy * dy) / ((beadR * 1.18f) * (beadR * 1.18f)));
                if (dNorm < 1.25f) {
                    const float cov = clampf((1.18f - dNorm) / 0.42f, 0.0f, 1.0f);
                    if (cov <= 0.04f) continue;

                    const float dome = clampf(1.0f - dNorm * dNorm, 0.0f, 1.0f);
                    // 液态左上高光微斑
                    const float sx = (dx + beadR * 0.28f) / (beadR * 0.65f);
                    const float sy = (dy + beadR * 0.32f) / (beadR * 0.65f);
                    const float spec = clampf(1.0f - (sx * sx + sy * sy), 0.0f, 1.0f) * glossAmt;

                    const uint8_t br = static_cast<uint8_t>(clampf(hBaseR * (0.94f + dome * 0.16f) + spec * 68.0f, 20.0f, 255.0f));
                    const uint8_t bg = static_cast<uint8_t>(clampf(hBaseG * (0.94f + dome * 0.16f) + spec * 56.0f, 18.0f, 248.0f));
                    const uint8_t bb = static_cast<uint8_t>(clampf(hBaseB * (0.94f + dome * 0.16f) + spec * 30.0f, 14.0f, 224.0f));

                    const float alpha = cov * (0.76f + d.solidProgress * 0.18f);
                    row[x] = alphaBlend565(row[x], br, bg, bb, static_cast<uint8_t>(clampf(alpha, 0.0f, 0.95f) * 255.0f), byteSwap);
                }
            }
        }
    }
}

void CandleScene::drawWick(M5Canvas& canvas) const {
    float bx = 0.0f, by = 0.0f, tx = 0.0f, ty = 0.0f;
    computeWickTip(bx, by, tx, ty);

    // 4 段二次贝塞尔曲线绘制细小自然的弯曲棉芯（绝不画成粗黑棍）
    const float midX = bx + (tx - bx) * 0.35f;
    const float midY = by + (ty - by) * 0.58f;

    constexpr int kSteps = 5;
    float prevX = bx;
    float prevY = by;
    for (int s = 1; s <= kSteps; ++s) {
        const float u = static_cast<float>(s) / static_cast<float>(kSteps);
        const float inv = 1.0f - u;
        const float px = inv * inv * bx + 2.0f * inv * u * midX + u * u * tx;
        const float py = inv * inv * by + 2.0f * inv * u * midY + u * u * ty;

        // 根部为深棕棉纤维，顶端随 wickCharProgress 不可逆炭化变黑
        const float segChar = clampf(candle_.wickCharProgress * (0.35f + u * 0.85f), 0.0f, 1.0f);
        const uint16_t colWick = lerpRgb565(88u, 64u, 44u, 18u, 14u, 12u, segChar);
        canvas.drawLine(static_cast<int32_t>(prevX), static_cast<int32_t>(prevY),
                        static_cast<int32_t>(px), static_cast<int32_t>(py), colWick);
        prevX = px;
        prevY = py;
    }

    // 顶端炭化卷曲微结与熄灭/燃烧时的暗红余热
    if (candle_.wickCharProgress > 0.25f) {
        canvas.drawPixel(static_cast<int32_t>(tx) + (candle_.wickCurl >= 0.0f ? 1 : -1),
                         static_cast<int32_t>(ty),
                         rgb565(14u, 10u, 9u));
    }
    if (candle_.wickGlow > 0.10f) {
        const uint8_t gr = static_cast<uint8_t>(95.0f + candle_.wickGlow * 160.0f);
        const uint8_t gg = static_cast<uint8_t>(18.0f + candle_.wickGlow * candle_.wickGlow * 95.0f);
        canvas.drawPixel(static_cast<int32_t>(tx), static_cast<int32_t>(ty), rgb565(gr, gg, 6u));
    }
}

void CandleScene::drawFlameRootBlue(M5Canvas& canvas, bool byteSwap) const {
    if (candle_.flameIntensity < 0.20f) {
        return;
    }
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t w = canvas.width();
    const int32_t h = canvas.height();
    if (frameBuf == nullptr || w <= 0 || h <= 0) {
        return;
    }

    float bx = 0.0f, by = 0.0f, tx = 0.0f, ty = 0.0f;
    computeWickTip(bx, by, tx, ty);

    // 蜡烛火焰根部标志性的克制暗蓝/靛青富氧过渡环（不抢主火焰金黄暖感）
    const int32_t cx = static_cast<int32_t>(tx);
    const int32_t cy = static_cast<int32_t>(ty) + 1;
    const float amp  = clampf((candle_.flameIntensity - 0.18f) / 0.82f, 0.0f, 1.0f);

    for (int32_t dy = -3; dy <= 3; ++dy) {
        const int32_t py = cy + dy;
        if (py < 0 || py >= h) continue;
        uint16_t* row = frameBuf + static_cast<uint32_t>(py) * static_cast<uint32_t>(w);
        for (int32_t dx = -4; dx <= 4; ++dx) {
            const int32_t px = cx + dx;
            if (px < 0 || px >= w) continue;
            const float d2 = (static_cast<float>(dx * dx) / 18.0f) + (static_cast<float>(dy * dy) / 11.0f);
            if (d2 >= 1.0f) continue;
            const float fall = (1.0f - d2) * amp;
            const uint8_t r = static_cast<uint8_t>(fall * 16.0f);
            const uint8_t g = static_cast<uint8_t>(fall * 48.0f);
            const uint8_t b = static_cast<uint8_t>(fall * 138.0f);
            row[px] = addBlend565(row[px], r, g, b, byteSwap);
        }
    }
}

void CandleScene::render(SceneContext& ctx) {
    if (ctx.engine == nullptr || ctx.canvas == nullptr) {
        return;
    }

    M5Canvas& canvas = *ctx.canvas;
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const uint16_t dstW = static_cast<uint16_t>(canvas.width());
    const uint16_t dstH = static_cast<uint16_t>(canvas.height());
    if (frameBuf == nullptr || dstW == 0u || dstH == 0u) {
        return;
    }

    const bool byteSwapped = ctx.engine->palette().byteSwap();

    // P3 蜡烛原生像素艺术渲染（与 Normal Renderer 完全独立，共享同一份模拟状态）
    if (ctx.pixelMode && ctx.pixelTarget != nullptr) {
        constexpr uint8_t kPixelScale = (PIXEL_RENDER_SCALE == 3) ? 3u : 2u;
        CandlePixelRenderer::render(*ctx.pixelTarget,
                                    frameBuf,
                                    dstW,
                                    dstH,
                                    kPixelScale,
                                    byteSwapped,
                                    *ctx.engine,
                                    *this);
        return;
    }
    const float surfaceLight = (ctx.lighting != nullptr) ? ctx.lighting->state().surfaceLighting : 0.85f;
    const float flameGlow    = (ctx.lighting != nullptr) ? ctx.lighting->state().flameGlow       : 0.85f;

    // 1. 深黑背景与跟随火焰/重力的柔和背景暖光
    uint16_t glowStartY = dstH;
    if (ctx.lighting != nullptr && (candle_.flameIntensity > 0.02f || candle_.wickGlow > 0.04f)) {
        ctx.lighting->drawBackgroundGlow(frameBuf, dstW, dstH, byteSwapped, glowStartY);
    } else {
        canvas.fillSprite(TFT_BLACK);
    }

    // 2. 按真实 3D 前后遮挡顺序绘制：后缘杯口内壁 -> 液态反光蜡池 -> 前缘蜡柱主体 -> 表面蜡痕 -> 炭化卷曲棉芯
    drawCandleBackRim(canvas, surfaceLight, flameGlow, byteSwapped);
    drawWaxPool(canvas, surfaceLight, flameGlow, byteSwapped);
    drawCandleBody(canvas, surfaceLight, byteSwapped);
    drawWaxDrips(canvas, surfaceLight, flameGlow, byteSwapped);
    drawWick(canvas);

    // 2.5 点燃初期淡白烟（位于火焰主体之前绘制，绝不遮挡火焰核心）
    ignitionSmoke_.draw(canvas, byteSwapped);

    // 3. 火焰主体合成（位于棉芯之上，不覆盖深黑背景外区）
    if (candle_.state != CandleState::UNLIT && candle_.state != CandleState::SPENT) {
        ctx.engine->renderWithBackLayer(frameBuf, dstW, dstH, 0u);
        drawFlameRootBlue(canvas, byteSwapped);
    }

    // 4. 熄灭轻烟（复用 SmokeWispSystem，沿真实反重力方向飘散）
    smokeSystem_.draw(canvas, byteSwapped);
}

} // namespace scene
