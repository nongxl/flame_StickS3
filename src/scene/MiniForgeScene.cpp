#include "MiniForgeScene.h"
#include "../config.h"
#include "../flame/FlameEngine.h"
#include "../flame/FlamePalette.h"
#include "../flame/VelocityField.h"
#include "../interaction/AmbientSoundAnalyzer.h"
#include "../atmosphere/FireBreathingController.h"
#include "../atmosphere/FireLightingSystem.h"
#include "../audio/SoundEffectPlayer.h"
#include <Arduino.h>
#include <math.h>
#include <string.h>

namespace scene {

namespace {

// 场景核心几何常量（240x135 横屏：工作台压低，为上方留出充足的挥锤弧线空间）
constexpr float    kAnvilFaceY         = 94.0f;
constexpr float    kWorkpieceTopY      = 88.0f;
constexpr float    kWorkpieceCenterX   = 122.0f;
constexpr int32_t  kWorkpieceLeftX     = 96;
constexpr int32_t  kWorkpieceRightX    = 148;

// 铁锤刚体半圆弧挥动枢轴与臂长（以右侧握柄枢轴为圆心，绕枢轴大弧度挥锤）
constexpr float    kHammerPivotX       = 196.0f;
constexpr float    kHammerPivotY       = 84.0f;
constexpr float    kHammerArmLen       = 74.0f;

// 铁锤圆弧角度（弧度：0=水平向左，正值=向上大弧度抬起，负微角=精准压实工件顶面 y=88）
constexpr float    kImpactAngleRad     = -0.054f; // head ≈ (122.1, 88.0)
constexpr float    kIdleAngleRad       = 0.56f;   // 约 32° 悬停待机
constexpr float    kWindupAngleRad     = 1.32f;   // 约 76° 高举蓄力（近 80° 大弧线！）
constexpr float    kReboundAngleRad    = 0.34f;   // 约 19.5° 撞击小幅回弹

// 铁锤状态机时间参数（毫秒）
constexpr uint32_t kWindupMs           = 115u;
constexpr uint32_t kDownstrokeMs       = 105u;
constexpr uint32_t kImpactFreezeMs     = 55u;
constexpr uint32_t kReboundMs          = 125u;
constexpr uint32_t kRecoverMs          = 210u;

inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

inline float smoothstep01(float t) {
    t = clampf(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return lgfx::color565(r, g, b);
}

// 根据圆弧角与枢轴计算刚体锤头底面中心坐标
inline void evalHammerArcPos(float theta, float strikeOffsetX, float& outX, float& outY) {
    const float pivotX = kHammerPivotX + strikeOffsetX;
    outX = pivotX - kHammerArmLen * cosf(theta);
    outY = kHammerPivotY - kHammerArmLen * sinf(theta);
}

// 绕给定枢轴旋转局部点，用于绘制铁锤头与木柄
inline void rotatePoint(float cx, float cy, float cosA, float sinA,
                        float lx, float ly, int32_t& outX, int32_t& outY) {
    const float wx = cx + lx * cosA - ly * sinA;
    const float wy = cy + lx * sinA + ly * cosA;
    outX = static_cast<int32_t>(lroundf(wx));
    outY = static_cast<int32_t>(lroundf(wy));
}

// 绘制旋转四边形（由 2 个三角形无缝拼合）
inline void fillRotatedQuad(M5Canvas& canvas, float cx, float cy, float cosA, float sinA,
                            float x0, float y0, float x1, float y1,
                            float x2, float y2, float x3, float y3,
                            uint16_t color) {
    int32_t px0, py0, px1, py1, px2, py2, px3, py3;
    rotatePoint(cx, cy, cosA, sinA, x0, y0, px0, py0);
    rotatePoint(cx, cy, cosA, sinA, x1, y1, px1, py1);
    rotatePoint(cx, cy, cosA, sinA, x2, y2, px2, py2);
    rotatePoint(cx, cy, cosA, sinA, x3, y3, px3, py3);
    canvas.fillTriangle(px0, py0, px1, py1, px2, py2, color);
    canvas.fillTriangle(px0, py0, px2, py2, px3, py3, color);
}

} // namespace

MiniForgeScene::MiniForgeScene()
    : baseFlameCfg_(flame::FlameConfig::makeFireplace()),
      bedGlowLevel_(0.55f),
      shakeTimerSec_(0.0f),
      shakeAmpPx_(0.0f),
      anvilRecoilY_(0.0f),
      impactLightBoost_(0.0f),
      glowPhaseQ8_(0),
      rngState_(0xF026E6B5u),
      initialized_(false),
      gravX_(0.0f),
      gravY_(1.0f),
      buoyX_(0.0f),
      buoyY_(-1.0f) {
    memset(coals_, 0, sizeof(coals_));
    memset(&workpiece_, 0, sizeof(workpiece_));
    memset(&hammer_, 0, sizeof(hammer_));
    memset(sparks_, 0, sizeof(sparks_));

    // 低矮紧凑的底部锻造炉火参数：贴炭跳动，烘托铁砧底部，绝不遮挡上方挥锤空间
    baseFlameCfg_.velocity.upwardSpeed  = 155;
    baseFlameCfg_.velocity.swayAmpX     = 40;
    baseFlameCfg_.field.coolingDecay    = 24;
    baseFlameCfg_.field.coolingLinear   = 860;
    baseFlameCfg_.field.topCoolingExtra = 1900;
}

uint32_t MiniForgeScene::nextRand() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return x;
}

float MiniForgeScene::randFloat(float lo, float hi) {
    const float t = static_cast<float>(nextRand() & 0xFFFFu) / 65535.0f;
    return lo + (hi - lo) * t;
}

void MiniForgeScene::initCoals() {
    // 底部开放式锻造炉膛内的 18 块不规则炭块（紧凑压低在 y=120..131）
    for (size_t i = 0; i < kCoalCount; ++i) {
        ForgeCoal& c = coals_[i];
        const float u = static_cast<float>(i) / static_cast<float>(kCoalCount - 1u);
        const float arch = 1.0f - 4.0f * (u - 0.5f) * (u - 0.5f);
        const bool upperRow = (i % 3u == 1u);

        c.x            = 30.0f + u * 180.0f + randFloat(-4.0f, 4.0f);
        c.y            = (upperRow ? 122.0f : 128.0f) - arch * 3.5f + randFloat(-2.0f, 2.0f);
        c.rx           = randFloat(7.0f, 11.5f);
        c.ry           = randFloat(3.8f, 5.8f);
        c.angle        = randFloat(-0.4f, 0.4f);
        c.baseTemp     = clampf(0.36f + arch * 0.48f + randFloat(-0.08f, 0.08f), 0.22f, 0.90f);
        c.temperature  = c.baseTemp;
        c.glowLevel    = clampf((c.temperature - 0.14f) / 0.82f, 0.0f, 1.0f);
        c.charProgress = randFloat(0.68f, 0.96f);
        c.seed         = nextRand();
    }
}

void MiniForgeScene::initWorkpiece() {
    workpiece_.coreTemp       = 0.48f;
    workpiece_.localHeatBoost = 0.0f;
    workpiece_.impactFlash    = 0.0f;
    workpiece_.indentDepth    = 0.0f;
    workpiece_.strikeOffsetX  = 0.0f;
    workpiece_.strikeCount    = 0u;
    workpiece_.forgeProgress  = 0.0f;
    workpiece_.thermalState   = classifyThermalState(workpiece_.coreTemp);
}

void MiniForgeScene::initHammer() {
    hammer_.state              = HammerState::IDLE;
    hammer_.stateElapsedMs     = 0u;
    hammer_.impactEventPending = false;
    hammer_.queuedStrike       = false;
    hammer_.angleRad           = kIdleAngleRad;
    hammer_.downstrokeProgress = 0.0f;
    hammer_.idleBobPhase       = 0.0f;
    evalHammerArcPos(hammer_.angleRad, 0.0f, hammer_.headX, hammer_.headY);
}

void MiniForgeScene::resetSparks() {
    memset(sparks_, 0, sizeof(sparks_));
}

WorkpieceThermalState MiniForgeScene::classifyThermalState(float temp) {
    if (temp < 0.25f) return WorkpieceThermalState::COLD;
    if (temp < 0.52f) return WorkpieceThermalState::HEATING;
    if (temp < 0.78f) return WorkpieceThermalState::HOT;
    return WorkpieceThermalState::VERY_HOT;
}

void MiniForgeScene::enter(SceneContext& ctx) {
    if (ctx.engine != nullptr) {
        ctx.engine->init(FLAME_SIM_W_L, FLAME_SIM_H_L, baseFlameCfg_);
        ctx.engine->palette().loadForge();
        ctx.engine->clear();
    }
    if (ctx.breathing != nullptr) {
        ctx.breathing->setProfile(atmosphere::BreathProfile::FIREPLACE);
    }
    if (ctx.lighting != nullptr) {
        ctx.lighting->configure(atmosphere::LightingProfile::FIREPLACE,
                                atmosphere::AtmosphereParams::makeFireplace());
    }

    if (!initialized_) {
        heatSources_.loadDefaultLayout();
        initCoals();
        initWorkpiece();
        initHammer();
        resetSparks();
        initialized_ = true;
    } else {
        initHammer();
        resetSparks();
        shakeTimerSec_    = 0.0f;
        shakeAmpPx_       = 0.0f;
        anvilRecoilY_     = 0.0f;
        impactLightBoost_ = 0.0f;
    }
}

void MiniForgeScene::exit(SceneContext& ctx) {
    (void)ctx;
}

void MiniForgeScene::onOrientationChanged(SceneContext& ctx, uint16_t width, uint16_t height) {
    (void)width;
    (void)height;
    enter(ctx);
}

void MiniForgeScene::onBtnAClick(SceneContext& ctx) {
    (void)ctx;
    // BtnA 专用于触发铁锤大弧度锤击（防重叠：进行中最多缓冲 1 次下一次锤击）
    if (hammer_.state == HammerState::IDLE) {
        hammer_.state          = HammerState::WINDUP;
        hammer_.stateElapsedMs = 0u;
        hammer_.queuedStrike   = false;
    } else {
        hammer_.queuedStrike   = true;
    }
}

void MiniForgeScene::onBtnBHold(SceneContext& ctx) {
    (void)ctx;
    // 长按 BtnB：换上一块全新粗糙铁坯，重新开始锻打演化
    initWorkpiece();
    workpiece_.impactFlash = 0.25f;
}

void MiniForgeScene::updateCoals(float dtSec, uint32_t dtMs, float& outCenterHeat) {
    glowPhaseQ8_ += static_cast<int32_t>((46u * dtMs) / 1000u);
    if (glowPhaseQ8_ >= (1 << 20)) glowPhaseQ8_ -= (1 << 20);

    float centerSum = 0.0f;
    uint8_t centerCnt = 0u;
    float allGlowSum = 0.0f;

    for (size_t i = 0; i < kCoalCount; ++i) {
        ForgeCoal& c = coals_[i];
        const int32_t n = flame::VelocityField::sampleSmoothNoise2D(
            glowPhaseQ8_ + static_cast<int32_t>(i * 37u),
            static_cast<int32_t>(c.seed & 0xFFu),
            1709u + i * 23u
        );
        const float wave = (static_cast<float>(n) / 256.0f) * 0.13f;
        const float targetT = clampf(c.baseTemp + wave, 0.16f, 0.94f);
        const float tau = (targetT > c.temperature) ? 0.80f : 1.75f;
        c.temperature += (targetT - c.temperature) * (dtSec / (tau + dtSec));
        c.glowLevel    = clampf((c.temperature - 0.14f) / 0.82f, 0.0f, 1.0f);

        allGlowSum += c.glowLevel;
        if (c.x >= 76.0f && c.x <= 168.0f) {
            centerSum += c.temperature;
            ++centerCnt;
        }
    }

    bedGlowLevel_ = allGlowSum / static_cast<float>(kCoalCount);
    outCenterHeat = (centerCnt > 0u) ? (centerSum / static_cast<float>(centerCnt)) : 0.62f;
}

void MiniForgeScene::updateWorkpiece(float dtSec, float centerCoalHeat) {
    const float targetBase = clampf(0.18f + centerCoalHeat * 0.86f, 0.35f, 0.84f);
    const float tau = (targetBase > workpiece_.coreTemp) ? 5.2f : 9.5f;
    workpiece_.coreTemp += (targetBase - workpiece_.coreTemp) * (dtSec / (tau + dtSec));

    workpiece_.impactFlash    = clampf(workpiece_.impactFlash - dtSec * 6.0f, 0.0f, 1.0f);
    workpiece_.localHeatBoost = clampf(workpiece_.localHeatBoost - dtSec * 0.09f, 0.0f, 0.35f);
    workpiece_.indentDepth    = clampf(workpiece_.indentDepth - dtSec * 0.22f, 0.0f, 1.8f);

    const float effectiveTemp = clampf(workpiece_.coreTemp + workpiece_.localHeatBoost, 0.0f, 1.0f);
    workpiece_.thermalState = classifyThermalState(effectiveTemp);
}

void MiniForgeScene::updateHammer(uint32_t dtMs) {
    const float dtSec = static_cast<float>(dtMs) / 1000.0f;
    hammer_.impactEventPending = false;
    hammer_.downstrokeProgress = 0.0f;
    hammer_.stateElapsedMs += dtMs;

    switch (hammer_.state) {
        case HammerState::IDLE: {
            hammer_.idleBobPhase += dtSec * 2.1f;
            if (hammer_.idleBobPhase > 6.2831853f) hammer_.idleBobPhase -= 6.2831853f;
            hammer_.angleRad = kIdleAngleRad + sinf(hammer_.idleBobPhase) * 0.018f;
            evalHammerArcPos(hammer_.angleRad, 0.0f, hammer_.headX, hammer_.headY);

            if (hammer_.queuedStrike) {
                hammer_.state          = HammerState::WINDUP;
                hammer_.stateElapsedMs = 0u;
                hammer_.queuedStrike   = false;
            }
            break;
        }

        case HammerState::WINDUP: {
            const float t = clampf(static_cast<float>(hammer_.stateElapsedMs) / static_cast<float>(kWindupMs), 0.0f, 1.0f);
            // 蓄力高举：快起渐缓（easeOutCubic），沿半圆弧高举至约 76° 积蓄势能
            const float p = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
            hammer_.angleRad = lerpf(kIdleAngleRad, kWindupAngleRad, p);
            evalHammerArcPos(hammer_.angleRad, 0.0f, hammer_.headX, hammer_.headY);

            if (hammer_.stateElapsedMs >= kWindupMs) {
                hammer_.state          = HammerState::DOWNSTROKE;
                hammer_.stateElapsedMs = 0u;
                workpiece_.strikeOffsetX = randFloat(-2.5f, 2.5f);
            }
            break;
        }

        case HammerState::DOWNSTROKE: {
            const float t = clampf(static_cast<float>(hammer_.stateElapsedMs) / static_cast<float>(kDownstrokeMs), 0.0f, 1.0f);
            // 非线性角加速甩落：t^2.8，沿 ~102px 半圆弧爆发砸下，极具速度与重量冲击感
            const float p = powf(t, 2.8f);
            hammer_.downstrokeProgress = t;
            hammer_.angleRad = lerpf(kWindupAngleRad, kImpactAngleRad, p);
            evalHammerArcPos(hammer_.angleRad, workpiece_.strikeOffsetX * p, hammer_.headX, hammer_.headY);

            if (hammer_.stateElapsedMs >= kDownstrokeMs) {
                hammer_.state              = HammerState::IMPACT;
                hammer_.stateElapsedMs     = 0u;
                hammer_.angleRad           = kImpactAngleRad;
                hammer_.downstrokeProgress = 0.0f;
                evalHammerArcPos(kImpactAngleRad, workpiece_.strikeOffsetX, hammer_.headX, hammer_.headY);
                hammer_.impactEventPending = true;
            }
            break;
        }

        case HammerState::IMPACT: {
            // 撞击瞬间短暂停顿定格，强化金属碰撞厚重感
            hammer_.angleRad = kImpactAngleRad;
            evalHammerArcPos(kImpactAngleRad, workpiece_.strikeOffsetX, hammer_.headX, hammer_.headY);
            hammer_.headY += anvilRecoilY_ * 0.75f;

            if (hammer_.stateElapsedMs >= kImpactFreezeMs) {
                hammer_.state          = HammerState::REBOUND;
                hammer_.stateElapsedMs = 0u;
            }
            break;
        }

        case HammerState::REBOUND: {
            const float t = clampf(static_cast<float>(hammer_.stateElapsedMs) / static_cast<float>(kReboundMs), 0.0f, 1.0f);
            // 沿同一圆弧快速小幅弹起（高度远小于蓄力下落弧度）
            const float p = 1.0f - powf(1.0f - t, 2.3f);
            hammer_.angleRad = lerpf(kImpactAngleRad, kReboundAngleRad, p);
            evalHammerArcPos(hammer_.angleRad, workpiece_.strikeOffsetX * (1.0f - p), hammer_.headX, hammer_.headY);

            if (hammer_.stateElapsedMs >= kReboundMs) {
                hammer_.state          = HammerState::RECOVERING;
                hammer_.stateElapsedMs = 0u;
            }
            break;
        }

        case HammerState::RECOVERING: {
            const float t = clampf(static_cast<float>(hammer_.stateElapsedMs) / static_cast<float>(kRecoverMs), 0.0f, 1.0f);
            const float p = smoothstep01(t);
            hammer_.angleRad = lerpf(kReboundAngleRad, kIdleAngleRad, p);
            evalHammerArcPos(hammer_.angleRad, 0.0f, hammer_.headX, hammer_.headY);

            if (hammer_.stateElapsedMs >= kRecoverMs) {
                hammer_.state          = HammerState::IDLE;
                hammer_.stateElapsedMs = 0u;
                hammer_.idleBobPhase   = 0.0f;
                if (hammer_.queuedStrike) {
                    hammer_.state        = HammerState::WINDUP;
                    hammer_.queuedStrike = false;
                }
            }
            break;
        }
    }
}

void MiniForgeScene::triggerHammerImpact(SceneContext& ctx) {
    const float contactX = kWorkpieceCenterX + workpiece_.strikeOffsetX;
    const float contactY = kWorkpieceTopY + 1.0f;

    // 1. 仅在撞击瞬间于接触点集中迸发锻造火星
    spawnImpactSparks(contactX, contactY);

    // 2. 播放清脆金属打铁泛音音效
    if (ctx.sfx != nullptr) {
        ctx.sfx->play(audio::SoundEffect::ANVIL_CLANG, 0.96f);
    }

    // 3. 工件局部提亮、轻微升温、克制微凹与长期锻打轮廓演化（约 18 锤成型刀坯）
    workpiece_.impactFlash    = 1.0f;
    workpiece_.localHeatBoost = clampf(workpiece_.localHeatBoost + 0.14f, 0.0f, 0.28f);
    workpiece_.indentDepth    = clampf(workpiece_.indentDepth + 0.70f, 0.0f, 1.8f);
    if (workpiece_.strikeCount < 60000u) {
        ++workpiece_.strikeCount;
    }
    workpiece_.forgeProgress  = clampf(workpiece_.forgeProgress + 0.055f, 0.0f, 1.0f);

    // 4. 克制但有力的微震与铁砧沉重回弹（振幅 <= 1.75px，时长 ~95ms）
    shakeTimerSec_    = 0.095f;
    shakeAmpPx_       = 1.75f;
    anvilRecoilY_     = 1.50f;
    impactLightBoost_ = 0.30f;
}

void MiniForgeScene::spawnImpactSparks(float contactX, float contactY) {
    // 每次撞击生成 24..30 颗不对称定向火星（固定容量 32，池满回收最弱槽位）
    const size_t burstCount = 24u + static_cast<size_t>(nextRand() % 7u);

    for (size_t n = 0; n < burstCount; ++n) {
        size_t slot = kMaxForgeSparks;
        float worstScore = 1e9f;
        for (size_t i = 0; i < kMaxForgeSparks; ++i) {
            if (!sparks_[i].active) {
                slot = i;
                break;
            }
            const float rem = (sparks_[i].maxLifeMs > sparks_[i].lifeMs)
                                  ? static_cast<float>(sparks_[i].maxLifeMs - sparks_[i].lifeMs)
                                  : 0.0f;
            const float score = rem * sparks_[i].brightness;
            if (score < worstScore) {
                worstScore = score;
                slot = i;
            }
        }
        if (slot >= kMaxForgeSparks) continue;

        ForgeSpark& s = sparks_[slot];

        const uint32_t bucket = nextRand() % 100u;
        float vx = 0.0f;
        float vy = 0.0f;
        uint32_t maxLife = 380u;
        bool trail = false;

        if (bucket < 30u) {
            // 左上飞溅组（借上方开阔空间划出漂亮高抛物线）
            vx      = randFloat(-155.0f, -40.0f);
            vy      = randFloat(-145.0f, -52.0f);
            maxLife = 300u + (nextRand() % 300u);
            trail   = (fabsf(vx) > 75.0f);
        } else if (bucket < 60u) {
            // 右上飞溅组
            vx      = randFloat(38.0f, 150.0f);
            vy      = randFloat(-142.0f, -48.0f);
            maxLife = 300u + (nextRand() % 300u);
            trail   = (fabsf(vx) > 75.0f);
        } else if (bucket < 76u) {
            // 近垂直弹射组
            vx      = randFloat(-36.0f, 36.0f);
            vy      = randFloat(-168.0f, -95.0f);
            maxLife = 350u + (nextRand() % 280u);
            trail   = true;
        } else {
            // 低角度沿砧面擦飞短火星
            const float dir = ((nextRand() & 1u) != 0u) ? 1.0f : -1.0f;
            vx      = dir * randFloat(82.0f, 185.0f);
            vy      = randFloat(-42.0f, -6.0f);
            maxLife = 210u + (nextRand() % 220u);
            trail   = true;
        }

        const float heatFactor = clampf(0.76f + workpiece_.coreTemp * 0.35f, 0.72f, 1.12f);

        s.x             = contactX + randFloat(-6.0f, 6.0f);
        s.y             = contactY + randFloat(-1.5f, 1.5f);
        s.prevX         = s.x;
        s.prevY         = s.y;
        s.vx            = vx * heatFactor;
        s.vy            = vy * heatFactor;
        s.lifeMs        = 0u;
        s.maxLifeMs     = maxLife;
        s.size          = ((nextRand() % 100u) < 30u) ? 2u : 1u;
        s.brightness    = clampf(randFloat(0.68f, 1.0f) * heatFactor, 0.60f, 1.0f);
        s.variationSeed = nextRand();
        s.hasTrail      = trail;
        s.active        = true;
    }
}

void MiniForgeScene::updateSparks(uint32_t dtMs, float dtSec, uint16_t screenW, uint16_t screenH) {
    const float gravityY = 240.0f;
    const float windAccX = buoyX_ * 78.0f;
    const float dragMul  = 1.0f / (1.0f + 1.50f * dtSec);

    const float maxX = static_cast<float>(screenW) + 4.0f;
    const float maxY = static_cast<float>(screenH) + 4.0f;

    for (size_t i = 0; i < kMaxForgeSparks; ++i) {
        ForgeSpark& s = sparks_[i];
        if (!s.active) continue;

        s.lifeMs += dtMs;
        if (s.lifeMs >= s.maxLifeMs) {
            s.active = false;
            continue;
        }

        s.prevX = s.x;
        s.prevY = s.y;

        s.vx = (s.vx + windAccX * dtSec) * dragMul;
        s.vy = (s.vy + gravityY * dtSec) * dragMul;

        s.x += s.vx * dtSec;
        s.y += s.vy * dtSec;

        // 擦过铁砧面时的轻微物理弹跳
        if (s.vy > 12.0f && s.y >= kAnvilFaceY && s.prevY < kAnvilFaceY &&
            s.x >= 58.0f && s.x <= 176.0f) {
            s.y  = kAnvilFaceY - 0.5f;
            s.vy = -s.vy * 0.34f;
            s.vx *= 0.78f;
        }

        if (s.x < -4.0f || s.x > maxX || s.y < -4.0f || s.y > maxY) {
            s.active = false;
        }
    }
}

void MiniForgeScene::update(SceneContext& ctx, uint32_t dtMs) {
    if (dtMs > 100u) dtMs = 100u;
    const float dtSec = static_cast<float>(dtMs) / 1000.0f;

    // 1. 复用共享 EnvironmentInput 重力/倾角（快速跟手）
    const float rx = ctx.imuReady ? ctx.gravityX : 0.0f;
    const float ry = ctx.imuReady ? ctx.gravityY : 1.0f;
    const float ga = dtSec / (0.022f + dtSec);
    gravX_ += (rx - gravX_) * ga;
    gravY_ += (ry - gravY_) * ga;
    const float gLen = sqrtf(gravX_ * gravX_ + gravY_ * gravY_);
    if (gLen > 0.22f) {
        buoyX_ = clampf(-gravX_ / gLen, -0.85f, 0.85f);
        buoyY_ = clampf(-gravY_ / gLen, -1.0f, 0.25f);
    } else {
        buoyX_ = 0.0f;
        buoyY_ = -0.85f;
    }

    // 2. 更新底部炭床与工件热态
    float centerCoalHeat = 0.62f;
    updateCoals(dtSec, dtMs, centerCoalHeat);
    updateWorkpiece(dtSec, centerCoalHeat);

    // 3. 更新铁锤半圆弧状态机并消费单次撞击事件
    updateHammer(dtMs);
    if (hammer_.impactEventPending) {
        triggerHammerImpact(ctx);
    }

    // 4. 更新微震、铁砧回弹与撞击局部增光衰减
    if (shakeTimerSec_ > 0.0f) {
        shakeTimerSec_ = clampf(shakeTimerSec_ - dtSec, 0.0f, 0.2f);
    }
    anvilRecoilY_     = clampf(anvilRecoilY_ - dtSec * 15.0f, 0.0f, 1.8f);
    impactLightBoost_ = clampf(impactLightBoost_ - dtSec * 2.4f, 0.0f, 0.35f);

    // 5. 更新锻造火星物理
    updateSparks(dtMs, dtSec, ctx.screenWidth, ctx.screenHeight);

    // 6. 更新底部贴炭低矮炉火（复用 FlameEngine）
    const float soundAct = (ctx.sound != nullptr) ? ctx.sound->activity() : 0.0f;
    atmosphere::FireBreathParams bp{};
    if (ctx.breathing != nullptr) {
        ctx.breathing->update(dtMs, interaction::FireMode::GENTLE, soundAct * 0.35f);
        bp = ctx.breathing->params();
    } else {
        bp.flameEnergy = bp.brightnessFactor = bp.heightFactor = bp.heatFactor = bp.glowFactor = 1.0f;
    }

    heatSources_.setGlobalScale(58u, 72u);
    heatSources_.update(dtMs, FLAME_SIM_W_L, FLAME_SIM_H_L);

    if (ctx.engine != nullptr) {
        flame::FlameConfig cfg = baseFlameCfg_;
        cfg.velocity.buoyancyDirXQ8 = static_cast<int16_t>(buoyX_ * 220.0f);
        cfg.velocity.buoyancyDirYQ8 = static_cast<int16_t>(buoyY_ * 256.0f);
        ctx.engine->setConfig(cfg);

        for (size_t i = 0; i < 3u && i < heatSources_.count(); ++i) {
            flame::HeatSource hs = heatSources_.runtime(i).currentSource;
            ctx.engine->injectHeat(hs);
        }
        ctx.engine->step(dtMs);
    }

    // 7. 复用 FireLightingSystem
    if (ctx.lighting != nullptr) {
        ctx.lighting->setBuoyancyTilt(buoyX_ * 0.7f, buoyY_);
        ctx.lighting->setDynamicOffsetPx(buoyX_ * 14.0f, (buoyY_ + 1.0f) * 8.0f);
        const float glowScale = clampf(0.58f + bedGlowLevel_ * 0.16f + impactLightBoost_ * 0.75f, 0.45f, 1.05f);
        ctx.lighting->setExternalScaleQ8(static_cast<uint16_t>(glowScale * 256.0f));
        const uint8_t hQ8 = static_cast<uint8_t>(clampf((0.54f + bedGlowLevel_ * 0.18f + impactLightBoost_ * 0.35f) * 255.0f, 40.0f, 225.0f));
        ctx.lighting->update(dtMs, bp, hQ8, hQ8, hQ8, hQ8);
    }

    // 8. 锻炉炭火低沉燃烧声（无木柴爆裂声；打铁时自动让路给清脆“叮叮”声）
    if (ctx.sfx != nullptr) {
        ctx.sfx->play(audio::SoundEffect::FORGE_AMBIENT, 0.65f);
    }
}

uint16_t MiniForgeScene::coalGlowColor(float glow) {
    const float g = clampf(glow, 0.0f, 1.0f);
    if (g < 0.25f) {
        return rgb565(static_cast<uint8_t>(26.0f + g * 240.0f), 8u, 5u);
    } else if (g < 0.70f) {
        const float t = (g - 0.25f) / 0.45f;
        return rgb565(static_cast<uint8_t>(86.0f + t * 158.0f),
                      static_cast<uint8_t>(10.0f + t * 62.0f), 4u);
    } else {
        const float t = (g - 0.70f) / 0.30f;
        return rgb565(255u,
                      static_cast<uint8_t>(72.0f + t * 114.0f),
                      static_cast<uint8_t>(6.0f + t * 24.0f));
    }
}

uint16_t MiniForgeScene::metalTempColor(float temp) {
    const float t = clampf(temp, 0.0f, 1.0f);
    if (t < 0.25f) {
        const float k = t / 0.25f;
        return rgb565(static_cast<uint8_t>(42.0f + k * 34.0f),
                      static_cast<uint8_t>(45.0f - k * 14.0f),
                      static_cast<uint8_t>(50.0f - k * 24.0f));
    } else if (t < 0.56f) {
        const float k = (t - 0.25f) / 0.31f;
        return rgb565(static_cast<uint8_t>(76.0f + k * 144.0f),
                      static_cast<uint8_t>(31.0f + k * 26.0f),
                      static_cast<uint8_t>(26.0f - k * 18.0f));
    } else if (t < 0.85f) {
        const float k = (t - 0.56f) / 0.29f;
        return rgb565(static_cast<uint8_t>(220.0f + k * 35.0f),
                      static_cast<uint8_t>(57.0f + k * 102.0f),
                      static_cast<uint8_t>(8.0f + k * 24.0f));
    } else {
        const float k = (t - 0.85f) / 0.15f;
        return rgb565(255u,
                      static_cast<uint8_t>(159.0f + k * 66.0f),
                      static_cast<uint8_t>(32.0f + k * 68.0f));
    }
}

uint16_t MiniForgeScene::sparkLifeColor(float lifeRatio, float brightness) {
    const float r = clampf(lifeRatio, 0.0f, 1.0f);
    const float b = clampf(brightness, 0.45f, 1.0f);
    float cr = 0.0f, cg = 0.0f, cb = 0.0f;

    if (r > 0.82f) {
        const float k = (r - 0.82f) / 0.18f;
        cr = 255.0f;
        cg = lerpf(218.0f, 248.0f, k);
        cb = lerpf(110.0f, 198.0f, k);
    } else if (r > 0.56f) {
        const float k = (r - 0.56f) / 0.26f;
        cr = 255.0f;
        cg = lerpf(154.0f, 218.0f, k);
        cb = lerpf(28.0f, 110.0f, k);
    } else if (r > 0.30f) {
        const float k = (r - 0.30f) / 0.26f;
        cr = lerpf(228.0f, 255.0f, k);
        cg = lerpf(68.0f, 154.0f, k);
        cb = lerpf(8.0f, 28.0f, k);
    } else {
        const float k = r / 0.30f;
        cr = lerpf(42.0f, 228.0f, k);
        cg = lerpf(10.0f, 68.0f, k);
        cb = lerpf(4.0f, 8.0f, k);
    }

    return rgb565(static_cast<uint8_t>(clampf(cr * b, 0.0f, 255.0f)),
                  static_cast<uint8_t>(clampf(cg * b, 0.0f, 255.0f)),
                  static_cast<uint8_t>(clampf(cb * b, 0.0f, 255.0f)));
}

void MiniForgeScene::drawForgeTrough(M5Canvas& canvas, float bedGlow) const {
    const uint16_t colIron = rgb565(26, 24, 28);
    const uint16_t colRim  = rgb565(static_cast<uint8_t>(56 + bedGlow * 48),
                                    static_cast<uint8_t>(34 + bedGlow * 22), 28);
    const uint16_t colGap  = coalGlowColor(clampf(0.40f + bedGlow * 0.44f, 0.0f, 0.90f));

    // 底部开放式锻造炉膛（紧凑压低至 y=116..135）
    canvas.fillRect(20, 120, 200, 15, colGap);

    canvas.fillTriangle(0, 114, 24, 120, 20, 135, colIron);
    canvas.fillRect(0, 114, 20, 21, colIron);
    canvas.fillTriangle(240, 114, 216, 120, 220, 135, colIron);
    canvas.fillRect(220, 114, 20, 21, colIron);
    canvas.fillRect(0, 130, 240, 5, colIron);

    canvas.drawLine(0, 114, 24, 120, colRim);
    canvas.drawLine(240, 114, 216, 120, colRim);
    canvas.drawFastHLine(20, 130, 200, colRim);
}

void MiniForgeScene::drawCoalBed(M5Canvas& canvas) const {
    for (size_t i = 0; i < kCoalCount; ++i) {
        const ForgeCoal& c = coals_[i];
        const int32_t cx = static_cast<int32_t>(c.x);
        const int32_t cy = static_cast<int32_t>(c.y);
        const int32_t rx = static_cast<int32_t>(c.rx);
        const int32_t ry = static_cast<int32_t>(c.ry);

        const uint16_t glowCol = coalGlowColor(c.glowLevel);
        const uint8_t darkBase = static_cast<uint8_t>(14.0f + (1.0f - c.charProgress) * 18.0f);
        const uint16_t crustCol = rgb565(
            static_cast<uint8_t>(clampf(darkBase + c.glowLevel * 62.0f, 12.0f, 104.0f)),
            static_cast<uint8_t>(clampf(darkBase * 0.65f + c.glowLevel * c.glowLevel * 20.0f, 8.0f, 40.0f)),
            9u
        );

        canvas.fillEllipse(cx, cy + 2, rx + 1, ry, glowCol);
        canvas.fillEllipse(cx, cy, rx, ry - 1, crustCol);
        const int32_t sx = ((c.seed & 1u) != 0u ? 1 : -1) * (rx / 2);
        canvas.fillTriangle(cx - rx, cy, cx + sx, cy - ry, cx + rx, cy, crustCol);

        if (c.glowLevel > 0.28f) {
            canvas.drawLine(cx - rx / 2, cy + 1, cx + rx / 3, cy - 1, glowCol);
        }
    }
}

void MiniForgeScene::drawAnvil(M5Canvas& canvas, float bedGlow, int32_t shakeX, int32_t shakeY) const {
    const int32_t ox = shakeX;
    const int32_t oy = shakeY + static_cast<int32_t>(lroundf(anvilRecoilY_));

    const uint16_t colDark    = rgb565(28, 30, 36);
    const uint16_t colBody    = rgb565(48, 52, 60);
    const uint16_t colFace    = rgb565(68, 72, 82);
    const uint16_t colEdgeHi  = rgb565(108, 114, 126);
    const uint16_t colWarmBot = rgb565(
        static_cast<uint8_t>(clampf(76.0f + bedGlow * 116.0f, 60.0f, 208.0f)),
        static_cast<uint8_t>(clampf(30.0f + bedGlow * 44.0f, 24.0f, 86.0f)),
        22u
    );
    const uint16_t colWarmMid = rgb565(
        static_cast<uint8_t>(clampf(54.0f + bedGlow * 58.0f, 44.0f, 132.0f)),
        static_cast<uint8_t>(clampf(34.0f + bedGlow * 24.0f, 28.0f, 66.0f)),
        30u
    );

    // 1. 铁砧两侧稳固短铸铁支架（坐落于开放式炉膛上方，整体压低）
    canvas.fillTriangle(84 + ox, 116 + oy, 94 + ox, 116 + oy, 68 + ox, 130 + oy, colDark);
    canvas.fillTriangle(84 + ox, 116 + oy, 68 + ox, 130 + oy, 58 + ox, 130 + oy, colDark);
    canvas.fillTriangle(152 + ox, 116 + oy, 162 + ox, 116 + oy, 188 + ox, 130 + oy, colDark);
    canvas.fillTriangle(152 + ox, 116 + oy, 188 + ox, 130 + oy, 178 + ox, 130 + oy, colDark);

    // 2. 左侧圆锥铁砧角（Horn：x=54..84, y=94..102）
    canvas.fillTriangle(54 + ox, 97 + oy, 84 + ox, 94 + oy, 84 + ox, 102 + oy, colBody);
    canvas.drawLine(54 + ox, 97 + oy, 84 + ox, 94 + oy, colEdgeHi);
    canvas.drawLine(55 + ox, 98 + oy, 84 + ox, 102 + oy, colWarmMid);

    // 3. 平坦厚实砧面（Face：x=84..166, y=94..100）与右侧砧跟（Heel）
    canvas.fillRect(84 + ox, 94 + oy, 82, 6, colFace);
    canvas.fillTriangle(166 + ox, 94 + oy, 178 + ox, 95 + oy, 166 + ox, 100 + oy, colBody);
    canvas.fillRect(166 + ox, 94 + oy, 8, 4, colFace);
    canvas.fillRect(162 + ox, 95 + oy, 4, 2, colDark);

    canvas.drawFastHLine(84 + ox, 94 + oy, 92, colEdgeHi);
    const uint16_t colFaceWarm = rgb565(
        static_cast<uint8_t>(clampf(110.0f + workpiece_.coreTemp * 95.0f + workpiece_.impactFlash * 50.0f, 80.0f, 255.0f)),
        static_cast<uint8_t>(clampf(74.0f + workpiece_.coreTemp * 36.0f + workpiece_.impactFlash * 40.0f, 60.0f, 165.0f)),
        static_cast<uint8_t>(clampf(66.0f - workpiece_.coreTemp * 24.0f, 28.0f, 70.0f))
    );
    canvas.drawFastHLine(94 + ox, 94 + oy, 56, colFaceWarm);
    canvas.drawFastHLine(84 + ox, 100 + oy, 82, colDark);

    // 4. 收腰砧身（Waist / Body：x=96..150, y=100..111）
    canvas.fillRect(96 + ox, 100 + oy, 54, 11, colBody);
    canvas.fillTriangle(86 + ox, 100 + oy, 96 + ox, 100 + oy, 96 + ox, 105 + oy, colDark);
    canvas.fillTriangle(162 + ox, 100 + oy, 150 + ox, 100 + oy, 150 + ox, 105 + oy, colDark);
    canvas.fillRect(96 + ox, 100 + oy, 8, 11, colDark);
    canvas.fillRect(142 + ox, 100 + oy, 8, 11, colDark);
    canvas.fillRect(102 + ox, 107 + oy, 42, 4, colWarmMid);

    // 5. 宽厚双层铁砧底座（Base：x=79..167, y=111..119）
    canvas.fillTriangle(86 + ox, 111 + oy, 96 + ox, 108 + oy, 96 + ox, 111 + oy, colBody);
    canvas.fillTriangle(160 + ox, 111 + oy, 150 + ox, 108 + oy, 150 + ox, 111 + oy, colBody);
    canvas.fillRect(85 + ox, 111 + oy, 76, 3, colBody);
    canvas.fillRect(79 + ox, 114 + oy, 88, 5, colDark);
    canvas.drawFastHLine(85 + ox, 111 + oy, 76, colFace);
    canvas.drawFastHLine(80 + ox, 118 + oy, 86, colWarmBot);
    canvas.drawFastHLine(84 + ox, 117 + oy, 78, colWarmMid);
}

void MiniForgeScene::drawWorkpiece(M5Canvas& canvas, int32_t shakeX, int32_t shakeY) const {
    const int32_t ox = shakeX;
    const int32_t oy = shakeY + static_cast<int32_t>(lroundf(anvilRecoilY_));
    const float   p  = clampf(workpiece_.forgeProgress, 0.0f, 1.0f);
    const float   hitCenterX = kWorkpieceCenterX + workpiece_.strikeOffsetX;

    // 连续锻打轮廓长期演化：从短厚粗糙铁坯 (100..144) 逐渐压薄延展为修长刀坯 (74..168)
    const int32_t leftX  = static_cast<int32_t>(lroundf(lerpf(100.0f, 74.0f, p)));
    const int32_t rightX = static_cast<int32_t>(lroundf(lerpf(144.0f, 168.0f, p)));
    const int32_t span   = (rightX > leftX) ? (rightX - leftX) : 1;

    for (int32_t x = leftX; x <= rightX; ++x) {
        const float u = static_cast<float>(x - leftX) / static_cast<float>(span); // 0=左端刀尖, 1=右端刀茎
        const float centerDist = fabsf(u - 0.5f) * 2.0f;

        // 局部热梯度：中央炽热，两端略暗（细长刀尖与刀茎略微偏暗更显真实热分布）
        const float gradProfile = clampf(1.0f - centerDist * centerDist * (0.36f + p * 0.14f), 0.45f, 1.0f);
        const float dHit = fabsf(static_cast<float>(x) - hitCenterX) / 13.0f;
        const float hitWeight = (dHit < 1.0f) ? (1.0f - dHit * dHit) : 0.0f;

        const float localT = clampf(
            workpiece_.coreTemp * gradProfile +
            workpiece_.localHeatBoost * (0.45f + 0.55f * hitWeight) +
            workpiece_.impactFlash * hitWeight * 0.28f,
            0.0f, 1.0f
        );

        // 1. 粗糙毛坯轮廓（厚约 7.5px，略带原始锻坯起伏）
        const float roughBump = sinf(u * 15.0f) * 0.45f * (1.0f - p);
        const float rawTop = kAnvilFaceY - 7.5f + roughBump;
        const float rawBot = kAnvilFaceY;

        // 2. 成型刀坯轮廓：左端锋利刀尖 (u<0.22) + 中段平直刀脊与刃口 + 右端细长刀茎 (u>0.76)
        float bladeTop = kAnvilFaceY - 5.2f;
        float bladeBot = kAnvilFaceY;
        float bevelBright = 0.0f;

        if (u < 0.22f) {
            // 刀尖：下刃线向上斜收成锋利尖端
            const float kt = 1.0f - u / 0.22f;
            bladeTop = kAnvilFaceY - 5.2f + kt * 0.6f;
            bladeBot = kAnvilFaceY - kt * kt * 3.8f;
            bevelBright = 0.14f;
        } else if (u < 0.76f) {
            // 刀身主刃段：平直刀脊 + 下缘斜刃面反光
            bladeTop = kAnvilFaceY - 5.2f;
            bladeBot = kAnvilFaceY;
            bevelBright = 0.12f;
        } else {
            // 刀茎 (Tang)：收窄的细长柄芯
            const float st = clampf((u - 0.76f) / 0.08f, 0.0f, 1.0f);
            bladeTop = kAnvilFaceY - lerpf(5.0f, 3.6f, st);
            bladeBot = kAnvilFaceY - lerpf(0.0f, 1.2f, st);
        }

        // 沿锻打进度 p 平滑插值轮廓，再叠加边缘倒角与锤击微凹
        float colTopF = lerpf(rawTop, bladeTop, p);
        float colBotF = lerpf(rawBot, bladeBot, p);

        if (x == leftX || x == rightX) {
            colTopF += 1.5f;
        } else if (x == leftX + 1 || x == rightX - 1) {
            colTopF += 0.6f;
        } else {
            colTopF += workpiece_.indentDepth * hitWeight * 0.85f;
        }

        const int32_t yTop = static_cast<int32_t>(lroundf(colTopF)) + oy;
        const int32_t yBot = static_cast<int32_t>(lroundf(colBotF)) + oy;
        const int32_t h    = yBot - yTop;
        if (h <= 1) continue;

        const uint16_t colHi   = metalTempColor(clampf(localT + 0.14f, 0.0f, 1.0f));
        const uint16_t colMain = metalTempColor(localT);
        const uint16_t colBot  = metalTempColor(clampf(localT - 0.14f + bevelBright * p, 0.0f, 1.0f));

        canvas.drawPixel(x + ox, yTop, colHi);
        if (h > 2) {
            canvas.drawFastVLine(x + ox, yTop + 1, h - 2, colMain);
        }
        canvas.drawPixel(x + ox, yBot - 1, colBot);
    }
}

void MiniForgeScene::drawImpactLocalGlow(M5Canvas& canvas, int32_t shakeX, int32_t shakeY) const {
    if (workpiece_.impactFlash <= 0.04f) return;

    const int32_t cx = static_cast<int32_t>(lroundf(kWorkpieceCenterX + workpiece_.strikeOffsetX)) + shakeX;
    const int32_t cy = static_cast<int32_t>(kWorkpieceTopY) + shakeY;
    const float   f  = workpiece_.impactFlash;

    const int32_t rOuter = static_cast<int32_t>(9.0f + f * 10.0f);
    const int32_t rInner = static_cast<int32_t>(3.0f + f * 4.5f);
    const uint16_t colOuter = rgb565(
        static_cast<uint8_t>(clampf(195.0f * f, 0.0f, 255.0f)),
        static_cast<uint8_t>(clampf(96.0f * f, 0.0f, 255.0f)),
        static_cast<uint8_t>(clampf(20.0f * f, 0.0f, 255.0f))
    );
    const uint16_t colInner = rgb565(
        255u,
        static_cast<uint8_t>(clampf(190.0f + 56.0f * f, 0.0f, 255.0f)),
        static_cast<uint8_t>(clampf(98.0f + 88.0f * f, 0.0f, 255.0f))
    );

    canvas.drawEllipse(cx, cy, rOuter, rOuter / 2 + 1, colOuter);
    canvas.fillEllipse(cx, cy, rInner, rInner / 2 + 1, colInner);
}

void MiniForgeScene::drawHammer(M5Canvas& canvas, float bedGlow, int32_t shakeX, int32_t shakeY) const {
    // 1. 高速下砸后半段绘制克制的圆弧速度线（强化半圆弧挥锤速度感，每帧随清屏自动消失）
    if (hammer_.state == HammerState::DOWNSTROKE && hammer_.downstrokeProgress > 0.35f) {
        const float streakAlpha = clampf((hammer_.downstrokeProgress - 0.35f) / 0.65f, 0.0f, 1.0f);
        const uint16_t colStreakOuter = rgb565(
            static_cast<uint8_t>(70.0f + 75.0f * streakAlpha),
            static_cast<uint8_t>(68.0f + 72.0f * streakAlpha),
            static_cast<uint8_t>(76.0f + 68.0f * streakAlpha)
        );
        const uint16_t colStreakInner = rgb565(
            static_cast<uint8_t>(48.0f + 54.0f * streakAlpha),
            static_cast<uint8_t>(44.0f + 46.0f * streakAlpha),
            static_cast<uint8_t>(46.0f + 40.0f * streakAlpha)
        );

        const float tailSpan = 0.22f + 0.34f * streakAlpha;
        const float aStart   = hammer_.angleRad + 0.04f;
        const float aEnd     = clampf(hammer_.angleRad + tailSpan, aStart, kWindupAngleRad);
        const int   segs     = 5;
        for (int s = 0; s < segs; ++s) {
            const float u0 = static_cast<float>(s) / static_cast<float>(segs);
            const float u1 = static_cast<float>(s + 1) / static_cast<float>(segs);
            const float th0 = lerpf(aStart, aEnd, u0);
            const float th1 = lerpf(aStart, aEnd, u1);

            const float rOut = kHammerArmLen + 6.0f;
            const float rIn  = kHammerArmLen - 5.0f;
            const int32_t ox0 = static_cast<int32_t>(lroundf(kHammerPivotX - rOut * cosf(th0))) + shakeX;
            const int32_t oy0 = static_cast<int32_t>(lroundf(kHammerPivotY - rOut * sinf(th0))) + shakeY;
            const int32_t ox1 = static_cast<int32_t>(lroundf(kHammerPivotX - rOut * cosf(th1))) + shakeX;
            const int32_t oy1 = static_cast<int32_t>(lroundf(kHammerPivotY - rOut * sinf(th1))) + shakeY;
            canvas.drawLine(ox0, oy0, ox1, oy1, colStreakOuter);

            if (s < 3) {
                const int32_t ix0 = static_cast<int32_t>(lroundf(kHammerPivotX - rIn * cosf(th0))) + shakeX;
                const int32_t iy0 = static_cast<int32_t>(lroundf(kHammerPivotY - rIn * sinf(th0))) + shakeY;
                const int32_t ix1 = static_cast<int32_t>(lroundf(kHammerPivotX - rIn * cosf(th1))) + shakeX;
                const int32_t iy1 = static_cast<int32_t>(lroundf(kHammerPivotY - rIn * sinf(th1))) + shakeY;
                canvas.drawLine(ix0, iy0, ix1, iy1, colStreakInner);
            }
        }
    }

    const float cx = hammer_.headX + static_cast<float>(shakeX);
    const float cy = hammer_.headY + static_cast<float>(shakeY);
    const float cosA = cosf(hammer_.angleRad);
    const float sinA = sinf(hammer_.angleRad);

    // 靠近红热工件时，锤头底部受热反射增强
    const float proximity = clampf(1.0f - (kWorkpieceTopY - hammer_.headY) / 64.0f, 0.0f, 1.0f);
    const float warmRefl  = clampf(bedGlow * 0.35f + proximity * workpiece_.coreTemp * 0.78f + workpiece_.impactFlash * 0.48f,
                                   0.0f, 1.0f);

    // 2. 温润深木色木柄（沿刚体臂长笔直连向右侧枢轴，随圆弧角精准旋转）
    const uint16_t colWoodDark  = rgb565(74, 46, 26);
    const uint16_t colWoodMain  = rgb565(112, 72, 42);
    const uint16_t colWoodHi    = rgb565(142, 96, 58);
    const uint16_t colCollar    = rgb565(44, 48, 56);

    fillRotatedQuad(canvas, cx, cy, cosA, sinA,
                    7.0f, -11.5f, 84.0f, -12.0f, 84.0f, -5.5f, 7.0f, -6.5f, colWoodDark);
    fillRotatedQuad(canvas, cx, cy, cosA, sinA,
                    7.0f, -11.0f, 84.0f, -11.5f, 84.0f, -7.5f, 7.0f, -8.2f, colWoodMain);
    fillRotatedQuad(canvas, cx, cy, cosA, sinA,
                    9.0f, -11.0f, 82.0f, -11.4f, 82.0f, -10.0f, 9.0f, -9.6f, colWoodHi);
    fillRotatedQuad(canvas, cx, cy, cosA, sinA,
                    6.5f, -12.0f, 13.5f, -12.0f, 13.5f, -6.2f, 6.5f, -6.2f, colCollar);

    // 3. 厚重锻造铁锤头（本地坐标：底面打击面 y=0，宽度 x=-13..+13，高度 y=-18..0）
    const uint16_t colSteelDark = rgb565(34, 38, 46);
    const uint16_t colSteelMain = rgb565(58, 64, 76);
    const uint16_t colSteelHi   = rgb565(104, 112, 128);
    const uint16_t colFaceSteel = rgb565(
        static_cast<uint8_t>(clampf(94.0f + warmRefl * 140.0f, 80.0f, 248.0f)),
        static_cast<uint8_t>(clampf(98.0f + warmRefl * 48.0f, 76.0f, 170.0f)),
        static_cast<uint8_t>(clampf(112.0f - warmRefl * 62.0f, 36.0f, 118.0f))
    );

    fillRotatedQuad(canvas, cx, cy, cosA, sinA,
                    -12.5f, -16.5f, 12.5f, -16.5f, 13.0f, -1.5f, -13.0f, -1.5f, colSteelMain);
    fillRotatedQuad(canvas, cx, cy, cosA, sinA,
                    -10.5f, -18.5f, 10.5f, -18.5f, 12.5f, -16.0f, -12.5f, -16.0f, colSteelHi);
    fillRotatedQuad(canvas, cx, cy, cosA, sinA,
                    -13.0f, -16.0f, -8.5f, -16.0f, -8.5f, -2.0f, -13.0f, -2.0f, colSteelDark);
    fillRotatedQuad(canvas, cx, cy, cosA, sinA,
                    8.5f, -16.0f, 12.8f, -16.0f, 13.0f, -2.0f, 8.5f, -2.0f, colSteelDark);
    fillRotatedQuad(canvas, cx, cy, cosA, sinA,
                    -12.0f, -2.2f, 12.0f, -2.2f, 11.2f, 0.2f, -11.2f, 0.2f, colFaceSteel);
}

void MiniForgeScene::drawForgeSparks(M5Canvas& canvas) const {
    for (size_t i = 0; i < kMaxForgeSparks; ++i) {
        const ForgeSpark& s = sparks_[i];
        if (!s.active || s.maxLifeMs == 0u) continue;

        const float lifeRatio = 1.0f - static_cast<float>(s.lifeMs) / static_cast<float>(s.maxLifeMs);
        if (lifeRatio <= 0.01f) continue;

        const int32_t x0 = static_cast<int32_t>(lroundf(s.x));
        const int32_t y0 = static_cast<int32_t>(lroundf(s.y));
        const uint16_t headCol = sparkLifeColor(lifeRatio, s.brightness);

        if (s.hasTrail && lifeRatio > 0.22f) {
            const float dx = s.x - s.prevX;
            const float dy = s.y - s.prevY;
            const float distSq = dx * dx + dy * dy;
            if (distSq > 1.2f) {
                const uint16_t tailCol = sparkLifeColor(lifeRatio * 0.65f, s.brightness * 0.72f);
                const int32_t tx = static_cast<int32_t>(lroundf(s.prevX));
                const int32_t ty = static_cast<int32_t>(lroundf(s.prevY));
                canvas.drawLine(tx, ty, x0, y0, tailCol);
            }
        }

        if (s.size >= 2u && lifeRatio > 0.35f) {
            canvas.fillRect(x0, y0, 2, 2, headCol);
        } else {
            canvas.drawPixel(x0, y0, headCol);
        }
    }
}

void MiniForgeScene::render(SceneContext& ctx) {
    if (ctx.engine == nullptr || ctx.canvas == nullptr) return;
    M5Canvas& canvas = *ctx.canvas;
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const uint16_t dstW = static_cast<uint16_t>(canvas.width());
    const uint16_t dstH = static_cast<uint16_t>(canvas.height());
    if (frameBuf == nullptr || dstW == 0u || dstH == 0u) return;

    const bool byteSwapped = ctx.engine->palette().byteSwap();

    // 1. 先完整清空整帧缓冲（彻底消除 drawBackgroundGlow 未覆盖的屏幕上方锤子与火星残影）
    memset(frameBuf, 0, static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * sizeof(uint16_t));

    // 再叠加底部炉火背景暖光（复用 FireLightingSystem）
    uint16_t glowStartY = dstH;
    if (ctx.lighting != nullptr) {
        ctx.lighting->drawBackgroundGlow(frameBuf, dstW, dstH, byteSwapped, glowStartY);
    }

    // 计算撞击瞬间的克制微震偏移
    int32_t shakeX = 0;
    int32_t shakeY = 0;
    if (shakeTimerSec_ > 0.001f) {
        const float env = clampf(shakeTimerSec_ / 0.095f, 0.0f, 1.0f);
        const float phase = shakeTimerSec_ * 145.0f;
        shakeX = static_cast<int32_t>(lroundf(sinf(phase) * shakeAmpPx_ * env * 0.55f));
        shakeY = static_cast<int32_t>(lroundf(cosf(phase * 1.25f) * shakeAmpPx_ * env));
    }

    // 2. 底部开放式锻造炉膛与 18 块不规则炽热炭块
    drawForgeTrough(canvas, bedGlowLevel_);
    drawCoalBed(canvas);

    // 3. 贴炭低矮紧凑炉火（复用 FlameEngine）
    ctx.engine->renderWithBackLayer(frameBuf, dstW, dstH, 0u);

    // 4. 厚重金属铁砧与红热锻造工件
    drawAnvil(canvas, bedGlowLevel_, shakeX, shakeY);
    drawWorkpiece(canvas, shakeX, shakeY);

    // 5. 撞击瞬间接触点局部柔和暖光晕
    drawImpactLocalGlow(canvas, shakeX, shakeY);

    // 6. 上方铁匠铁锤（含高速下砸圆弧速度线）
    drawHammer(canvas, bedGlowLevel_, shakeX, shakeY);

    // 7. 撞击迸发的锻造火星（最前景）
    drawForgeSparks(canvas);
}

} // namespace scene
