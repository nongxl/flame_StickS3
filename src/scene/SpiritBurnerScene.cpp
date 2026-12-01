#include "SpiritBurnerScene.h"
#include "../config.h"
#include "../flame/FlameEngine.h"
#include "../flame/FlamePalette.h"
#include "../interaction/AmbientSoundAnalyzer.h"
#include "../atmosphere/FireBreathingController.h"
#include "../atmosphere/FireLightingSystem.h"
#include "../audio/SoundEffectPlayer.h"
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
    if (swapped) bg = flame::FlamePalette::swap16(bg);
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

// 在低分辨率 5px 宽棉芯上清晰呈现左右交替人字形编织结构（亮股脊 + 股间凹沟 + 中心咬合缝）
inline float evalBraidMod(float arcS, float crossDist, float contrast) {
    const float sideShift   = (crossDist >= 0.0f) ? 3.14159f : 0.0f;
    const float strandPhase = arcS * 1.05f - fabsf(crossDist) * 1.18f + sideShift;
    const float wave        = sinf(strandPhase);
    // 非对称锐化：棉股隆起圆润饱满，股间暗缝更利落清晰
    const float ridge = (wave >= 0.0f) ? (powf(wave, 0.78f) * 0.24f) : (-powf(-wave, 1.15f) * 0.30f);
    // 中心左右两股交错咬合的极细微中缝
    const float centerSeam = expf(-(crossDist * crossDist) * 4.5f) * 0.13f;
    return 1.0f + (ridge - centerSeam) * contrast;
}

// 实验室玻璃酒精灯核心几何基准（135x240 竖屏）
constexpr float   kBottleCx     = 67.5f;
constexpr int32_t kNeckTopY     = 138;
constexpr int32_t kShoulderY    = 148;
constexpr int32_t kInnerBotY    = 216;
constexpr int32_t kBottleBotY   = 223;

} // namespace

SpiritBurnerScene::SpiritBurnerScene()
    : baseFlameCfg_(flame::FlameConfig::makeCandle()),
      state_(SpiritState::CAPPED),
      stateElapsedMs_(0u),
      nextIgnSmokeMs_(0u),
      wick_{},
      firelight_{0.0f, 0.0f, 1.0f, 0.0f},
      alcoholLevel_(0.84f),
      liquidLevel_(0.84f),
      liquidSurfaceSlope_(0.0f),
      liquidSurfaceVelocity_(0.0f),
      meniscusDepth_(2.6f),
      meniscusCurvature_(2.6f),
      liquidHighlightIntensity_(0.85f),
      flameIntensity_(0.0f),
      flameSwayNorm_(0.0f),
      wickGlow_(0.0f),
      capProgress_(0.0f),
      capClinkPlayed_(false),
      timeScale_(1.0f),
      initialized_(false),
      fastDemo_(false),
      gravX_(0.0f),
      gravY_(1.0f),
      buoyX_(0.0f),
      buoyY_(-1.0f),
      prevBuoyX_(0.0f),
      tiltWindX_(0.0f) {
    // 酒精灯蓝焰：轻盈清透、收束流畅，适度提升活跃度与倾斜跟手性
    baseFlameCfg_.velocity.upwardSpeed   = 325;
    baseFlameCfg_.velocity.swayAmpX      = 38;
    baseFlameCfg_.velocity.lowFreqAmpX   = 72;
    baseFlameCfg_.velocity.lowFreqSpeed  = static_cast<uint16_t>((static_cast<uint32_t>(baseFlameCfg_.velocity.lowFreqSpeed) * 120u) / 100u);
    baseFlameCfg_.velocity.highFreqSpeed = static_cast<uint16_t>((static_cast<uint32_t>(baseFlameCfg_.velocity.highFreqSpeed) * 120u) / 100u);
    baseFlameCfg_.field.diffusion        = 40;
    baseFlameCfg_.field.coolingLinear    = 490;

    buildVolumeLut();
    liquidLevel_ = mapVolumeToLevel(alcoholLevel_);
    resetWickState();
}

void SpiritBurnerScene::enter(SceneContext& ctx) {
    if (ctx.engine != nullptr) {
        ctx.engine->init(FLAME_SIM_W_P, FLAME_SIM_H_P, baseFlameCfg_);
        ctx.engine->palette().loadSpiritBlue();
        ctx.engine->clear();
    }
    if (ctx.breathing != nullptr) {
        ctx.breathing->setProfile(atmosphere::BreathProfile::MATCHSTICK);
    }
    // 酒精灯无橙黄背景晕染（保持清爽冷暗实验室背景）
    if (ctx.lighting != nullptr) {
        ctx.lighting->setExternalScaleQ8(0u);
    }

    if (!initialized_) {
        alcoholLevel_             = 0.84f;
        liquidLevel_              = mapVolumeToLevel(alcoholLevel_);
        liquidSurfaceSlope_       = 0.0f;
        liquidSurfaceVelocity_    = 0.0f;
        meniscusDepth_            = 2.6f;
        meniscusCurvature_        = 2.6f;
        liquidHighlightIntensity_ = 0.85f;
        firelight_                = {0.0f, 0.0f, 1.0f, 0.0f};
        resetWickState();
        initialized_              = true;
        state_                    = SpiritState::CAPPED;
        stateElapsedMs_           = 0u;
        nextIgnSmokeMs_           = 0u;
        capProgress_              = 0.0f;
        capClinkPlayed_           = false;
        flameEstablish_.reset();
    } else {
        // D4 场景切换稳定性：保留酒精液位、棉芯炭化与开关状态，仅清零动态速度尖峰与过期烟粒，防止切回首帧跳动
        liquidSurfaceVelocity_ = 0.0f;
        wick_.ropeSwingVel     = 0.0f;
        wick_.ropeTailVel      = 0.0f;
        ignitionSmoke_.reset();
        afterSmoke_.reset();
    }
}

void SpiritBurnerScene::exit(SceneContext& ctx) {
    (void)ctx;
}

void SpiritBurnerScene::onOrientationChanged(SceneContext& ctx, uint16_t width, uint16_t height) {
    (void)width;
    (void)height;
    enter(ctx);
}

void SpiritBurnerScene::onBtnAClick(SceneContext& ctx) {
    // BtnA：合盖 -> 开盖 -> 点燃 -> 盖上盖子熄灭
    switch (state_) {
        case SpiritState::CAPPED:
            state_          = SpiritState::OPENING;
            stateElapsedMs_ = 0u;
            capProgress_    = 0.0f;
            if (ctx.sfx != nullptr) {
                ctx.sfx->play(audio::SoundEffect::CAP_CLINK, 0.78f);
            }
            break;

        case SpiritState::UNCAP_IDLE:
            if (alcoholLevel_ <= 0.02f) {
                alcoholLevel_ = 0.84f;
                liquidLevel_  = mapVolumeToLevel(alcoholLevel_);
            }
            state_          = SpiritState::IGNITION;
            stateElapsedMs_ = 0u;
            nextIgnSmokeMs_ = 0u;
            ignitionSmoke_.reset();
            flameEstablish_.begin(850u, 850u);
            if (ctx.engine != nullptr) {
                ctx.engine->clear();
            }
            if (ctx.sfx != nullptr) {
                ctx.sfx->play(audio::SoundEffect::SPIRIT_IGNITE, 0.92f);
            }
            break;

        case SpiritState::IGNITION:
        case SpiritState::BURNING:
            state_          = SpiritState::CAPPING_EXTINGUISH;
            stateElapsedMs_ = 0u;
            capProgress_    = 1.0f;
            capClinkPlayed_ = false;
            break;

        case SpiritState::OPENING:
        case SpiritState::CAPPING_EXTINGUISH:
        case SpiritState::EXTINGUISHING:
            // 过渡动画期间防连按错乱
            break;
    }
}

void SpiritBurnerScene::onBtnBHold(SceneContext& ctx) {
    (void)ctx;
    fastDemo_  = !fastDemo_;
    timeScale_ = fastDemo_ ? 15.0f : 1.0f;
}

void SpiritBurnerScene::update(SceneContext& ctx, uint32_t dtMs) {
    if (dtMs > 100u) dtMs = 100u;
    const float realDt = static_cast<float>(dtMs) / 1000.0f;
    const float lifeDt = realDt * timeScale_;

    const float rx = ctx.imuReady ? ctx.gravityX : 0.0f;
    const float ry = ctx.imuReady ? ctx.gravityY : 1.0f;
    const float a  = realDt / (0.022f + realDt);
    gravX_ += (rx - gravX_) * a;
    gravY_ += (ry - gravY_) * a;
    const float gLen = sqrtf(gravX_ * gravX_ + gravY_ * gravY_);
    if (gLen > 0.22f) {
        buoyX_ = -gravX_ / gLen;
        buoyY_ = -gravY_ / gLen;
    } else {
        buoyX_ = 0.0f;
        buoyY_ = -0.80f;
    }
    const float dBuoyX = clampf((buoyX_ - prevBuoyX_) / (realDt > 0.005f ? realDt : 0.033f), -5.0f, 5.0f);
    prevBuoyX_ = buoyX_;
    tiltWindX_ = clampf(dBuoyX * 14.0f, -72.0f, 72.0f);

    const float soundAct = (ctx.sound != nullptr) ? ctx.sound->activity() : 0.0f;
    // D4 长时间运行防护：安全累加防溢出
    if (stateElapsedMs_ < 3600000u) {
        stateElapsedMs_ += dtMs;
    }
    flameEstablish_.update(dtMs);

    switch (state_) {
        case SpiritState::CAPPED:
            capProgress_    = 0.0f;
            flameIntensity_ = 0.0f;
            wickGlow_       = clampf(wickGlow_ - realDt * 0.65f, 0.0f, 1.0f);
            break;

        case SpiritState::OPENING: {
            const float t = clampf(static_cast<float>(stateElapsedMs_) / 380.0f, 0.0f, 1.0f);
            capProgress_    = 1.0f - (1.0f - t) * (1.0f - t);
            flameIntensity_ = 0.0f;
            wickGlow_       = clampf(wickGlow_ - realDt * 0.45f, 0.0f, 1.0f);
            if (stateElapsedMs_ >= 380u) {
                capProgress_    = 1.0f;
                state_          = SpiritState::UNCAP_IDLE;
                stateElapsedMs_ = 0u;
            }
            break;
        }

        case SpiritState::UNCAP_IDLE:
            capProgress_    = 1.0f;
            flameIntensity_ = 0.0f;
            wickGlow_       = clampf(wickGlow_ - realDt * 0.45f, 0.0f, 1.0f);
            break;

        case SpiritState::IGNITION: {
            capProgress_    = 1.0f;
            const float t = clampf(static_cast<float>(stateElapsedMs_) / 850.0f, 0.0f, 1.0f);
            flameIntensity_ = clampf(0.15f + t * 0.85f, 0.0f, 1.0f);
            // 点燃瞬间极少量初始白烟，稳定燃烧后彻底停止
            if (t < 0.55f && dtMs >= nextIgnSmokeMs_) {
                ignitionSmoke_.emit(67.5f, 118.0f, atmosphere::IgnitionSmokePreset::CANDLE, buoyX_, buoyY_, 0.65f * (1.0f - t));
                nextIgnSmokeMs_ = 160u;
            } else if (nextIgnSmokeMs_ > dtMs) {
                nextIgnSmokeMs_ -= dtMs;
            }
            if (stateElapsedMs_ >= 850u) {
                state_          = SpiritState::BURNING;
                stateElapsedMs_ = 0u;
            }
            break;
        }

        case SpiritState::BURNING: {
            capProgress_  = 1.0f;
            alcoholLevel_ = clampf(alcoholLevel_ - (0.0018f * lifeDt), 0.0f, 1.0f);
            const float lvlCap = (alcoholLevel_ < 0.18f) ? clampf(alcoholLevel_ / 0.18f, 0.12f, 1.0f) : 1.0f;
            const float target = clampf((0.94f + soundAct * 0.10f) * lvlCap, 0.10f, 1.10f);
            flameIntensity_ += (target - flameIntensity_) * (realDt / (0.45f + realDt));
            wickGlow_ = 0.25f;

            if (alcoholLevel_ <= 0.02f) {
                state_          = SpiritState::EXTINGUISHING;
                stateElapsedMs_ = 0u;
            }
            break;
        }

        case SpiritState::CAPPING_EXTINGUISH: {
            const float t   = clampf(static_cast<float>(stateElapsedMs_) / 480.0f, 0.0f, 1.0f);
            const float smooth = t * t * (3.0f - 2.0f * t);
            capProgress_    = 1.0f - smooth;
            const float suffocate = clampf(1.0f - t / 0.68f, 0.0f, 1.0f);
            flameIntensity_ = suffocate * suffocate * 0.80f;
            wickGlow_       = suffocate * 0.45f;

            if (!capClinkPlayed_ && t >= 0.72f) {
                capClinkPlayed_ = true;
                if (ctx.sfx != nullptr) {
                    ctx.sfx->play(audio::SoundEffect::CAP_CLINK, 0.85f);
                }
            }
            if (stateElapsedMs_ >= 480u) {
                capProgress_    = 0.0f;
                state_          = SpiritState::CAPPED;
                stateElapsedMs_ = 0u;
                flameIntensity_ = 0.0f;
                if (ctx.engine != nullptr) {
                    ctx.engine->clear();
                }
            }
            break;
        }

        case SpiritState::EXTINGUISHING: {
            capProgress_    = 1.0f;
            const float t   = clampf(static_cast<float>(stateElapsedMs_) / 1100.0f, 0.0f, 1.0f);
            const float rem = 1.0f - t;
            flameIntensity_ = rem * rem * 0.72f;
            wickGlow_       = rem * 0.55f;
            if (stateElapsedMs_ > 350u && stateElapsedMs_ < 900u && (stateElapsedMs_ % 240u) < dtMs) {
                afterSmoke_.spawnWisp(67.5f, 118.0f, 0, 44u);
            }
            if (stateElapsedMs_ >= 1100u) {
                state_          = SpiritState::UNCAP_IDLE;
                stateElapsedMs_ = 0u;
                flameIntensity_ = 0.0f;
            }
            break;
        }
    }

    // B2 + B3：更新截面积体积->液位映射、弯月面参数与二阶阻尼倾斜惯性（Renderer 仅读取状态）
    updateLiquidDynamics(realDt);
    const float swayHint   = (ctx.breathing != nullptr) ? ctx.breathing->params().tipSwayNorm      : 0.0f;
    const float brightHint = (ctx.breathing != nullptr) ? ctx.breathing->params().brightnessFactor : 1.0f;
    flameSwayNorm_ = swayHint;
    // C2 + C3：更新棉芯多区段浸润、干燥、不可逆炭化与慢速惯性顶端卷曲
    updateWickState(realDt, lifeDt, swayHint);
    // D1：每帧计算一次平滑共享火焰光照参数，供玻璃/液体/棉芯/金属座统一读取
    updateFirelightState(realDt, brightHint, swayHint);

    ignitionSmoke_.update(dtMs, buoyX_, buoyY_, soundAct * 0.2f);
    afterSmoke_.update(dtMs, 0, buoyX_, buoyY_);

    if (ctx.engine != nullptr) {
        atmosphere::FireBreathParams bp{};
        if (ctx.breathing != nullptr) {
            ctx.breathing->update(dtMs, interaction::FireMode::GENTLE, soundAct * 0.45f);
            bp = ctx.breathing->params();
        } else {
            bp.flameEnergy = bp.brightnessFactor = bp.heightFactor = bp.heatFactor = bp.glowFactor = 1.0f;
        }

        const auto& ep = flameEstablish_.params();
        const bool est = flameEstablish_.isEstablishing();
        const float eH = est ? ep.flameHeight    : 1.0f;
        const float eW = est ? ep.flameWidth     : 1.0f;
        const float eI = est ? ep.flameIntensity : 1.0f;

        flame::FlameConfig cfg = baseFlameCfg_;
        cfg.velocity.buoyancyDirXQ8 = static_cast<int16_t>(buoyX_ * 256.0f);
        cfg.velocity.buoyancyDirYQ8 = static_cast<int16_t>(buoyY_ * 256.0f);
        cfg.velocity.windX          = static_cast<int16_t>(bp.tipSwayNorm * 34.0f + tiltWindX_);
        cfg.velocity.upwardSpeed    = static_cast<int16_t>(static_cast<float>(baseFlameCfg_.velocity.upwardSpeed) * clampf(0.62f + flameIntensity_ * 0.40f, 0.35f, 1.20f) * eH);
        if (state_ == SpiritState::EXTINGUISHING || state_ == SpiritState::CAPPING_EXTINGUISH) {
            cfg.field.coolingLinear = static_cast<uint16_t>(baseFlameCfg_.field.coolingLinear + 420u);
        }
        ctx.engine->setConfig(cfg);

        if (flameIntensity_ > 0.05f) {
            flame::HeatSource src{};
            src.centerX   = static_cast<int16_t>((67.5f / 3.0f) * static_cast<float>(flame::FP_ONE));
            src.centerY   = static_cast<int16_t>((118.0f / 3.0f) * static_cast<float>(flame::FP_ONE));
            src.radiusX   = static_cast<int16_t>((3.2f * (0.58f + flameIntensity_ * 0.42f) * eW) * static_cast<float>(flame::FP_ONE));
            src.radiusY   = static_cast<int16_t>((3.9f * (0.52f + flameIntensity_ * 0.48f) * eH) * static_cast<float>(flame::FP_ONE));
            uint32_t inten = static_cast<uint32_t>(62000.0f * flameIntensity_ * eI * bp.brightnessFactor);
            src.intensity = static_cast<uint16_t>((inten > flame::TEMP_MAX) ? flame::TEMP_MAX : inten);
            src.flicker   = 50u;
            src.noiseSeed = 1103u;
            ctx.engine->injectHeat(src);
        }
        if (state_ != SpiritState::CAPPED && state_ != SpiritState::UNCAP_IDLE && state_ != SpiritState::OPENING) {
            ctx.engine->step(dtMs);
        }
    }
}

float SpiritBurnerScene::sampleOuterHalfW(float y) const {
    if (y < static_cast<float>(kNeckTopY) || y > static_cast<float>(kBottleBotY)) {
        return 0.0f;
    }
    // 1. 瓶口与玻璃瓶颈区 [138..148]：顶部微外翻玻璃唇缘 + 略收束瓶颈
    if (y < static_cast<float>(kShoulderY)) {
        const float nt = (y - static_cast<float>(kNeckTopY)) / static_cast<float>(kShoulderY - kNeckTopY);
        const float lipFlare = (nt < 0.35f) ? ((1.0f - nt / 0.35f) * 1.6f) : 0.0f;
        const float neckBlend = nt * nt * 2.2f;
        return 12.6f + lipFlare + neckBlend;
    }

    // 2. 经典实验室广底钟形瓶身 [148..223]：平滑圆肩 -> 饱满广腹 -> 圆润收底
    const float u = clampf((y - static_cast<float>(kShoulderY)) / static_cast<float>(kBottleBotY - kShoulderY), 0.0f, 1.0f);
    // 平滑 S 形外扩（瓶肩柔和弯曲，约 u=0.78 处最宽 ~39.5px）
    const float s = u * u * (3.0f - 2.0f * u);
    const float shoulder = powf(clampf(u, 0.0f, 1.0f), 0.62f);
    float hw = 14.8f + (shoulder * 0.68f + s * 0.32f) * 25.0f;

    // 底部圆角收弧 [u > 0.84]
    if (u > 0.84f) {
        const float bu = (u - 0.84f) / 0.16f; // 0..1
        hw -= bu * bu * 6.8f;
    }
    return hw;
}

float SpiritBurnerScene::sampleInnerHalfW(float y) const {
    if (y < static_cast<float>(kNeckTopY + 1) || y > static_cast<float>(kInnerBotY)) {
        return 0.0f;
    }
    const float outer = sampleOuterHalfW(y);
    // 玻璃壁厚：瓶颈 ~2.4px，瓶身侧壁 ~3.0px，靠近底部转角自然加厚至 ~4.6px
    float thick = 2.5f;
    if (y >= static_cast<float>(kShoulderY)) {
        const float u = clampf((y - static_cast<float>(kShoulderY)) / static_cast<float>(kInnerBotY - kShoulderY), 0.0f, 1.0f);
        thick = 2.8f + u * 0.8f;
        if (u > 0.82f) {
            const float bu = (u - 0.82f) / 0.18f;
            thick += bu * bu * 3.8f;
        }
    }
    const float inner = outer - thick;
    return (inner > 1.5f) ? inner : 0.0f;
}

void SpiritBurnerScene::buildVolumeLut() {
    // 沿旋转体容器内腔从底到顶按横截面积 (r^2) 累积积分，生成固定 32 点体积查找表（零动态分配）
    const float botY = static_cast<float>(kInnerBotY - 1);
    const float topY = static_cast<float>(kShoulderY + 6);
    volumeLut_[0] = 0.0f;
    float accum = 0.0f;

    for (size_t i = 1u; i < kVolumeLutSize; ++i) {
        const float h0 = static_cast<float>(i - 1u) / static_cast<float>(kVolumeLutSize - 1u);
        const float h1 = static_cast<float>(i)      / static_cast<float>(kVolumeLutSize - 1u);
        const float yMid = botY - (botY - topY) * ((h0 + h1) * 0.5f);
        const float r = sampleInnerHalfW(yMid);
        accum += r * r * (h1 - h0);
        volumeLut_[i] = accum;
    }

    if (accum > 1e-4f) {
        for (size_t i = 0u; i < kVolumeLutSize; ++i) {
            volumeLut_[i] /= accum;
        }
    } else {
        for (size_t i = 0u; i < kVolumeLutSize; ++i) {
            volumeLut_[i] = static_cast<float>(i) / static_cast<float>(kVolumeLutSize - 1u);
        }
    }
    volumeLut_[kVolumeLutSize - 1u] = 1.0f;
}

float SpiritBurnerScene::mapVolumeToLevel(float volumeNorm) const {
    const float v = clampf(volumeNorm, 0.0f, 1.0f);
    if (v <= 0.0f) return 0.0f;
    if (v >= 1.0f) return 1.0f;

    // 在单调递增的截面积累计体积表中线性插值反查真实液位高度
    for (size_t i = 1u; i < kVolumeLutSize; ++i) {
        if (v <= volumeLut_[i]) {
            const float v0 = volumeLut_[i - 1u];
            const float v1 = volumeLut_[i];
            const float t  = (v1 > v0 + 1e-6f) ? ((v - v0) / (v1 - v0)) : 0.0f;
            const float h0 = static_cast<float>(i - 1u) / static_cast<float>(kVolumeLutSize - 1u);
            const float h1 = static_cast<float>(i)      / static_cast<float>(kVolumeLutSize - 1u);
            return clampf(h0 + (h1 - h0) * t, 0.0f, 1.0f);
        }
    }
    return 1.0f;
}

void SpiritBurnerScene::updateLiquidDynamics(float realDtSec) {
    const float dt = clampf(realDtSec, 0.0f, 0.05f);

    // 1. B2：由剩余酒精燃料体积比例非线性映射为真实液位高度（广腹慢降、窄肩/底角相对略快）
    liquidLevel_ = mapVolumeToLevel(alcoholLevel_);

    const float maxLiqY  = static_cast<float>(kInnerBotY - 1);
    const float minLiqY  = static_cast<float>(kShoulderY + 6);
    const float surfY    = clampf(maxLiqY - (maxLiqY - minLiqY) * liquidLevel_, minLiqY, maxLiqY);
    const float surfHalfW = clampf(sampleInnerHalfW(surfY), 6.0f, 38.0f);

    // 弯月面深度随液面处容器宽度平滑变化，避免液位下降时跳变
    meniscusDepth_            = clampf(surfHalfW * 0.082f, 1.3f, 3.0f);
    meniscusCurvature_        = 2.6f;
    liquidHighlightIntensity_ = clampf(0.62f + flameIntensity_ * 0.38f, 0.55f, 1.05f);

    // 2. B3/D2 调优：基于共享重力投影计算更灵活的目标液面斜率（酒精低黏度轻快响应，平放安全退化归零）
    const float gPlanar = sqrtf(gravX_ * gravX_ + gravY_ * gravY_);
    float targetSlope = 0.0f;
    if (gPlanar > 0.20f) {
        const float confidence = clampf((gPlanar - 0.20f) / 0.30f, 0.0f, 1.0f);
        // 保持已验证的真实水平方向：gravX_ > 0 时 slope > 0，使液面与真实重力垂直
        const float denom = (fabsf(gravY_) > 0.48f) ? fabsf(gravY_) : 0.48f;
        const float rawSlope = (gravX_ / denom) * 0.48f * confidence;

        // 按液位上下余量动态收紧最大斜率，确保极端姿态下液面两端始终完全在容器内腔内
        const float topMargin = clampf(surfY - static_cast<float>(kShoulderY + 3), 2.0f, 42.0f);
        const float botMargin = clampf(static_cast<float>(kInnerBotY - 1) - surfY, 2.0f, 42.0f);
        const float minMargin = (topMargin < botMargin) ? topMargin : botMargin;
        const float geomLimit = clampf(minMargin / (surfHalfW + 1.5f), 0.12f, 0.56f);
        const float maxSafeSlope = (geomLimit < 0.56f) ? geomLimit : 0.56f;

        targetSlope = clampf(rawSlope, -maxSafeSlope, maxSafeSlope);
    }

    // 3. 轻盈二阶阻尼弹簧模型（低黏度酒精：响应灵活迅速、快速转动有一两下轻柔晃动后平稳收敛不持续振荡）
    constexpr float kOmega = 10.5f;
    constexpr float kZeta  = 0.56f;
    const float accel = (targetSlope - liquidSurfaceSlope_) * (kOmega * kOmega)
                      - liquidSurfaceVelocity_ * (2.0f * kZeta * kOmega);

    liquidSurfaceVelocity_ = clampf(liquidSurfaceVelocity_ + accel * dt, -5.2f, 5.2f);
    liquidSurfaceSlope_    = clampf(liquidSurfaceSlope_ + liquidSurfaceVelocity_ * dt, -0.58f, 0.58f);
}

float SpiritBurnerScene::sampleLiquidSurfaceY(float x) const {
    if (liquidLevel_ <= 0.01f) {
        return static_cast<float>(kInnerBotY + 4);
    }
    const float maxLiqY    = static_cast<float>(kInnerBotY - 1);
    const float minLiqY    = static_cast<float>(kShoulderY + 6);
    const float liqTopBase = clampf(maxLiqY - (maxLiqY - minLiqY) * liquidLevel_, minLiqY, maxLiqY);
    const float dx         = x - kBottleCx;
    const float slope      = clampf(liquidSurfaceSlope_, -0.58f, 0.58f);
    const float baseY      = liqTopBase - dx * slope;
    const float clampedY   = clampf(baseY, static_cast<float>(kShoulderY + 1), static_cast<float>(kInnerBotY));
    const float surfHalfW  = clampf(sampleInnerHalfW(clampedY), 4.0f, 38.0f);
    const float surfNx     = clampf(dx / surfHalfW, -1.0f, 1.0f);
    const float wallClimb  = powf(fabsf(surfNx), clampf(meniscusCurvature_, 2.0f, 3.4f)) * clampf(meniscusDepth_, 1.2f, 3.2f);
    return clampf(baseY - wallClimb, static_cast<float>(kShoulderY + 1), static_cast<float>(kInnerBotY));
}

void SpiritBurnerScene::sampleRopePoint(float u, float& outX, float& outY) const {
    const float t = clampf(u, 0.0f, 1.0f);
    const float ropeTopY = static_cast<float>(kNeckTopY + 3);
    const float ropeBotY = static_cast<float>(kInnerBotY - 3.0f);
    const float baseDir  = ((wick_.fiberSeed & 2u) != 0u) ? 1.0f : -1.0f;

    // 上中段 [0..0.68]：在瓶口固定，随重力强阻尼沉重下垂摆动
    // 下半段 [0.68..1.0]：湿重下坠贴近瓶底并自然卷曲弯卧（J 形/柔和 S 卷尾）
    const float droop = (t <= 0.68f)
                            ? (t / 0.68f)
                            : 1.0f;
    float y = ropeTopY + (ropeBotY - ropeTopY) * powf(droop, 0.92f);

    // 垂链摆动（二次递增，根部固定，越往下摆幅越沉重明显）
    const float midSwingX = wick_.ropeSwing * (t * t) * 14.5f;
    // 自然固有微弯（让静止时也不死板僵直）
    const float naturalBow = sinf(t * 3.14159f) * baseDir * 2.4f;

    float x = kBottleCx + midSwingX + naturalBow;

    if (t > 0.68f) {
        const float ct = (t - 0.68f) / 0.32f; // 0..1 卷尾进度
        // 卷曲方向在重力倾斜较明显时顺势倒向重力低侧，静止时保持自然固有盘曲方向
        const float curlDir = clampf(wick_.ropeTailSwing * 1.45f + baseDir * 0.52f, -1.15f, 1.15f);
        // 有重量的下坠卷卧：先顺势向一侧贴底延展 ~13px，末端略微柔弯回勾
        const float curlExtendX = curlDir * (sinf(ct * 1.65f) * 11.5f + ct * ct * 3.5f);
        const float curlSagY    = sinf(ct * 3.14159f) * 1.8f - ct * ct * 3.2f;
        x += curlExtendX;
        y += curlSagY;
    }

    // 严格约束在玻璃内壁与内底微弧以内（绝不穿透玻璃壁）
    y = clampf(y, ropeTopY, static_cast<float>(kInnerBotY - 2.2f));
    const float maxInHW = clampf(sampleInnerHalfW(y) - 3.2f, 2.0f, 34.0f);
    x = clampf(x, kBottleCx - maxInHW, kBottleCx + maxInHW);

    // 贴底时跟随内底微弧自然承托
    const float nx = clampf((x - kBottleCx) / (maxInHW + 3.0f), -1.0f, 1.0f);
    const float floorY = static_cast<float>(kInnerBotY - 1.6f) + (1.0f - nx * nx) * 0.9f;
    if (y > floorY) y = floorY;

    outX = x;
    outY = y;
}

void SpiritBurnerScene::resetWickState() {
    memset(&wick_, 0, sizeof(wick_));
    wick_.wetness       = 0.72f;
    wick_.dryProgress   = 0.15f;
    wick_.charProgress  = 0.08f; // 初始实验室新棉芯极浅微烘痕
    wick_.curlAmount    = 0.06f;
    wick_.wickExposure  = 9.5f;
    wick_.fiberSeed     = 0x5A17C0DEu;
    wick_.charSeed      = 0xC4A29173u;
    wick_.ropeSwing     = 0.0f;
    wick_.ropeSwingVel  = 0.0f;
    wick_.ropeTailSwing = 0.0f;
    wick_.ropeTailVel   = 0.0f;

    for (size_t i = 0u; i < kWickRopeSegs; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kWickRopeSegs - 1u);
        float sx = 0.0f, sy = 0.0f;
        sampleRopePoint(u, sx, sy);
        const float liqY = sampleLiquidSurfaceY(sx);
        const bool submerged = (sy >= liqY);
        wick_.segWetness[i] = submerged ? 1.0f : clampf(1.0f - (liqY - sy) / 9.0f, 0.22f, 0.92f);
        wick_.segDry[i]     = submerged ? 0.0f : clampf((liqY - sy) / 14.0f, 0.0f, 0.65f);
    }
}

void SpiritBurnerScene::updateWickState(float realDtSec, float lifeDtSec, float swayNorm) {
    const float dt = clampf(realDtSec, 0.0f, 0.05f);
    const float ldt = clampf(lifeDtSec, 0.0f, 1.5f);

    // 0. 瓶内沉重棉绳的强阻尼重力摆动（中段 + 更重更滞后的下坠卷尾，水下强黏滞阻尼无轻飘抖动）
    const float gPlanar = sqrtf(gravX_ * gravX_ + gravY_ * gravY_);
    const float gConf   = (gPlanar > 0.22f) ? clampf((gPlanar - 0.22f) / 0.35f, 0.0f, 1.0f) : 0.0f;
    const float targetMid  = clampf(gravX_ * 0.95f * gConf, -0.95f, 0.95f);
    const float targetTail = clampf(gravX_ * 1.15f * gConf, -1.0f, 1.0f);

    // 浸在酒精液体中阻尼更强（过阻尼/临界阻尼，沉稳柔顺有重量感）
    const float fluidDamp = 1.0f + liquidLevel_ * 0.28f;
    constexpr float kMidOmega  = 2.9f;
    const float     midZeta    = 1.02f * fluidDamp;
    const float     midAcc     = (targetMid - wick_.ropeSwing) * (kMidOmega * kMidOmega)
                               - wick_.ropeSwingVel * (2.0f * midZeta * kMidOmega);
    wick_.ropeSwingVel = clampf(wick_.ropeSwingVel + midAcc * dt, -2.5f, 2.5f);
    wick_.ropeSwing    = clampf(wick_.ropeSwing + wick_.ropeSwingVel * dt, -1.0f, 1.0f);

    constexpr float kTailOmega = 1.95f;
    const float     tailZeta   = 1.15f * fluidDamp;
    const float     tailTarget = targetTail * 0.65f + wick_.ropeSwing * 0.35f;
    const float     tailAcc    = (tailTarget - wick_.ropeTailSwing) * (kTailOmega * kTailOmega)
                               - wick_.ropeTailVel * (2.0f * tailZeta * kTailOmega);
    wick_.ropeTailVel   = clampf(wick_.ropeTailVel + tailAcc * dt, -2.0f, 2.0f);
    wick_.ropeTailSwing = clampf(wick_.ropeTailSwing + wick_.ropeTailVel * dt, -1.0f, 1.0f);

    // 1. 瓶内棉绳 20 段浸润/干燥状态：实时跟随动态摆动曲线与 Polish B 倾斜液面
    for (size_t i = 0u; i < kWickRopeSegs; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kWickRopeSegs - 1u);
        float sx = 0.0f, sy = 0.0f;
        sampleRopePoint(u, sx, sy);
        const float liqY = sampleLiquidSurfaceY(sx);

        if (sy >= liqY) {
            wick_.segWetness[i] += (1.0f - wick_.segWetness[i]) * (dt / (0.32f + dt));
            wick_.segDry[i]     += (0.0f - wick_.segDry[i])     * (dt / (0.28f + dt));
        } else {
            const float abovePx = liqY - sy;
            const float targetWet = clampf(0.82f * expf(-abovePx * 0.22f) + 0.14f, 0.14f, 0.92f);
            const float targetDry = clampf((abovePx - 1.5f) / 10.0f, 0.0f, 0.90f);
            wick_.segWetness[i] += (targetWet - wick_.segWetness[i]) * (dt / (2.0f + dt));
            wick_.segDry[i]     += (targetDry - wick_.segDry[i])     * (dt / (3.8f + dt));
        }
    }

    // 2. 露出灯芯座上方的棉芯：浸润、干燥、不可逆炭化与慢速惯性顶端卷曲
    const float targetTopWet = (alcoholLevel_ > 0.05f) ? clampf(0.42f + liquidLevel_ * 0.40f, 0.35f, 0.85f) : 0.08f;
    wick_.wetness += (targetTopWet - wick_.wetness) * (dt / (2.5f + dt));

    const float targetTopDry = clampf(0.35f + (1.0f - wick_.wetness) * 0.65f, 0.20f, 1.0f);
    wick_.dryProgress += (targetTopDry - wick_.dryProgress) * (dt / (4.2f + dt));

    // 炭化严格单调递增且不可逆（仅在点燃/燃烧中缓慢增长，熄灭保留，重启延续）
    if (state_ == SpiritState::IGNITION || state_ == SpiritState::BURNING) {
        const float charRate = (state_ == SpiritState::BURNING ? 0.014f : 0.008f) * clampf(flameIntensity_, 0.2f, 1.1f);
        wick_.charProgress = clampf(wick_.charProgress + charRate * ldt, wick_.charProgress, 1.0f);

        // 顶端卷曲：以炭化程度为基础趋势，叠加火焰摆动与重力倾斜的极慢惯性影响（绝不抖动）
        const float baseDir = ((wick_.charSeed & 1u) != 0u) ? 1.0f : -1.0f;
        const float targetCurl = clampf(
            baseDir * (0.10f + wick_.charProgress * 0.56f) + buoyX_ * 0.22f + swayNorm * 0.08f,
            -0.88f, 0.88f
        );
        wick_.curlAmount += (targetCurl - wick_.curlAmount) * (dt / (3.6f + dt));
    }
}

void SpiritBurnerScene::updateFirelightState(float realDtSec, float brightnessFactor, float swayNorm) {
    const float dt = clampf(realDtSec, 0.0f, 0.08f);
    const bool lit = (state_ == SpiritState::IGNITION || state_ == SpiritState::BURNING || state_ == SpiritState::EXTINGUISHING);

    // 1. 综合火焰照明强度（平滑滤波，防止玻璃与液体随每帧微波动闪烁）
    const float targetInt = lit ? clampf(flameIntensity_ * clampf(brightnessFactor, 0.78f, 1.15f), 0.0f, 1.12f) : 0.0f;
    firelight_.intensity += (targetInt - firelight_.intensity) * (dt / (0.14f + dt));

    // 2. 火焰根部局部微暖系数（火焰弱时同步减弱，熄灭后平滑归零）
    const float targetWarm = lit ? clampf((flameIntensity_ - 0.12f) / 0.88f, 0.0f, 1.0f) : 0.0f;
    firelight_.warmth += (targetWarm - firelight_.warmth) * (dt / (0.22f + dt));

    // 3. 低频克制微闪烁（幅度严格收束在 [0.93..1.07]，绝不让整瓶闪烁）
    const float targetFlicker = clampf(0.95f + (brightnessFactor - 0.85f) * 0.35f, 0.93f, 1.07f);
    firelight_.flicker += (targetFlicker - firelight_.flicker) * (dt / (0.18f + dt));

    // 4. 平滑火焰光照方向（融合低通后的浮力方向与轻微摆动，不直接叠加 IMU 噪声）
    const float targetDir = clampf(buoyX_ * 0.55f + swayNorm * 0.22f, -0.75f, 0.75f);
    firelight_.dirX += (targetDir - firelight_.dirX) * (dt / (0.26f + dt));
}

void SpiritBurnerScene::drawGlassInteriorTint(M5Canvas& canvas, bool byteSwap) const {
    const float lit = firelight_.intensity;
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t dstW = canvas.width();
    const int32_t dstH = canvas.height();
    if (frameBuf == nullptr || dstW <= 0 || dstH <= 0) return;

    // 透明内腔：绝不填充为不透明灰色块，仅叠加极轻薄的冷蓝灰菲涅尔玻璃透光（中央近乎透明，贴近侧壁略显质感）
    for (int32_t y = kNeckTopY + 2; y <= kInnerBotY; ++y) {
        if (y < 0 || y >= dstH) continue;
        const float inHW = sampleInnerHalfW(static_cast<float>(y));
        if (inHW <= 1.5f) continue;

        uint16_t* row = frameBuf + static_cast<uint32_t>(y) * static_cast<uint32_t>(dstW);
        const int32_t xMin = static_cast<int32_t>(floorf(kBottleCx - inHW));
        const int32_t xMax = static_cast<int32_t>(ceilf(kBottleCx + inHW));

        for (int32_t x = xMin; x <= xMax; ++x) {
            if (x < 0 || x >= dstW) continue;
            const float nx = clampf((static_cast<float>(x) - kBottleCx) / inHW, -1.0f, 1.0f);
            const float edge = nx * nx; // 中央 0，内壁 1
            // 极低不透明度（中央 ~6%，靠近内壁 ~18%），透出深黑背景保持透明玻璃感
            const float alpha = (0.055f + edge * edge * 0.125f) * (0.72f + lit * 0.28f);
            const uint8_t tr = static_cast<uint8_t>(clampf(22.0f + edge * 28.0f + lit * 12.0f, 16.0f, 90.0f));
            const uint8_t tg = static_cast<uint8_t>(clampf(36.0f + edge * 44.0f + lit * 18.0f, 24.0f, 128.0f));
            const uint8_t tb = static_cast<uint8_t>(clampf(52.0f + edge * 62.0f + lit * 26.0f, 34.0f, 165.0f));
            row[x] = alphaBlend565(row[x], tr, tg, tb, static_cast<uint8_t>(alpha * 255.0f), byteSwap);
        }
    }
}

void SpiritBurnerScene::drawAlcoholLiquid(M5Canvas& canvas, bool byteSwap) const {
    if (liquidLevel_ <= 0.01f) return;
    const float lit = firelight_.intensity;
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t dstW = canvas.width();
    const int32_t dstH = canvas.height();
    if (frameBuf == nullptr || dstW <= 0 || dstH <= 0) return;

    // 1. 液面基准高度严格限制在瓶肩以下与内底以上，绝不侵入瓶颈或穿透玻璃壁
    const float maxLiqY    = static_cast<float>(kInnerBotY - 1);
    const float minLiqY    = static_cast<float>(kShoulderY + 6);
    const float liqTopBase = clampf(maxLiqY - (maxLiqY - minLiqY) * liquidLevel_, minLiqY, maxLiqY);

    // 液面横向参考半宽（用于参数化弯月面曲率与高光分布）
    const float refHalfW = clampf(sampleInnerHalfW(liqTopBase), 8.0f, 38.0f);
    const float mDepth   = clampf(meniscusDepth_, 1.2f, 3.2f);
    const float mCurve   = clampf(meniscusCurvature_, 2.0f, 3.4f);
    const float hlScale  = clampf(liquidHighlightIntensity_, 0.4f, 1.15f);
    const float slope       = clampf(liquidSurfaceSlope_, -0.58f, 0.58f);
    const float flameBiasNx = firelight_.dirX;
    const float warmGlow    = firelight_.warmth * firelight_.flicker;

    // 2. 逐列绘制清澈无色透明酒精主体 + 平滑弯月面（两侧接触玻璃上弯、中央略低）+ 分段极细高光
    const int32_t xStart = static_cast<int32_t>(floorf(kBottleCx - 38.0f));
    const int32_t xEnd   = static_cast<int32_t>(ceilf(kBottleCx + 38.0f));

    for (int32_t x = xStart; x <= xEnd; ++x) {
        if (x < 0 || x >= dstW) continue;
        const float dx = static_cast<float>(x) - kBottleCx;
        const float absDx = fabsf(dx);

        // 先确定该列基准液面位置与对应高度处的内壁半宽
        const float baseYAtX = liqTopBase - dx * slope;
        const float clampedSurfY = clampf(baseYAtX, static_cast<float>(kShoulderY + 1), static_cast<float>(kInnerBotY));
        const float surfHalfW = sampleInnerHalfW(clampedSurfY);
        if (surfHalfW <= 2.0f) continue;

        // 归一化横向位置 nx ∈ [-1..+1]：两侧接触玻璃内壁处按表面张力平滑上弯
        const float surfNx = clampf(dx / surfHalfW, -1.0f, 1.0f);
        const float wallClimb = powf(fabsf(surfNx), mCurve) * mDepth;
        const float meniscusY = clampf(baseYAtX - wallClimb, static_cast<float>(kShoulderY + 1), static_cast<float>(kInnerBotY));

        const int32_t yTop = static_cast<int32_t>(floorf(meniscusY - 1.0f));
        const int32_t yBot = kInnerBotY;
        if (yTop > yBot) continue;

        for (int32_t y = yTop; y <= yBot; ++y) {
            if (y < kShoulderY + 1 || y >= dstH) continue;
            const float fy = static_cast<float>(y);
            const float inHW = sampleInnerHalfW(fy);
            if (inHW <= 1.5f || absDx > inHW + 0.35f) continue;

            // 严格限制在内腔底面微弧以内
            const float rowNx = clampf(dx / inHW, -1.0f, 1.0f);
            const float innerBotArcY = static_cast<float>(kInnerBotY) + (1.0f - rowNx * rowNx) * 1.1f;
            if (fy > innerBotArcY) continue;

            // 侧壁亚像素柔边覆盖率，消除液体边缘锯齿
            const float wallCov = clampf(inHW - absDx + 0.35f, 0.0f, 1.0f);
            if (wallCov <= 0.04f) continue;

            const float depthBelowSurf = fy - meniscusY;
            if (depthBelowSurf < -0.75f) continue;

            uint16_t* row = frameBuf + static_cast<uint32_t>(y) * static_cast<uint32_t>(dstW);
            const float edgeT = rowNx * rowNx; // 0=中央，1=玻璃内壁

            // (A) 酒精液体主体：极低饱和度清澈冷灰/淡青灰（绝不画成饱和蓝色实心块）
            if (depthBelowSurf >= 0.0f) {
                const float topAA = clampf(depthBelowSurf + 0.65f, 0.0f, 1.0f);
                const float botDist = innerBotArcY - fy;
                const float botRefract = (botDist < 5.5f) ? ((1.0f - botDist / 5.5f) * (0.45f + edgeT * 0.55f)) : 0.0f;

                // 极淡清澈冷灰微青（中央透明轻薄 ~21%，靠近玻璃内壁略厚 ~37%，底部与厚玻璃间有微弱冷色反射）
                const float bodyAlpha = wallCov * topAA * (0.21f + edgeT * 0.16f + botRefract * 0.13f);
                float lr = (58.0f + edgeT * 14.0f + lit * 12.0f) + botRefract * 18.0f;
                float lg = (74.0f + edgeT * 18.0f + lit * 16.0f) + botRefract * 30.0f;
                float lb = (84.0f + edgeT * 22.0f + lit * 20.0f) + botRefract * 38.0f;

                // B3 交界反射：靠近火焰一侧液面下方的非常克制微弱暖/青反射（绝不破坏酒精清澈冷色）
                if (depthBelowSurf < 9.5f && lit > 0.08f) {
                    const float nearSurf = (1.0f - depthBelowSurf / 9.5f) * lit;
                    const float flameFocus = clampf(1.0f - fabsf(rowNx - flameBiasNx) * 1.35f, 0.0f, 1.0f);
                    lr += nearSurf * (10.0f + flameFocus * 16.0f);
                    lg += nearSurf * (14.0f + flameFocus * 14.0f);
                    lb += nearSurf * (20.0f + flameFocus * 10.0f);
                }

                // 液体与玻璃内壁接触处的极细微颜色层次（1px 接触微冷亮边）
                if (inHW - absDx < 1.35f) {
                    lr += 12.0f;
                    lg += 18.0f;
                    lb += 24.0f;
                }

                row[x] = alphaBlend565(row[x],
                                       static_cast<uint8_t>(clampf(lr, 24.0f, 160.0f)),
                                       static_cast<uint8_t>(clampf(lg, 32.0f, 185.0f)),
                                       static_cast<uint8_t>(clampf(lb, 38.0f, 205.0f)),
                                       static_cast<uint8_t>(clampf(bodyAlpha, 0.0f, 0.58f) * 255.0f),
                                       byteSwap);
            }

            // (B) 清晰自然的弯月面带（Meniscus Band）与不贯穿整条液面的极细浅青白高光
            if (depthBelowSurf >= -0.75f && depthBelowSurf <= 1.85f) {
                // 弯月面下缘柔和厚度带（浅青灰色，平滑无锯齿）
                const float bandDist = fabsf(depthBelowSurf - 0.35f);
                const float bandCov  = clampf(1.0f - bandDist / 1.15f, 0.0f, 1.0f) * wallCov;
                if (bandCov > 0.04f) {
                    const float wallContact = clampf((fabsf(surfNx) - 0.72f) / 0.28f, 0.0f, 1.0f);
                    const float bandAlpha   = bandCov * (0.42f + wallContact * 0.26f) * (0.78f + lit * 0.22f);
                    const uint8_t mr = static_cast<uint8_t>(clampf(108.0f + wallContact * 28.0f + lit * 22.0f, 70.0f, 185.0f));
                    const uint8_t mg = static_cast<uint8_t>(clampf(138.0f + wallContact * 32.0f + lit * 26.0f, 90.0f, 212.0f));
                    const uint8_t mb = static_cast<uint8_t>(clampf(154.0f + wallContact * 34.0f + lit * 28.0f, 102.0f, 228.0f));
                    row[x] = alphaBlend565(row[x], mr, mg, mb, static_cast<uint8_t>(clampf(bandAlpha, 0.0f, 0.80f) * 255.0f), byteSwap);
                }

                // 极细局部液面高光：分成左侧主亮段与右侧克制暗段，绝不画成贯穿整条的粗白线
                const float specDist = fabsf(depthBelowSurf - 0.05f);
                const float specLine = clampf(1.0f - specDist / 0.68f, 0.0f, 1.0f) * wallCov;
                if (specLine > 0.05f) {
                    // 高光随轻微倾斜小幅滑动
                    const float shiftNx = surfNx - slope * 0.35f;
                    // 左主亮段：约 [-0.72 .. -0.14]
                    float leftSeg = 0.0f;
                    if (shiftNx > -0.76f && shiftNx < -0.10f) {
                        const float st = (shiftNx + 0.76f) / 0.66f;
                        leftSeg = sinf(st * 3.14159f) * 0.85f;
                    }
                    // 右次暗段：约 [+0.24 .. +0.76]
                    float rightSeg = 0.0f;
                    if (shiftNx > 0.20f && shiftNx < 0.78f) {
                        const float st = (shiftNx - 0.20f) / 0.58f;
                        rightSeg = sinf(st * 3.14159f) * 0.42f;
                    }
                    // 两侧与玻璃内壁相交处的精致亮边（弯月面上翘耳角，与外玻璃高光错位不重合）
                    const float earGloss = clampf((fabsf(surfNx) - 0.80f) / 0.20f, 0.0f, 1.0f) * 0.64f;
                    // D2 液面火焰局部微亮点：位于火焰空间投影方向附近，平滑微动不跳跃，熄灭自然消失
                    const float fireSpotDist = (surfNx - flameBiasNx * 0.62f) / 0.24f;
                    const float fireSpot     = expf(-(fireSpotDist * fireSpotDist)) * warmGlow * 0.46f;

                    const float hlAmp = (leftSeg + rightSeg + earGloss) * specLine * hlScale;
                    const float fireAmp = fireSpot * specLine;
                    if (hlAmp > 0.04f || fireAmp > 0.04f) {
                        const float rAdd = hlAmp * 92.0f  + fireAmp * 118.0f;
                        const float gAdd = hlAmp * 126.0f + fireAmp * 116.0f;
                        const float bAdd = hlAmp * 142.0f + fireAmp * 92.0f;
                        row[x] = addBlend565(row[x],
                                             static_cast<uint8_t>(clampf(rAdd, 0.0f, 162.0f)),
                                             static_cast<uint8_t>(clampf(gAdd, 0.0f, 184.0f)),
                                             static_cast<uint8_t>(clampf(bAdd, 0.0f, 196.0f)),
                                             byteSwap);
                    }
                }
            }
        }
    }
    (void)refHalfW;
}

void SpiritBurnerScene::drawBottleWickRope(M5Canvas& canvas, bool byteSwap) const {
    const float lit = firelight_.intensity;
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t dstW = canvas.width();
    const int32_t dstH = canvas.height();
    if (frameBuf == nullptr || dstW <= 0 || dstH <= 0) return;

    // 沿强阻尼摆动与瓶底卷卧曲线 sampleRopePoint(u) 逐段按法向绘制编织棉绳（D4：72 步紧凑步长兼顾流畅与性能）
    constexpr int kSteps = 72;
    float prevX = 0.0f, prevY = 0.0f;
    sampleRopePoint(0.0f, prevX, prevY);
    float arcLen = 0.0f;
    const float seedOff = static_cast<float>(wick_.fiberSeed & 63u) * 0.12f;

    for (int step = 0; step <= kSteps; ++step) {
        const float u  = static_cast<float>(step) / static_cast<float>(kSteps);
        const float uN = clampf(u + (1.0f / static_cast<float>(kSteps)), 0.0f, 1.0f);
        float cx = 0.0f, cy = 0.0f, nxP = 0.0f, nyP = 0.0f;
        sampleRopePoint(u, cx, cy);
        sampleRopePoint(uN, nxP, nyP);

        if (step > 0) {
            const float ddx = cx - prevX;
            const float ddy = cy - prevY;
            arcLen += sqrtf(ddx * ddx + ddy * ddy);
        }
        prevX = cx;
        prevY = cy;

        // 切线与法向单位向量
        float tx = nxP - cx;
        float ty = nyP - cy;
        const float tLen = sqrtf(tx * tx + ty * ty);
        if (tLen > 1e-4f) {
            tx /= tLen;
            ty /= tLen;
        } else {
            tx = 0.0f;
            ty = 1.0f;
        }
        const float normX = -ty;
        const float normY =  tx;

        // 编织节距带来极细微轮廓凹凸 + 末端微散（宽约 4.6~5.2px）
        const float braidEdge = sinf((arcLen + seedOff) * 1.05f) * 0.24f;
        const float tailSwell = (u > 0.86f) ? ((u - 0.86f) * 2.2f) : 0.0f;
        const float halfW     = 2.35f + braidEdge + tailSwell;

        // 插值该区段浸润度与干燥度，并与 Polish B 真实动态液面实时同步
        const float segF = u * static_cast<float>(kWickRopeSegs - 1u);
        const size_t s0  = static_cast<size_t>(segF);
        const size_t s1  = (s0 + 1u < kWickRopeSegs) ? (s0 + 1u) : s0;
        const float sf   = segF - static_cast<float>(s0);
        float wet        = wick_.segWetness[s0] + (wick_.segWetness[s1] - wick_.segWetness[s0]) * sf;
        const float dry  = wick_.segDry[s0]     + (wick_.segDry[s1]     - wick_.segDry[s0])     * sf;

        const float liqY = sampleLiquidSurfaceY(cx);
        const bool isSubmerged = (cy >= liqY);
        if (isSubmerged) {
            wet = clampf(wet * 0.35f + 0.65f, 0.65f, 1.0f);
        }
        const float surfDist = fabsf(cy - liqY);
        const float meniscusRing = (liquidLevel_ > 0.01f && surfDist < 1.35f)
                                       ? (1.0f - surfDist / 1.35f)
                                       : 0.0f;

        // 围绕当前曲线点做紧致局部法向光栅化（半径 ~3.5px，零越界、开销极低）
        const int32_t xMin = static_cast<int32_t>(floorf(cx - halfW - 1.2f));
        const int32_t xMax = static_cast<int32_t>(ceilf(cx + halfW + 1.2f));
        const int32_t yMin = static_cast<int32_t>(floorf(cy - halfW - 1.2f));
        const int32_t yMax = static_cast<int32_t>(ceilf(cy + halfW + 1.2f));

        for (int32_t py = yMin; py <= yMax; ++py) {
            if (py < kNeckTopY + 2 || py > kInnerBotY || py >= dstH) continue;
            const float inHW = sampleInnerHalfW(static_cast<float>(py));
            if (inHW <= 1.5f) continue;

            uint16_t* row = frameBuf + static_cast<uint32_t>(py) * static_cast<uint32_t>(dstW);
            for (int32_t px = xMin; px <= xMax; ++px) {
                if (px < 0 || px >= dstW) continue;
                if (fabsf(static_cast<float>(px) - kBottleCx) > inHW - 0.5f) continue;

                const float rx = static_cast<float>(px) - cx;
                const float ry = static_cast<float>(py) - cy;
                const float along = rx * tx + ry * ty;
                if (fabsf(along) > 0.78f) continue; // 每步仅覆盖当前切片，避免重复叠色变硬

                const float cross    = rx * normX + ry * normY;
                const float absCross = fabsf(cross);
                const float cov      = clampf(halfW - absCross + 0.42f, 0.0f, 1.0f);
                if (cov <= 0.05f) continue;

                const float nx  = clampf(cross / halfW, -1.0f, 1.0f);
                const float cyl = sqrtf(clampf(1.0f - nx * nx, 0.0f, 1.0f));

                // 清晰的人字形左右交替编织纹理（浸润区对比略柔，干燥区编织股线更分明）
                const float contrast = (1.0f - wet * 0.42f) * (0.78f + dry * 0.25f);
                const float braidMod = evalBraidMod(arcLen + along + seedOff, cross, contrast);

                // 干燥棉（米白暖灰）<-> 浸润棉（深灰深褐，绝不画成蓝块）
                const float dryR = 168.0f + dry * 16.0f;
                const float dryG = 164.0f + dry * 14.0f;
                const float dryB = 154.0f + dry * 10.0f;

                const float wetR = 76.0f + lit * 8.0f;
                const float wetG = 84.0f + lit * 12.0f;
                const float wetB = 90.0f + lit * 16.0f;

                const float lightCyl = (0.48f + cyl * 0.52f - nx * 0.10f) * (0.82f + lit * 0.18f);
                float r = (dryR + (wetR - dryR) * wet) * lightCyl * braidMod;
                float g = (dryG + (wetG - dryG) * wet) * lightCyl * braidMod;
                float b = (dryB + (wetB - dryB) * wet) * lightCyl * braidMod;

                // 浸润区极微弱湿润冷反射
                if (wet > 0.55f && nx < -0.10f) {
                    const float wetSheen = (wet - 0.55f) * cyl * (0.26f + lit * 0.28f);
                    r += wetSheen * 14.0f;
                    g += wetSheen * 24.0f;
                    b += wetSheen * 32.0f;
                }
                // 液面交界极细湿润亮暗过渡
                if (meniscusRing > 0.05f) {
                    const float ringBoost = meniscusRing * (0.65f + cyl * 0.35f);
                    r += ringBoost * 22.0f;
                    g += ringBoost * 34.0f;
                    b += ringBoost * 40.0f;
                }

                const float alpha = cov * (isSubmerged ? 0.84f : 0.95f);
                row[px] = alphaBlend565(row[px],
                                        static_cast<uint8_t>(clampf(r, 16.0f, 224.0f)),
                                        static_cast<uint8_t>(clampf(g, 18.0f, 224.0f)),
                                        static_cast<uint8_t>(clampf(b, 20.0f, 220.0f)),
                                        static_cast<uint8_t>(alpha * 255.0f),
                                        byteSwap);
            }
        }
    }
}

void SpiritBurnerScene::drawGlassInnerWall(M5Canvas& canvas, bool byteSwap) const {
    const float lit = firelight_.intensity;
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t dstW = canvas.width();
    const int32_t dstH = canvas.height();
    if (frameBuf == nullptr || dstW <= 0 || dstH <= 0) return;

    // 玻璃内侧轮廓：比外轮廓更细、更暗的冷灰内壁线 + 内底弯曲折射弧线
    const uint8_t ir = static_cast<uint8_t>(clampf(36.0f + lit * 22.0f, 24.0f, 82.0f));
    const uint8_t ig = static_cast<uint8_t>(clampf(54.0f + lit * 30.0f, 34.0f, 112.0f));
    const uint8_t ib = static_cast<uint8_t>(clampf(70.0f + lit * 38.0f, 44.0f, 142.0f));

    for (int32_t y = kNeckTopY + 2; y <= kInnerBotY; ++y) {
        if (y < 0 || y >= dstH) continue;
        const float inHW = sampleInnerHalfW(static_cast<float>(y));
        if (inHW <= 1.5f) continue;

        uint16_t* row = frameBuf + static_cast<uint32_t>(y) * static_cast<uint32_t>(dstW);
        const float lx = kBottleCx - inHW;
        const float rx = kBottleCx + inHW;

        const int32_t ilx = static_cast<int32_t>(floorf(lx));
        const int32_t irx = static_cast<int32_t>(floorf(rx));
        const float lFrac = lx - static_cast<float>(ilx);
        const float rFrac = rx - static_cast<float>(irx);

        // 1px 亚像素抗锯齿内侧轮廓线（左右对称，亮度克制）
        if (ilx >= 0 && ilx < dstW) {
            row[ilx] = alphaBlend565(row[ilx], ir, ig, ib, static_cast<uint8_t>((1.0f - lFrac) * 145.0f), byteSwap);
        }
        if (ilx + 1 >= 0 && ilx + 1 < dstW) {
            row[ilx + 1] = alphaBlend565(row[ilx + 1], ir, ig, ib, static_cast<uint8_t>(lFrac * 145.0f), byteSwap);
        }
        if (irx >= 0 && irx < dstW) {
            row[irx] = alphaBlend565(row[irx], ir, ig, ib, static_cast<uint8_t>((1.0f - rFrac) * 135.0f), byteSwap);
        }
        if (irx + 1 >= 0 && irx + 1 < dstW) {
            row[irx + 1] = alphaBlend565(row[irx + 1], ir, ig, ib, static_cast<uint8_t>(rFrac * 135.0f), byteSwap);
        }
    }

    // 内腔底面微弧折射边界（区分酒精底部与下方厚玻璃底）
    const float botInHW = sampleInnerHalfW(static_cast<float>(kInnerBotY - 1));
    if (botInHW > 4.0f) {
        const int32_t xMin = static_cast<int32_t>(ceilf(kBottleCx - botInHW));
        const int32_t xMax = static_cast<int32_t>(floorf(kBottleCx + botInHW));
        for (int32_t x = xMin; x <= xMax; ++x) {
            if (x < 0 || x >= dstW) continue;
            const float nx = clampf((static_cast<float>(x) - kBottleCx) / botInHW, -1.0f, 1.0f);
            const float arcY = static_cast<float>(kInnerBotY) + (1.0f - nx * nx) * 1.4f;
            const int32_t iy = static_cast<int32_t>(floorf(arcY));
            if (iy < 0 || iy >= dstH) continue;
            const float edgeBoost = 0.55f + 0.45f * (nx * nx);
            const uint8_t alpha = static_cast<uint8_t>(edgeBoost * 140.0f);
            uint16_t* row = frameBuf + static_cast<uint32_t>(iy) * static_cast<uint32_t>(dstW);
            row[x] = alphaBlend565(row[x], ir + 12u, ig + 18u, ib + 22u, alpha, byteSwap);
        }
    }
}

void SpiritBurnerScene::drawGlassOuterWallAndHighlights(M5Canvas& canvas, bool byteSwap) const {
    const float lit      = firelight_.intensity;
    const float warmFire = firelight_.warmth * firelight_.flicker;
    const float fDirX    = firelight_.dirX;
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t dstW = canvas.width();
    const int32_t dstH = canvas.height();
    if (frameBuf == nullptr || dstW <= 0 || dstH <= 0) return;

    // 1. 玻璃侧壁夹层 + 瓶口/颈部厚度 + 低亮度冷灰外轮廓（绝不整圈描白边）
    for (int32_t y = kNeckTopY; y <= kBottleBotY; ++y) {
        if (y < 0 || y >= dstH) continue;
        const float outHW = sampleOuterHalfW(static_cast<float>(y));
        if (outHW <= 2.0f) continue;
        const float inHW = sampleInnerHalfW(static_cast<float>(y));
        const float u = clampf(static_cast<float>(y - kShoulderY) / static_cast<float>(kBottleBotY - kShoulderY), 0.0f, 1.0f);

        uint16_t* row = frameBuf + static_cast<uint32_t>(y) * static_cast<uint32_t>(dstW);
        const int32_t xMin = static_cast<int32_t>(floorf(kBottleCx - outHW - 1.0f));
        const int32_t xMax = static_cast<int32_t>(ceilf(kBottleCx + outHW + 1.0f));

        for (int32_t x = xMin; x <= xMax; ++x) {
            if (x < 0 || x >= dstW) continue;
            const float dx    = static_cast<float>(x) - kBottleCx;
            const float absDx = fabsf(dx);
            if (absDx > outHW + 0.9f) continue;

            // (a) 底部厚玻璃区 [kInnerBotY..kBottleBotY]：表现厚玻璃底层的折射明暗层次
            if (y > kInnerBotY) {
                const float bt = clampf(static_cast<float>(y - kInnerBotY) / static_cast<float>(kBottleBotY - kInnerBotY), 0.0f, 1.0f);
                const float nx = clampf(dx / (outHW > 1.0f ? outHW : 1.0f), -1.0f, 1.0f);
                const float outerCov = clampf(outHW - absDx + 0.65f, 0.0f, 1.0f);
                if (outerCov <= 0.04f) continue;

                // 厚玻璃底折射：外缘与中下层有柔和冷青折射带，中间有轻微暗带，非纯色块
                const float edgeRefract = nx * nx;
                const float band = 0.55f + 0.45f * sinf(bt * 3.14159f);
                const float glassA = outerCov * (0.28f + edgeRefract * 0.34f + (bt > 0.72f ? 0.22f : 0.0f));

                const uint8_t br = static_cast<uint8_t>(clampf((46.0f + edgeRefract * 48.0f) * band + lit * 18.0f, 22.0f, 148.0f));
                const uint8_t bg = static_cast<uint8_t>(clampf((72.0f + edgeRefract * 68.0f) * band + lit * 26.0f, 34.0f, 188.0f));
                const uint8_t bb = static_cast<uint8_t>(clampf((96.0f + edgeRefract * 82.0f) * band + lit * 34.0f, 46.0f, 224.0f));
                row[x] = alphaBlend565(row[x], br, bg, bb, static_cast<uint8_t>(clampf(glassA, 0.0f, 0.85f) * 255.0f), byteSwap);

                // 底部曲面不连续折射高光斑（左主右次，体现厚玻璃光学全反射）
                if (bt > 0.32f && bt < 0.82f) {
                    const float leftSpot  = expf(-((nx + 0.56f) * (nx + 0.56f)) * 18.0f);
                    const float rightSpot = expf(-((nx - 0.62f) * (nx - 0.62f)) * 22.0f) * 0.65f;
                    const float caustic   = (leftSpot + rightSpot) * sinf(((bt - 0.32f) / 0.50f) * 3.14159f) * outerCov;
                    if (caustic > 0.08f) {
                        row[x] = addBlend565(row[x],
                                             static_cast<uint8_t>(caustic * (52.0f + lit * 24.0f)),
                                             static_cast<uint8_t>(caustic * (82.0f + lit * 34.0f)),
                                             static_cast<uint8_t>(caustic * (104.0f + lit * 38.0f)),
                                             byteSwap);
                    }
                }
                continue;
            }

            // (b) 玻璃侧壁夹层 [inHW..outHW]：清晰表现玻璃壁厚与冷蓝灰折射
            if (absDx >= inHW - 0.25f) {
                const float outerCov = clampf(outHW - absDx + 0.65f, 0.0f, 1.0f);
                if (outerCov <= 0.04f) continue;

                const float wallSpan = (outHW - inHW > 0.8f) ? (outHW - inHW) : 1.0f;
                const float wallT    = clampf((absDx - inHW) / wallSpan, 0.0f, 1.0f); // 0=内壁, 1=外壁

                // 壁厚中段略暗透，贴近外轮廓呈低亮度冷蓝灰（左受光略亮、右略暗）
                const float sideMod   = (dx < 0.0f) ? 1.05f : 0.86f;
                const float rimCurve  = 0.34f + wallT * wallT * 0.66f;
                const float neckBoost = (y < kShoulderY) ? 1.18f : 1.0f;

                // D2 玻璃局部火焰反射：仅在靠近火焰的瓶肩/颈部边缘局部出现轻微暖+青反射，远离火焰保持冷灰，熄灭消失
                const float nearFlameY = clampf(1.0f - static_cast<float>(y - kNeckTopY) / 34.0f, 0.0f, 1.0f);
                const float sideSign   = (dx >= 0.0f) ? 1.0f : -1.0f;
                const float flameSide  = clampf(0.45f + sideSign * fDirX * 0.70f, 0.10f, 1.0f);
                const float localFire  = nearFlameY * nearFlameY * flameSide * rimCurve * warmFire;

                const uint8_t wr = static_cast<uint8_t>(clampf((46.0f + rimCurve * 44.0f) * sideMod * neckBoost + lit * 14.0f + localFire * 46.0f, 24.0f, 178.0f));
                const uint8_t wg = static_cast<uint8_t>(clampf((70.0f + rimCurve * 64.0f) * sideMod * neckBoost + lit * 22.0f + localFire * 36.0f, 36.0f, 204.0f));
                const uint8_t wb = static_cast<uint8_t>(clampf((92.0f + rimCurve * 80.0f) * sideMod * neckBoost + lit * 28.0f + localFire * 24.0f, 48.0f, 232.0f));

                // 夹层半透明（28%~68%），不生硬描白边
                const float wallAlpha = outerCov * (0.28f + rimCurve * 0.40f);
                row[x] = alphaBlend565(row[x], wr, wg, wb, static_cast<uint8_t>(clampf(wallAlpha, 0.0f, 0.78f) * 255.0f), byteSwap);
            }
        }

        // 2. 不连续的局部玻璃高光（瓶口颈部、瓶肩曲面、侧壁细长反光，绝不整圈描白）
        // (a) 左侧主高光带：瓶肩至中腹（y=151..196，细长柔边，两端自然渐隐；瓶肩处叠加克制局部火焰反射）
        if (y >= kShoulderY + 3 && y <= kInnerBotY - 18) {
            const float ht = static_cast<float>(y - (kShoulderY + 3)) / static_cast<float>((kInnerBotY - 18) - (kShoulderY + 3));
            const float env = sinf(ht * 3.14159f);
            // 瓶肩处略亮、中段收细
            const float shoulderBoost = 1.0f + expf(-((ht - 0.22f) * (ht - 0.22f)) * 18.0f) * 0.55f;
            const float fireMod = 1.0f + (1.0f - ht) * warmFire * clampf(0.45f - fDirX * 0.55f, 0.12f, 0.90f) * 0.28f;
            const float specAmp = env * shoulderBoost * (0.56f + lit * 0.22f) * fireMod;
            const float warmShoulder = clampf(1.0f - ht * 2.2f, 0.0f, 1.0f) * warmFire * clampf(0.50f - fDirX * 0.55f, 0.10f, 0.95f);
            const float hx = kBottleCx - outHW + 4.4f + (1.0f - u) * 0.6f;
            const int32_t ihx = static_cast<int32_t>(floorf(hx));
            for (int32_t ox = -1; ox <= 2; ++ox) {
                const int32_t px = ihx + ox;
                if (px < 0 || px >= dstW) continue;
                const float d = fabsf(static_cast<float>(px) - hx);
                const float cov = clampf(1.25f - d, 0.0f, 1.0f) * specAmp;
                if (cov > 0.05f) {
                    row[px] = addBlend565(row[px],
                                          static_cast<uint8_t>(clampf(cov * (114.0f + warmShoulder * 42.0f), 0.0f, 178.0f)),
                                          static_cast<uint8_t>(clampf(cov * (152.0f + warmShoulder * 24.0f), 0.0f, 208.0f)),
                                          static_cast<uint8_t>(clampf(cov * 174.0f, 0.0f, 224.0f)),
                                          byteSwap);
                }
            }
        }

        // (b) 右侧次高光：更窄、更克制，分两段（瓶肩小弧光带局部火焰反射 + 中下侧壁冷灰微光）
        if ((y >= kShoulderY + 5 && y <= kShoulderY + 20) || (y >= kShoulderY + 36 && y <= kInnerBotY - 10)) {
            const bool isUpper = (y <= kShoulderY + 20);
            const float ht = isUpper
                                 ? (static_cast<float>(y - (kShoulderY + 5)) / 15.0f)
                                 : (static_cast<float>(y - (kShoulderY + 36)) / static_cast<float>((kInnerBotY - 10) - (kShoulderY + 36)));
            const float env = sinf(clampf(ht, 0.0f, 1.0f) * 3.14159f);
            const float rightWarm = isUpper ? (warmFire * clampf(0.45f + fDirX * 0.60f, 0.10f, 0.95f)) : 0.0f;
            const float specAmp = env * (isUpper ? (0.34f + rightWarm * 0.14f) : 0.25f) * (0.64f + lit * 0.20f);
            const float hx = kBottleCx + outHW - 3.6f;
            const int32_t ihx = static_cast<int32_t>(floorf(hx));
            for (int32_t ox = -1; ox <= 1; ++ox) {
                const int32_t px = ihx + ox;
                if (px < 0 || px >= dstW) continue;
                const float d = fabsf(static_cast<float>(px) - hx);
                const float cov = clampf(1.05f - d, 0.0f, 1.0f) * specAmp;
                if (cov > 0.04f) {
                    row[px] = addBlend565(row[px],
                                          static_cast<uint8_t>(clampf(cov * (76.0f + rightWarm * 48.0f), 0.0f, 145.0f)),
                                          static_cast<uint8_t>(clampf(cov * (114.0f + rightWarm * 28.0f), 0.0f, 172.0f)),
                                          static_cast<uint8_t>(clampf(cov * 140.0f, 0.0f, 192.0f)),
                                          byteSwap);
                }
            }
        }

        // (c) 瓶口及瓶颈左侧精致小高光（体现瓶口玻璃环厚度）
        if (y >= kNeckTopY + 1 && y <= kShoulderY - 2) {
            const float nt = static_cast<float>(y - (kNeckTopY + 1)) / static_cast<float>((kShoulderY - 2) - (kNeckTopY + 1));
            const float env = sinf(nt * 3.14159f);
            const int32_t px = static_cast<int32_t>(kBottleCx - outHW + 2.6f);
            if (px >= 0 && px < dstW) {
                row[px] = addBlend565(row[px],
                                      static_cast<uint8_t>(env * 68.0f),
                                      static_cast<uint8_t>(env * 96.0f),
                                      static_cast<uint8_t>(env * 118.0f),
                                      byteSwap);
            }
        }
    }

    // 3. 瓶口顶部柔和玻璃唇环与瓶底外沿柔和弧线收底（无生硬直线）
    const float neckHW = sampleOuterHalfW(static_cast<float>(kNeckTopY));
    for (int32_t x = static_cast<int32_t>(kBottleCx - neckHW); x <= static_cast<int32_t>(kBottleCx + neckHW); ++x) {
        if (x < 0 || x >= dstW) continue;
        const float nx = clampf((static_cast<float>(x) - kBottleCx) / neckHW, -1.0f, 1.0f);
        const float rimA = (0.28f + nx * nx * 0.42f);
        uint16_t* row = frameBuf + static_cast<uint32_t>(kNeckTopY) * static_cast<uint32_t>(dstW);
        row[x] = alphaBlend565(row[x], 86u, 122u, 148u, static_cast<uint8_t>(rimA * 255.0f), byteSwap);
    }

    const float botHW = sampleOuterHalfW(static_cast<float>(kBottleBotY));
    for (int32_t x = static_cast<int32_t>(kBottleCx - botHW); x <= static_cast<int32_t>(kBottleCx + botHW); ++x) {
        if (x < 0 || x >= dstW) continue;
        const float nx = clampf((static_cast<float>(x) - kBottleCx) / botHW, -1.0f, 1.0f);
        const float arcY = static_cast<float>(kBottleBotY) + (1.0f - nx * nx) * 1.6f;
        const int32_t iy = static_cast<int32_t>(floorf(arcY));
        if (iy < 0 || iy >= dstH) continue;
        const float rimA = (0.35f + (1.0f - nx * nx) * 0.25f);
        uint16_t* row = frameBuf + static_cast<uint32_t>(iy) * static_cast<uint32_t>(dstW);
        row[x] = alphaBlend565(row[x], 78u, 114u, 142u, static_cast<uint8_t>(rimA * 255.0f), byteSwap);
    }
}

void SpiritBurnerScene::drawMetalCollarAndWick(M5Canvas& canvas, bool byteSwap) const {
    const float lit      = firelight_.intensity;
    const float flameDir = firelight_.dirX;
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t dstW = canvas.width();
    const int32_t dstH = canvas.height();
    if (frameBuf == nullptr || dstW <= 0 || dstH <= 0) return;

    // 1. D1 材质统一：深灰金属灯芯座（扣合在玻璃瓶口 kNeckTopY=138 外沿，收敛过多镜面高光，保留精致冷金属微反光）
    // 下层金属座环 y=[134..141]（宽约 25px，稳固扣合瓶口），上层灯芯套管 y=[127..133]（宽约 15px）
    for (int32_t y = 127; y <= 141; ++y) {
        if (y < 0 || y >= dstH) continue;
        const bool isUpperTube = (y <= 133);
        const float halfW = isUpperTube
                                ? (7.4f + (y == 133 ? 0.8f : 0.0f))
                                : (12.6f - ((y == 134 || y == 141) ? 0.8f : 0.0f));
        const int32_t xMin = static_cast<int32_t>(floorf(kBottleCx - halfW - 1.0f));
        const int32_t xMax = static_cast<int32_t>(ceilf(kBottleCx + halfW + 1.0f));
        uint16_t* row = frameBuf + static_cast<uint32_t>(y) * static_cast<uint32_t>(dstW);

        for (int32_t x = xMin; x <= xMax; ++x) {
            if (x < 0 || x >= dstW) continue;
            const float dx = static_cast<float>(x) - kBottleCx;
            const float absDx = fabsf(dx);
            const float cov = clampf(halfW - absDx + 0.55f, 0.0f, 1.0f);
            if (cov <= 0.04f) continue;

            const float nx  = clampf(dx / halfW, -1.0f, 1.0f);
            const float cyl = sqrtf(clampf(1.0f - nx * nx, 0.0f, 1.0f));
            // 克制的金属微反光（避免过多镜面高光抢走火焰与玻璃焦点）
            const float specL = expf(-((nx + 0.44f) * (nx + 0.44f)) * 22.0f) * 0.72f;
            const float specR = expf(-((nx - 0.66f) * (nx - 0.66f)) * 26.0f) * 0.24f;
            const float metalLight = clampf(0.30f + cyl * 0.50f - nx * 0.12f + specL * 0.34f + specR * 0.18f, 0.20f, 1.12f);

            // 深灰冷金属底色（上套管略暗一档增强台阶层次）
            const float tierMul = isUpperTube ? 0.90f : 1.0f;
            float mr = (68.0f * metalLight * tierMul) + lit * 14.0f + specL * 24.0f;
            float mg = (74.0f * metalLight * tierMul) + lit * 18.0f + specL * 30.0f;
            float mb = (84.0f * metalLight * tierMul) + lit * 24.0f + specL * 36.0f;

            // 台阶顶缘与套管口细微金属亮边（D2：燃烧时带极克制的火焰微暖+冷青顶缘反射，熄灭回归冷金属）
            if (y == 127 || y == 134) {
                const float rim = (0.50f + cyl * 0.50f) * (0.72f + lit * 0.28f);
                const float topWarm = (y == 127) ? (firelight_.warmth * firelight_.flicker * clampf(0.55f + nx * flameDir * 0.65f, 0.15f, 1.0f)) : 0.0f;
                mr += rim * 26.0f + topWarm * 26.0f;
                mg += rim * 32.0f + topWarm * 22.0f;
                mb += rim * 40.0f + topWarm * 18.0f;
            }
            // 套管底部与瓶口扣合处微暗接触阴影
            if (y == 133 || y == 141) {
                mr *= 0.68f;
                mg *= 0.68f;
                mb *= 0.70f;
            }

            row[x] = alphaBlend565(row[x],
                                   static_cast<uint8_t>(clampf(mr, 16.0f, 205.0f)),
                                   static_cast<uint8_t>(clampf(mg, 20.0f, 216.0f)),
                                   static_cast<uint8_t>(clampf(mb, 24.0f, 228.0f)),
                                   static_cast<uint8_t>(cov * 255.0f),
                                   byteSwap);
        }
    }

    // 套管中心微暗开口凹槽（让棉芯从中心自然伸出，无悬浮断裂）
    canvas.drawFastHLine(static_cast<int32_t>(kBottleCx) - 3, 127, 7, rgb565(26, 30, 36));

    // 2. C1 + C2 + C3 + C4：露出灯芯座上方的编织棉芯（浸润/干燥过渡 + 不可逆顶端炭化 + 慢速惯性卷曲）
    const float baseY     = 127.2f;
    const float expLen    = clampf(wick_.wickExposure, 7.5f, 11.0f);
    const float tipY      = baseY - expLen; // ~117.7，紧接蓝焰根部 117 无缝隙
    const float fiberSeed = static_cast<float>(wick_.fiberSeed & 255u) * 0.07f;
    const float charSeed  = static_cast<float>(wick_.charSeed & 255u) * 0.11f;
    const float charProg  = clampf(wick_.charProgress, 0.0f, 1.0f);
    const float curl      = clampf(wick_.curlAmount, -1.0f, 1.0f);

    const int32_t yStart = static_cast<int32_t>(floorf(tipY - 1.0f));
    const int32_t yEnd   = static_cast<int32_t>(ceilf(baseY));

    for (int32_t y = yStart; y <= yEnd; ++y) {
        if (y < 0 || y >= dstH) continue;
        const float fy = static_cast<float>(y);
        // hNorm: 0=灯芯座根部(127.2), 1=棉芯顶端(117.7)
        const float hNorm = clampf((baseY - fy) / expLen, 0.0f, 1.0f);
        if (fy < tipY - 0.6f) continue;

        // C3：仅在炭化顶端区域出现克制的轻微卷曲偏移（根部稳固居中，绝不弯折成大钩）
        const float curlMask = clampf((hNorm - 0.42f) / 0.58f, 0.0f, 1.0f);
        const float curlOff  = curl * curlMask * curlMask * (0.65f + charProg * 1.15f);
        const float wickCx   = kBottleCx + curlOff;

        // 棉芯宽度约 4.6~5.0px，顶端略微自然收拢，炭化后期轮廓带轻微不规则起伏
        const float roughTip = (hNorm > 0.65f) ? (sinf(fy * 1.45f + charSeed) * 0.35f * charProg) : 0.0f;
        const float halfW    = clampf(2.45f - hNorm * hNorm * 0.55f + roughTip, 1.35f, 2.75f);

        // C3：炭化从最顶端开始缓慢向下扩展（最多覆盖顶部 ~56%，绝不黑整根）
        const float charReach = 0.14f + charProg * 0.44f; // [0.14..0.58]
        const float charZone  = clampf((hNorm - (1.0f - charReach)) / (charReach + 0.05f), 0.0f, 1.0f);
        const float localChar = clampf(charZone * (0.28f + charProg * 0.85f), 0.0f, 1.0f);

        // C2：底部略湿润，中部呈现干燥棉纤维层次（炭化不可被干燥逆转）
        const float localWet  = clampf(wick_.wetness * (1.0f - hNorm * 0.85f), 0.0f, 1.0f);
        const float localDry  = clampf(wick_.dryProgress * (0.35f + hNorm * 0.65f) * (1.0f - localChar), 0.0f, 1.0f);

        uint16_t* row = frameBuf + static_cast<uint32_t>(y) * static_cast<uint32_t>(dstW);
        const int32_t xMin = static_cast<int32_t>(floorf(wickCx - halfW - 1.0f));
        const int32_t xMax = static_cast<int32_t>(ceilf(wickCx + halfW + 1.0f));

        for (int32_t x = xMin; x <= xMax; ++x) {
            if (x < 0 || x >= dstW) continue;
            const float dx = static_cast<float>(x) - wickCx;
            const float absDx = fabsf(dx);
            float cov = clampf(halfW - absDx + 0.48f, 0.0f, 1.0f);
            if (fy < tipY + 0.4f) {
                cov *= clampf((fy - (tipY - 0.6f)) / 1.0f, 0.0f, 1.0f);
            }
            if (cov <= 0.04f) continue;

            const float nx  = clampf(dx / halfW, -1.0f, 1.0f);
            const float cyl = sqrtf(clampf(1.0f - nx * nx, 0.0f, 1.0f));

            // C1：清晰的人字形左右交替编织棉芯结构（亮股脊 + 股间细沟 + 中心咬合缝，绝非阴影斑纹）
            const float contrast = (1.0f - localWet * 0.32f) * (1.0f - localChar * 0.30f);
            const float fiberMod = evalBraidMod(fy + fiberSeed, dx, contrast);

            // 1) 未炭化基底：微润偏深暖灰 <-> 干燥米白浅灰
            const float baseR = 164.0f + localDry * 24.0f - localWet * 46.0f;
            const float baseG = 160.0f + localDry * 20.0f - localWet * 44.0f;
            const float baseB = 148.0f + localDry * 14.0f - localWet * 38.0f;

            // 2) C3 炭化连续演变：初期浅褐 -> 中期深褐 -> 后期深灰炭黑 + 固定不规则炭化斑块
            const float patchNoise = 0.5f + 0.5f * sinf(fy * 1.9f + nx * 3.7f + charSeed);
            const float effChar    = clampf(localChar * (0.82f + patchNoise * 0.32f), 0.0f, 1.0f);

            float cr = baseR, cg = baseG, cb = baseB;
            if (effChar < 0.45f) {
                const float ct = effChar / 0.45f;
                cr = baseR + (112.0f - baseR) * ct;
                cg = baseG + (86.0f  - baseG) * ct;
                cb = baseB + (66.0f  - baseB) * ct;
            } else {
                const float ct = (effChar - 0.45f) / 0.55f;
                cr = 112.0f + (26.0f - 112.0f) * ct;
                cg = 86.0f  + (23.0f - 86.0f)  * ct;
                cb = 66.0f  + (24.0f - 66.0f)  * ct;
            }

            // 圆柱立体明暗 + 共享平滑火焰方向光照
            const float shade = clampf(0.45f + cyl * 0.52f + nx * flameDir * 0.14f, 0.28f, 1.12f) * (0.80f + lit * 0.22f);
            float r = cr * shade * fiberMod;
            float g = cg * shade * fiberMod;
            float b = cb * shade * fiberMod;

            // D3 视觉平衡：熄灭态或炭化后期在棉芯边缘保留极克制的环境轮廓微亮，避免过黑融入纯黑背景
            const float rimLift = (1.0f - cyl) * (0.45f + effChar * 0.55f);
            r += rimLift * 12.0f;
            g += rimLift * 14.0f;
            b += rimLift * 17.0f;

            // D2：火焰根部对棉芯上端的克制局部照明（炭化顶端保持深色不被大面积橙色覆盖，熄灭平滑减弱）
            if (hNorm > 0.45f && firelight_.warmth > 0.03f) {
                const float tipReach  = (hNorm - 0.45f) / 0.55f;
                const float charDamp  = 1.0f - effChar * 0.55f; // 炭化区保持深褐/炭黑，不泛白泛橙
                const float sideFocus = clampf(0.60f + nx * flameDir * 0.55f, 0.20f, 1.0f);
                const float tipGlow   = tipReach * charDamp * sideFocus * firelight_.warmth * firelight_.flicker;
                r += tipGlow * 32.0f;
                g += tipGlow * 34.0f;
                b += tipGlow * 40.0f;
            }
            // 熄灭瞬间棉芯最顶端极克制的暗红紫微弱余热
            if (hNorm > 0.80f && wickGlow_ > 0.15f && state_ == SpiritState::EXTINGUISHING) {
                const float ember = ((hNorm - 0.80f) / 0.20f) * wickGlow_ * cyl;
                r += ember * 105.0f;
                g += ember * 34.0f;
                b += ember * 26.0f;
            }

            row[x] = alphaBlend565(row[x],
                                   static_cast<uint8_t>(clampf(r, 12.0f, 232.0f)),
                                   static_cast<uint8_t>(clampf(g, 11.0f, 230.0f)),
                                   static_cast<uint8_t>(clampf(b, 12.0f, 228.0f)),
                                   static_cast<uint8_t>(cov * 255.0f),
                                   byteSwap);
        }
    }

    // 3. C3：炭化区域少量极细纤维翘起（仅 charProgress > 0.22 时显现，1~2 根克制细丝，绝不夸张）
    if (charProg > 0.22f) {
        const float wispAmt = clampf((charProg - 0.22f) / 0.78f, 0.0f, 1.0f);
        const float tipCx   = kBottleCx + curl * (0.65f + charProg * 1.15f);
        const int32_t ty    = static_cast<int32_t>(roundf(tipY));
        const int32_t dir   = (curl >= 0.0f) ? 1 : -1;
        const uint8_t wr    = static_cast<uint8_t>(clampf(52.0f - wispAmt * 20.0f + lit * 18.0f, 22.0f, 96.0f));
        const uint8_t wg    = static_cast<uint8_t>(clampf(44.0f - wispAmt * 18.0f + lit * 20.0f, 20.0f, 92.0f));
        const uint8_t wb    = static_cast<uint8_t>(clampf(40.0f - wispAmt * 14.0f + lit * 24.0f, 20.0f, 96.0f));

        // 卷曲侧 1 根细微翘起纤维
        const int32_t px1 = static_cast<int32_t>(roundf(tipCx)) + dir * 2;
        if (px1 >= 0 && px1 < dstW && ty >= 1 && ty < dstH - 1) {
            frameBuf[static_cast<uint32_t>(ty + 1) * static_cast<uint32_t>(dstW) + static_cast<uint32_t>(px1)] =
                alphaBlend565(frameBuf[static_cast<uint32_t>(ty + 1) * static_cast<uint32_t>(dstW) + static_cast<uint32_t>(px1)],
                              wr, wg, wb, static_cast<uint8_t>(wispAmt * 175.0f), byteSwap);
            const int32_t px2 = px1 + dir;
            if (px2 >= 0 && px2 < dstW) {
                frameBuf[static_cast<uint32_t>(ty) * static_cast<uint32_t>(dstW) + static_cast<uint32_t>(px2)] =
                    alphaBlend565(frameBuf[static_cast<uint32_t>(ty) * static_cast<uint32_t>(dstW) + static_cast<uint32_t>(px2)],
                                  wr, wg, wb, static_cast<uint8_t>(wispAmt * 125.0f), byteSwap);
            }
        }
        // 炭化后期在对侧下方增加第 2 根极小断裂翘丝
        if (charProg > 0.55f) {
            const int32_t px3 = static_cast<int32_t>(roundf(tipCx)) - dir * 2;
            const int32_t py3 = ty + 2;
            if (px3 >= 0 && px3 < dstW && py3 >= 0 && py3 < dstH) {
                frameBuf[static_cast<uint32_t>(py3) * static_cast<uint32_t>(dstW) + static_cast<uint32_t>(px3)] =
                    alphaBlend565(frameBuf[static_cast<uint32_t>(py3) * static_cast<uint32_t>(dstW) + static_cast<uint32_t>(px3)],
                                  wr, wg, wb, static_cast<uint8_t>(wispAmt * 130.0f), byteSwap);
            }
        }
    }
}

void SpiritBurnerScene::drawBlueFlameRoot(M5Canvas& canvas, bool byteSwap) const {
    if (flameIntensity_ < 0.12f) return;
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t w = canvas.width();
    const int32_t h = canvas.height();
    if (frameBuf == nullptr) return;

    // 实验室酒精灯标志性的高亮蓝紫根部光环（D3：微随棉芯顶端卷曲紧密贴合，无缝隙）
    const int32_t cx = static_cast<int32_t>(roundf(kBottleCx + wick_.curlAmount * 0.65f));
    const int32_t cy = 117;
    const float amp = clampf(firelight_.intensity, 0.0f, 1.0f);
    for (int32_t dy = -6; dy <= 5; ++dy) {
        const int32_t py = cy + dy;
        if (py < 0 || py >= h) continue;
        uint16_t* row = frameBuf + static_cast<uint32_t>(py) * static_cast<uint32_t>(w);
        for (int32_t dx = -8; dx <= 8; ++dx) {
            const int32_t px = cx + dx;
            if (px < 0 || px >= w) continue;
            const float d2 = (static_cast<float>(dx * dx) / 64.0f) + (static_cast<float>(dy * dy) / 36.0f);
            if (d2 >= 1.0f) continue;
            const float fall = (1.0f - d2) * amp;
            row[px] = addBlend565(row[px],
                                  static_cast<uint8_t>(fall * 36.0f),
                                  static_cast<uint8_t>(fall * 112.0f),
                                  static_cast<uint8_t>(fall * 235.0f),
                                  byteSwap);
        }
    }
}

void SpiritBurnerScene::drawGlassCap(M5Canvas& canvas, bool byteSwap) const {
    if (capProgress_ >= 0.99f) {
        return;
    }

    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t dstW = canvas.width();
    const int32_t dstH = canvas.height();
    if (frameBuf == nullptr || dstW <= 0 || dstH <= 0) {
        return;
    }

    // 盖帽沿右上方优雅弧线掀开/盖下，并随进度自然旋转倾翻（capProgress=0 时严密回正扣合）
    const float p = clampf(capProgress_, 0.0f, 1.0f);
    const float liftP = clampf(p / 0.22f, 0.0f, 1.0f);
    const float swingP = clampf((p - 0.10f) / 0.90f, 0.0f, 1.0f);
    const float swingEase = swingP * swingP * (3.0f - 2.0f * swingP);

    const float cx = kBottleCx + swingEase * 68.0f;
    const float botY = 136.0f - liftP * 10.0f - sinf(swingEase * 1.25f) * 58.0f;
    const float angle = swingEase * 0.74f; // 掀开时顺时针自然外翻约 42°
    const float cosA = cosf(angle);
    const float sinA = sinf(angle);

    const float capH = 26.0f;
    const float pivotY = botY - capH * 0.45f; // 围绕灯帽中部质心旋转
    const float baseHalfW = 14.2f;

    const int32_t yStart = static_cast<int32_t>(floorf(pivotY - 26.0f));
    const int32_t yEnd   = static_cast<int32_t>(ceilf(pivotY + 22.0f));
    const int32_t xStart = static_cast<int32_t>(floorf(cx - 26.0f));
    const int32_t xEnd   = static_cast<int32_t>(ceilf(cx + 26.0f));

    const float lit = clampf(firelight_.intensity * 0.45f + 0.35f, 0.25f, 1.0f);
    const float localTopY = -capH * 0.55f;
    const float localBotY =  capH * 0.45f;

    // 1. 透明玻璃灯帽主体与边缘折射（基于质心逆旋转采样，保持亚像素柔边与玻璃高光）
    for (int32_t y = yStart; y <= yEnd; ++y) {
        if (y < 0 || y >= dstH) continue;
        uint16_t* row = frameBuf + static_cast<uint32_t>(y) * static_cast<uint32_t>(dstW);
        const float wy = static_cast<float>(y) - pivotY;

        for (int32_t x = xStart; x <= xEnd; ++x) {
            if (x < 0 || x >= dstW) continue;
            const float wx = static_cast<float>(x) - cx;

            // 逆旋转至灯帽局部坐标系
            const float lx =  wx * cosA + wy * sinA;
            const float ly = -wx * sinA + wy * cosA;

            float hw = 0.0f;
            if (ly >= localTopY && ly <= localBotY) {
                const float u = (ly - localTopY) / capH; // 0=拱顶, 1=帽口
                hw = (u < 0.32f)
                         ? (baseHalfW * sqrtf(clampf(u / 0.32f, 0.0f, 1.0f)) * 0.88f)
                         : (baseHalfW * (0.88f + 0.12f * ((u - 0.32f) / 0.68f)));
            } else if (ly >= localTopY - 5.2f && ly < localTopY) {
                // 顶部小玻璃圆钮
                const float ku = (ly - (localTopY - 2.6f)) / 2.8f;
                hw = 3.8f * sqrtf(clampf(1.0f - ku * ku, 0.0f, 1.0f));
            }

            if (hw <= 0.6f) continue;

            const float absDx = fabsf(lx);
            const float cov = clampf(hw - absDx + 0.55f, 0.0f, 1.0f);
            if (cov <= 0.04f) continue;

            const float nx = clampf(lx / hw, -1.0f, 1.0f);
            const float rim = clampf((fabsf(nx) - 0.72f) / 0.28f, 0.0f, 1.0f);
            const bool isLip = (ly >= localBotY - 1.5f);

            float alpha = cov * (0.28f + rim * 0.42f + (isLip ? 0.22f : 0.0f));
            float cr = 112.0f + rim * 64.0f + lit * 22.0f;
            float cg = 148.0f + rim * 66.0f + lit * 26.0f;
            float cb = 166.0f + rim * 68.0f + lit * 30.0f;

            // 左侧主高光弧线
            if (nx > -0.78f && nx < -0.44f && ly > localTopY + 2.0f && ly < localBotY - 3.0f) {
                alpha = clampf(alpha + 0.26f, 0.0f, 0.92f);
                cr += 52.0f;
                cg += 58.0f;
                cb += 62.0f;
            }

            row[x] = alphaBlend565(row[x],
                                   static_cast<uint8_t>(clampf(cr, 0.0f, 245.0f)),
                                   static_cast<uint8_t>(clampf(cg, 0.0f, 252.0f)),
                                   static_cast<uint8_t>(clampf(cb, 0.0f, 255.0f)),
                                   static_cast<uint8_t>(clampf(alpha, 0.0f, 0.92f) * 255.0f),
                                   byteSwap);
        }
    }
}

void SpiritBurnerScene::render(SceneContext& ctx) {
    if (ctx.engine == nullptr || ctx.canvas == nullptr) return;
    M5Canvas& canvas = *ctx.canvas;
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const uint16_t dstW = static_cast<uint16_t>(canvas.width());
    const uint16_t dstH = static_cast<uint16_t>(canvas.height());
    if (frameBuf == nullptr || dstW == 0u || dstH == 0u) return;

    const bool byteSwapped = ctx.engine->palette().byteSwap();
    const float bgLit = clampf(firelight_.intensity * firelight_.flicker, 0.0f, 1.12f);

    // 清爽深冷黑背景（D3：与共享 firelight_ 同源同步的微弱冷蓝环境微光，克制不抢主体）
    canvas.fillSprite(TFT_BLACK);
    if (bgLit > 0.04f) {
        const int32_t gx = static_cast<int32_t>(kBottleCx + firelight_.dirX * 16.0f);
        const int32_t gy = static_cast<int32_t>(96.0f + buoyY_ * 14.0f);
        for (int32_t y = 30; y < 160 && y < dstH; ++y) {
            uint16_t* row = frameBuf + static_cast<uint32_t>(y) * dstW;
            const float dy = static_cast<float>(y - gy) / 62.0f;
            const float dy2 = dy * dy;
            if (dy2 >= 1.0f) continue;
            for (int32_t x = 10; x < dstW - 10; ++x) {
                const float dx = static_cast<float>(x - gx) / 50.0f;
                const float d2 = dx * dx + dy2;
                if (d2 >= 1.0f) continue;
                const float w = (1.0f - d2) * (1.0f - d2) * bgLit;
                row[x] = addBlend565(row[x],
                                     static_cast<uint8_t>(w * 6.0f),
                                     static_cast<uint8_t>(w * 20.0f),
                                     static_cast<uint8_t>(w * 54.0f),
                                     byteSwapped);
            }
        }
    }

    // Phase 6A-Polish D1 统一遮挡层次顺序：
    // 1. 背景（上方已完成）
    // 2. 玻璃内腔微弱透明折射
    // 3. 瓶内编织棉绳（浸润与干燥段）
    // 4. 酒精主体与弯月面（棉绳穿过液面：液面以下自然透出液体折射，弯月面优雅横跨在棉绳前方）
    // 5. 玻璃内侧轮廓
    // 6. 玻璃外侧轮廓、壁厚、厚底折射及非连续局部高光
    // 7. 扣合在玻璃瓶口外沿的深灰金属灯芯座与露出棉芯
    // 8. 蓝焰与烟雾（根部无缝接在棉芯顶端，不覆盖下方玻璃前侧高光）
    drawGlassInteriorTint(canvas, byteSwapped);
    drawBottleWickRope(canvas, byteSwapped);
    drawAlcoholLiquid(canvas, byteSwapped);
    drawGlassInnerWall(canvas, byteSwapped);
    drawGlassOuterWallAndHighlights(canvas, byteSwapped);
    drawMetalCollarAndWick(canvas, byteSwapped);
    ignitionSmoke_.draw(canvas, byteSwapped);

    if (state_ != SpiritState::CAPPED && state_ != SpiritState::UNCAP_IDLE && state_ != SpiritState::OPENING) {
        ctx.engine->renderWithBackLayer(frameBuf, dstW, dstH, 0u);
        drawBlueFlameRoot(canvas, byteSwapped);
    }
    afterSmoke_.draw(canvas, byteSwapped);
    drawGlassCap(canvas, byteSwapped);
}

} // namespace scene
