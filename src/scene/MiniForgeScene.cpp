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
      rngState_(0xF026E6B5u),
      initialized_(false),
      gravX_(0.0f),
      gravY_(1.0f),
      buoyX_(0.0f),
      buoyY_(-1.0f) {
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

void MiniForgeScene::initWorkpiece() {
    thermalModel_.reset();
    deformModel_.reset();
    workpiece_.coreTemp       = thermalModel_.coreTemperature();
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
        fuelModel_.reset();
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
    // 长按 BtnB：重置锻造工件并重填新炭，便于观察完整生命周期
    fuelModel_.reset();
    initWorkpiece();
    workpiece_.impactFlash = 0.25f;
}

void MiniForgeScene::updateWorkpiece(float dtSec, const ForgeHeatOutput& heatOut, float breathHeatFactor) {
    // 严格遵守 Phase 6D 数据流：ForgeFuelModel -> ForgeHeatOutput -> MetalThermalModel
    // 火焰热输入与余烬热输入共同耦合，炉火衰弱后金属依靠大热惯性缓慢冷却
    const float flameMod = (heatOut.flameScale > 0.05f) ? clampf(0.86f + (breathHeatFactor - 0.85f) * 0.40f, 0.72f, 1.12f) : 1.0f;
    const float effectiveInput = clampf(heatOut.flameHeat * flameMod + heatOut.emberHeat, 0.0f, 1.0f);
    thermalModel_.update(dtSec, effectiveInput, buoyX_);

    workpiece_.coreTemp       = thermalModel_.coreTemperature();
    workpiece_.impactFlash    = thermalModel_.impactFlashLevel();
    workpiece_.localHeatBoost = 0.0f;
    workpiece_.indentDepth    = clampf(workpiece_.indentDepth - dtSec * 0.22f, 0.0f, 1.8f);
    workpiece_.thermalState   = classifyThermalState(workpiece_.coreTemp);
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
                // 在当前工件有效支撑宽度内选择自然的左/中/右随机落点，产生不同的局部形变
                const float halfSpan = (deformModel_.rightX() - deformModel_.leftX()) * 0.5f;
                const float maxOff   = clampf(halfSpan - 8.0f, 3.0f, 18.0f);
                workpiece_.strikeOffsetX = (deformModel_.centerX() - kWorkpieceCenterX) + randFloat(-maxOff, maxOff);
            }
            break;
        }

        case HammerState::DOWNSTROKE: {
            const float t = clampf(static_cast<float>(hammer_.stateElapsedMs) / static_cast<float>(kDownstrokeMs), 0.0f, 1.0f);
            // 非线性角加速甩落：t^2.8，并依据工件当前局部厚度动态贴合真实顶面（绝不砸空或穿透）
            const float p = powf(t, 2.8f);
            hammer_.downstrokeProgress = t;
            const float hitX = kWorkpieceCenterX + workpiece_.strikeOffsetX;
            const float targetTopY = deformModel_.sampleTopYAtX(hitX);
            const float targetAngle = -asinf(clampf((targetTopY - kHammerPivotY) / kHammerArmLen, -0.35f, 0.35f));

            hammer_.angleRad = lerpf(kWindupAngleRad, targetAngle, p);
            evalHammerArcPos(hammer_.angleRad, workpiece_.strikeOffsetX * p, hammer_.headX, hammer_.headY);

            if (hammer_.stateElapsedMs >= kDownstrokeMs) {
                hammer_.state              = HammerState::IMPACT;
                hammer_.stateElapsedMs     = 0u;
                hammer_.angleRad           = targetAngle;
                hammer_.downstrokeProgress = 0.0f;
                evalHammerArcPos(targetAngle, workpiece_.strikeOffsetX, hammer_.headX, hammer_.headY);
                hammer_.impactEventPending = true;
            }
            break;
        }

        case HammerState::IMPACT: {
            // 撞击瞬间短暂停顿定格，紧密贴合工件当前顶面 + 轻微受击下沉
            const float hitX = kWorkpieceCenterX + workpiece_.strikeOffsetX;
            const float targetTopY = deformModel_.sampleTopYAtX(hitX);
            const float targetAngle = -asinf(clampf((targetTopY - kHammerPivotY) / kHammerArmLen, -0.35f, 0.35f));
            hammer_.angleRad = targetAngle;
            evalHammerArcPos(targetAngle, workpiece_.strikeOffsetX, hammer_.headX, hammer_.headY);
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
            const float hitX = kWorkpieceCenterX + workpiece_.strikeOffsetX;
            const float targetTopY = deformModel_.sampleTopYAtX(hitX);
            const float startAngle = -asinf(clampf((targetTopY - kHammerPivotY) / kHammerArmLen, -0.35f, 0.35f));
            hammer_.angleRad = lerpf(startAngle, kReboundAngleRad, p);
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
    const float contactY = deformModel_.sampleTopYAtX(contactX) + 0.5f;

    // 1. 仅在撞击瞬间于实际工件接触点集中迸发锻造火星
    spawnImpactSparks(contactX, contactY);

    // 2. 播放清脆金属打铁泛音音效
    if (ctx.sfx != nullptr) {
        ctx.sfx->play(audio::SoundEffect::ANVIL_CLANG, 0.96f);
    }

    // 3. 读取 MetalThermalModel 当前撞击点真实温度 -> 触发独立 ImpactFlash 与永久塑性形变
    const float hitU = deformModel_.worldXToU(contactX);
    const float localTemp = thermalModel_.sampleTemperature(hitU, 0.5f);
    thermalModel_.triggerImpactFlash(hitU, 1.0f);
    deformModel_.applyImpact(contactX, localTemp, 0.92f);

    // 4. 短暂弹性压缩反馈（仅视觉回弹，不恢复永久形变）与累计状态同步
    workpiece_.impactFlash    = 1.0f;
    workpiece_.indentDepth    = clampf(workpiece_.indentDepth + 0.65f, 0.0f, 1.6f);
    workpiece_.strikeCount    = deformModel_.totalHammerHits();
    workpiece_.forgeProgress  = deformModel_.deformation();

    // 5. 克制但有力的微震与铁砧沉重回弹（振幅 <= 1.75px，时长 ~95ms）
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
        s.variationSeed = nextRand();
        s.hasTrail      = trail;

        // Phase 6F-A：在生成时确定个体视觉形态与冷却差异（绝不每帧随机抖动）
        const uint32_t shapeRoll = s.variationSeed % 100u;
        const float speedSq = s.vx * s.vx + s.vy * s.vy;
        if (speedSq > 9500.0f && shapeRoll < 58u) {
            s.shapeKind = 1u; // 高速粒子多呈沿运动方向略微拉长的熔融颗粒
        } else if (shapeRoll < 84u) {
            s.shapeKind = 0u; // 紧凑近圆/椭圆熔融颗粒
        } else {
            s.shapeKind = 2u; // 少量轻微不规则熔融颗粒
        }

        s.size           = ((s.variationSeed >> 8) % 100u < 34u) ? 2u : 1u;
        s.radiusPx       = (s.size >= 2u) ? randFloat(1.45f, 2.15f) : randFloat(1.0f, 1.45f);
        s.aspectRatio    = randFloat(1.18f, 1.92f);
        s.hueShift       = randFloat(-0.12f, 0.12f);
        s.coolRateMul    = randFloat(0.84f, 1.18f);
        s.highEnergyCore = ((s.variationSeed >> 16) % 100u < 22u) && (workpiece_.coreTemp > 0.35f);
        s.brightness     = clampf(randFloat(0.62f, 1.0f) * heatFactor, 0.54f, 1.0f);
        s.active         = true;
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

    // 2. 推进独立 ForgeFuelModel（炭块独立温度/炭化/余烬/灰烬演化）并获取 ForgeHeatOutput
    fuelModel_.update(dtSec, dtMs, buoyX_);
    const ForgeHeatOutput& heatOut = fuelModel_.heatOutput();
    bedGlowLevel_ = fuelModel_.emberIntensity();

    const float soundAct = (ctx.sound != nullptr) ? ctx.sound->activity() : 0.0f;
    atmosphere::FireBreathParams bp{};
    if (ctx.breathing != nullptr) {
        ctx.breathing->update(dtMs, interaction::FireMode::GENTLE, soundAct * 0.35f);
        bp = ctx.breathing->params();
    } else {
        bp.flameEnergy = bp.brightnessFactor = bp.heightFactor = bp.heatFactor = bp.glowFactor = 1.0f;
    }

    // 3. 推进独立 MetalThermalModel（受 ForgeHeatOutput 耦合）
    updateWorkpiece(dtSec, heatOut, bp.heatFactor);

    // 4. 更新铁锤半圆弧状态机并消费单次撞击事件
    updateHammer(dtMs);
    if (hammer_.impactEventPending) {
        triggerHammerImpact(ctx);
    }

    // 5. 更新微震、铁砧回弹与撞击局部增光衰减
    if (shakeTimerSec_ > 0.0f) {
        shakeTimerSec_ = clampf(shakeTimerSec_ - dtSec, 0.0f, 0.2f);
    }
    anvilRecoilY_     = clampf(anvilRecoilY_ - dtSec * 15.0f, 0.0f, 1.8f);
    impactLightBoost_ = clampf(impactLightBoost_ - dtSec * 2.4f, 0.0f, 0.35f);

    // 6. 更新锻造火星物理
    updateSparks(dtMs, dtSec, ctx.screenWidth, ctx.screenHeight);

    // 7. 复用 FlameEngine：由 ForgeFuelModel 的 flameScale 连续调制炉火高度与热源强度
    const float fScale = clampf(heatOut.flameScale, 0.0f, 1.0f);
    const uint8_t intenPct = static_cast<uint8_t>(clampf(fScale * 66.0f, 0.0f, 80.0f));
    const uint8_t pulsePct = static_cast<uint8_t>(clampf(36.0f + fScale * 44.0f, 25.0f, 90.0f));
    heatSources_.setGlobalScale(intenPct, pulsePct);
    heatSources_.update(dtMs, FLAME_SIM_W_L, FLAME_SIM_H_L);

    if (ctx.engine != nullptr) {
        flame::FlameConfig cfg = baseFlameCfg_;
        cfg.velocity.buoyancyDirXQ8 = static_cast<int16_t>(buoyX_ * 220.0f);
        cfg.velocity.buoyancyDirYQ8 = static_cast<int16_t>(buoyY_ * 256.0f);
        cfg.velocity.upwardSpeed    = static_cast<int16_t>(static_cast<float>(baseFlameCfg_.velocity.upwardSpeed) * clampf(0.45f + fScale * 0.60f, 0.35f, 1.10f));
        cfg.field.coolingLinear     = static_cast<uint16_t>(baseFlameCfg_.field.coolingLinear + static_cast<uint16_t>((1.0f - fScale) * 520.0f));
        ctx.engine->setConfig(cfg);

        if (fScale > 0.05f) {
            for (size_t i = 0; i < 3u && i < heatSources_.count(); ++i) {
                flame::HeatSource hs = heatSources_.runtime(i).currentSource;
                ctx.engine->injectHeat(hs);
            }
        }
        ctx.engine->step(dtMs);
    }

    // 8. 复用 FireLightingSystem：由 ForgeHeatOutput::ambientGlow 平滑驱动，绝不突然熄灯
    if (ctx.lighting != nullptr) {
        ctx.lighting->setBuoyancyTilt(buoyX_ * 0.7f, buoyY_);
        ctx.lighting->setDynamicOffsetPx(buoyX_ * 14.0f, (buoyY_ + 1.0f) * 8.0f);
        const float glowScale = clampf(heatOut.ambientGlow * 0.78f + impactLightBoost_ * 0.75f, 0.04f, 1.05f);
        ctx.lighting->setExternalScaleQ8(static_cast<uint16_t>(glowScale * 256.0f));
        const uint8_t hQ8 = static_cast<uint8_t>(clampf((heatOut.ambientGlow * 0.72f + impactLightBoost_ * 0.35f) * 255.0f, 12.0f, 225.0f));
        ctx.lighting->update(dtMs, bp, hQ8, hQ8, hQ8, hQ8);
    }

    // 9. 锻炉炭火低沉燃烧声（仅活跃/余烬明显时播放，Exhausted 后自然沉静）
    if (ctx.sfx != nullptr && (fScale > 0.08f || bedGlowLevel_ > 0.22f)) {
        const float ambVol = clampf(0.28f + fScale * 0.42f, 0.22f, 0.70f);
        ctx.sfx->play(audio::SoundEffect::FORGE_AMBIENT, ambVol);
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
    // Phase 6C 6段黑体金属色阶：深灰暗铁 -> 暗红 -> 深红/红褐 -> 红橙 -> 明亮橙 -> 橙黄/局部黄白
    const float t = clampf(temp, 0.0f, 1.0f);
    if (t < 0.10f) {
        const float k = t / 0.10f;
        return rgb565(static_cast<uint8_t>(44.0f + k * 14.0f),
                      static_cast<uint8_t>(46.0f - k * 6.0f),
                      static_cast<uint8_t>(52.0f - k * 14.0f));
    } else if (t < 0.25f) {
        const float k = (t - 0.10f) / 0.15f;
        return rgb565(static_cast<uint8_t>(58.0f + k * 46.0f),
                      static_cast<uint8_t>(40.0f - k * 16.0f),
                      static_cast<uint8_t>(38.0f - k * 20.0f));
    } else if (t < 0.45f) {
        const float k = (t - 0.25f) / 0.20f;
        return rgb565(static_cast<uint8_t>(104.0f + k * 76.0f),
                      static_cast<uint8_t>(24.0f + k * 18.0f),
                      static_cast<uint8_t>(18.0f - k * 10.0f));
    } else if (t < 0.65f) {
        const float k = (t - 0.45f) / 0.20f;
        return rgb565(static_cast<uint8_t>(180.0f + k * 58.0f),
                      static_cast<uint8_t>(42.0f + k * 46.0f),
                      static_cast<uint8_t>(8.0f + k * 4.0f));
    } else if (t < 0.85f) {
        const float k = (t - 0.65f) / 0.20f;
        return rgb565(static_cast<uint8_t>(238.0f + k * 17.0f),
                      static_cast<uint8_t>(88.0f + k * 66.0f),
                      static_cast<uint8_t>(12.0f + k * 20.0f));
    } else {
        const float k = (t - 0.85f) / 0.15f;
        return rgb565(255u,
                      static_cast<uint8_t>(154.0f + k * 66.0f),
                      static_cast<uint8_t>(32.0f + k * 74.0f));
    }
}

uint16_t MiniForgeScene::sparkLifeColor(float lifeRatio, float brightness, float hueShift, bool highEnergy) {
    // Phase 6F-A 熔融金属冷却色阶：
    // 仅少数高能颗粒初段带黄白/亮黄中心；绝大多数以金黄->橙黄->橙红为主，末段转暗红并迅速衰减
    const float r = clampf(lifeRatio + hueShift * 0.65f, 0.0f, 1.0f);
    const float b = clampf(brightness, 0.35f, 1.0f);
    float cr = 0.0f, cg = 0.0f, cb = 0.0f;

    if (highEnergy && r > 0.80f) {
        // 少数高温颗粒：黄白 -> 亮黄
        const float k = (r - 0.80f) / 0.20f;
        cr = 255.0f;
        cg = lerpf(212.0f, 246.0f, k);
        cb = lerpf(86.0f, 182.0f, k);
    } else if (r > 0.62f) {
        // 高亮阶段：金黄 / 亮橙黄
        const float k = (r - 0.62f) / 0.38f;
        cr = 255.0f;
        cg = lerpf(156.0f, 214.0f, k);
        cb = lerpf(22.0f, 82.0f, k);
    } else if (r > 0.32f) {
        // 冷却阶段：橙色 -> 橙红
        const float k = (r - 0.32f) / 0.30f;
        cr = lerpf(226.0f, 255.0f, k);
        cg = lerpf(64.0f, 156.0f, k);
        cb = lerpf(6.0f, 22.0f, k);
    } else {
        // 消失前：暗红色快速衰减
        const float k = r / 0.32f;
        const float fade = k * k;
        cr = lerpf(28.0f, 226.0f, k) * (0.35f + 0.65f * fade);
        cg = lerpf(6.0f, 64.0f, k) * (0.30f + 0.70f * fade);
        cb = lerpf(2.0f, 6.0f, k);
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
        const ForgeCoalState& c = fuelModel_.coal(i);
        const int32_t cx = static_cast<int32_t>(c.x);
        const int32_t cy = static_cast<int32_t>(c.y);
        const int32_t rx = static_cast<int32_t>(c.rx);
        const int32_t ry = static_cast<int32_t>(c.ry);

        // 1. 炭块底部与缝隙余烬发光（由独立 emberLevel 驱动，Exhausted 时归零熄灭）
        const uint16_t emberCol = coalGlowColor(c.emberLevel);
        const uint16_t crackCol = coalGlowColor(clampf(c.emberLevel * 1.18f, 0.0f, 1.0f));

        // 2. 炭块表面颜色：原始深色炭 -> 局部分布红热 -> 灰烬质感（低亮度暗灰，绝不像发光岩石）
        const float ash = clampf(c.ashProgress, 0.0f, 1.0f);
        const float darkBase = 16.0f + (1.0f - c.charProgress) * 14.0f + ash * 30.0f;
        const float heatTint = c.emberLevel * (1.0f - ash * 0.62f);

        const uint16_t crustCol = rgb565(
            static_cast<uint8_t>(clampf(darkBase + heatTint * 56.0f, 14.0f, 96.0f)),
            static_cast<uint8_t>(clampf(darkBase * 0.85f + heatTint * heatTint * 18.0f, 12.0f, 60.0f)),
            static_cast<uint8_t>(clampf(darkBase * 0.82f + ash * 6.0f, 10.0f, 58.0f))
        );
        const uint16_t darkShadowCol = rgb565(
            static_cast<uint8_t>(clampf(darkBase * 0.65f, 10.0f, 42.0f)),
            static_cast<uint8_t>(clampf(darkBase * 0.62f, 9.0f, 40.0f)),
            static_cast<uint8_t>(clampf(darkBase * 0.66f, 10.0f, 42.0f))
        );

        // 下缘高温缝隙辉光（余烬期缩窄并减弱）
        if (c.emberLevel > 0.05f) {
            canvas.fillEllipse(cx, cy + 2, rx + 1, ry, emberCol);
        }
        // 上部不规则炭块主体与暗部棱角切片
        canvas.fillEllipse(cx, cy, rx, ry - 1, crustCol);
        const int32_t sx = ((c.seed & 1u) != 0u ? 1 : -1) * (rx / 2);
        canvas.fillTriangle(cx - rx, cy, cx + sx, cy - ry, cx + rx, cy, crustCol);
        // 顶部暗部与灰烬斑块（固定种子，不逐帧闪烁）
        canvas.drawLine(cx - rx + 2, cy - ry + 2, cx + sx, cy - ry + 1, darkShadowCol);

        // 3. 炭块内部不规则细小裂纹（随炭化形成，裂纹内部呈现红热/橙红余烬光）
        if (c.charProgress > 0.35f) {
            const int32_t cDir = ((c.seed & 2u) != 0u) ? 1 : -1;
            const int32_t x0 = cx - rx / 2;
            const int32_t y0 = cy + cDir;
            const int32_t x1 = cx + ((c.seed & 4u) ? 1 : -1);
            const int32_t y1 = cy - cDir;
            const int32_t x2 = cx + rx / 3;
            const int32_t y2 = cy + cDir;

            const uint16_t lineCol = (c.emberLevel > 0.12f) ? crackCol : darkShadowCol;
            canvas.drawLine(x0, y0, x1, y1, lineCol);
            canvas.drawLine(x1, y1, x2, y2, lineCol);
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
    const float   hitCenterX = kWorkpieceCenterX + workpiece_.strikeOffsetX;

    // 从 WorkpieceDeformationModel 读取缓存轮廓边界（几何计算与渲染分离）
    const int32_t leftX  = static_cast<int32_t>(lroundf(deformModel_.leftX()));
    const int32_t rightX = static_cast<int32_t>(lroundf(deformModel_.rightX()));
    const int32_t span   = (rightX > leftX) ? (rightX - leftX) : 1;

    for (int32_t x = leftX; x <= rightX; ++x) {
        const float u = static_cast<float>(x - leftX) / static_cast<float>(span); // 0=左端, 1=右端

        // 1. 从独立 MetalThermalModel 连续采样空间温度分布（自然梯度 + 中心亮/边缘暗）
        const float baseT   = thermalModel_.sampleTemperature(u, 0.45f);
        const float topT    = thermalModel_.sampleTemperature(u, 0.15f);
        const float botT    = thermalModel_.sampleTemperature(u, 0.85f);

        // 2. 独立短时撞击亮度反馈：高温时更明亮，低温时克制不出现不合理的黄白闪光
        const float flashW     = thermalModel_.sampleImpactFlashAt(u);
        const float flashBoost = flashW * (0.12f + baseT * 0.24f);

        // 3. 空间形变厚度 + 永久锤痕凹陷与明暗（高温融合、冷却后阴影更明显）+ 短暂弹性压缩
        const float localThickPx = deformModel_.sampleLocalThicknessAtU(u);
        float markIndent = 0.0f, markShade = 0.0f;
        deformModel_.sampleHammerMarkEffectAtU(u, markIndent, markShade);

        const float dHit = fabsf(static_cast<float>(x) - hitCenterX) / 13.0f;
        const float hitWeight = (dHit < 1.0f) ? (1.0f - dHit * dHit) : 0.0f;
        const float elasticDrop = workpiece_.indentDepth * hitWeight * 0.75f;

        // 低温冷却时锤痕明暗对比更明显，高温红热时略微柔化
        const float coolContrast = clampf(1.25f - baseT * 0.65f, 0.55f, 1.20f);
        const float shadeDelta   = markShade * coolContrast;

        const float localMainT = clampf(baseT + flashBoost + shadeDelta, 0.0f, 1.0f);
        const float localTopT  = clampf(topT  + flashBoost * 1.1f + shadeDelta * 1.15f + 0.08f, 0.0f, 1.0f);
        const float localBotT  = clampf(botT  + flashBoost * 0.6f - 0.06f, 0.0f, 1.0f);

        // 轮廓：两端自然微倒角收圆 + 局部压薄 + 永久锤痕微凹 + 短暂弹性压缩
        float edgeBevel = 0.0f;
        if (x == leftX || x == rightX) {
            edgeBevel = 1.6f;
        } else if (x == leftX + 1 || x == rightX - 1) {
            edgeBevel = 0.7f;
        }

        const float colTopF = kAnvilFaceY - clampf(localThickPx - markIndent - elasticDrop - edgeBevel, 2.2f, 9.2f);
        const int32_t yTop  = static_cast<int32_t>(lroundf(colTopF)) + oy;
        const int32_t yBot  = static_cast<int32_t>(kAnvilFaceY) + oy;
        const int32_t h     = yBot - yTop;
        if (h <= 1) continue;

        const uint16_t colHi   = metalTempColor(localTopT);
        const uint16_t colMain = metalTempColor(localMainT);
        const uint16_t colBot  = metalTempColor(localBotT);

        canvas.drawPixel(x + ox, yTop, colHi);
        if (h > 2) {
            canvas.drawFastVLine(x + ox, yTop + 1, h - 2, colMain);
        }
        canvas.drawPixel(x + ox, yBot - 1, colBot);
    }
}

void MiniForgeScene::drawImpactLocalGlow(M5Canvas& canvas, int32_t shakeX, int32_t shakeY) const {
    if (workpiece_.impactFlash <= 0.04f) return;

    const int32_t ox = shakeX;
    const int32_t oy = shakeY + static_cast<int32_t>(lroundf(anvilRecoilY_));
    const float hitX = kWorkpieceCenterX + workpiece_.strikeOffsetX;
    const float f    = workpiece_.impactFlash;
    const int32_t halfSpan = static_cast<int32_t>(7.0f + f * 6.0f);
    const int32_t leftBound  = static_cast<int32_t>(lroundf(deformModel_.leftX()));
    const int32_t rightBound = static_cast<int32_t>(lroundf(deformModel_.rightX()));

    // 紧贴锻面凹陷轮廓的接触扁平热光弧（不再使用浮在表面的圆形光斑）
    const int32_t x0 = static_cast<int32_t>(lroundf(hitX)) - halfSpan;
    const int32_t x1 = static_cast<int32_t>(lroundf(hitX)) + halfSpan;
    for (int32_t x = x0; x <= x1; ++x) {
        if (x < leftBound || x > rightBound) continue;
        const float dist = fabsf(static_cast<float>(x) - hitX) / static_cast<float>(halfSpan > 0 ? halfSpan : 1);
        if (dist >= 1.0f) continue;

        const float w = (1.0f - dist * dist) * f;
        const float dHit = fabsf(static_cast<float>(x) - hitX) / 13.0f;
        const float hitW = (dHit < 1.0f) ? (1.0f - dHit * dHit) : 0.0f;
        const float elasticDrop = workpiece_.indentDepth * hitW * 0.75f;
        const int32_t ySurf = static_cast<int32_t>(lroundf(deformModel_.sampleTopYAtX(static_cast<float>(x)) + elasticDrop)) + oy;

        // 接触核心亮金白线 + 上下 1px 紧贴锻面的橙红热晕
        const uint16_t colCore = rgb565(
            255u,
            static_cast<uint8_t>(clampf(120.0f + w * 130.0f, 0.0f, 255.0f)),
            static_cast<uint8_t>(clampf(36.0f + w * 150.0f, 0.0f, 255.0f))
        );
        const uint16_t colRim = rgb565(
            static_cast<uint8_t>(clampf(180.0f + w * 75.0f, 0.0f, 255.0f)),
            static_cast<uint8_t>(clampf(62.0f + w * 76.0f, 0.0f, 255.0f)),
            static_cast<uint8_t>(clampf(14.0f + w * 32.0f, 0.0f, 255.0f))
        );

        canvas.drawPixel(x + ox, ySurf, colCore);
        if (w > 0.35f) {
            canvas.drawPixel(x + ox, ySurf - 1, colRim);
            canvas.drawPixel(x + ox, ySurf + 1, colRim);
        }
    }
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

        const float rawAge = static_cast<float>(s.lifeMs) / static_cast<float>(s.maxLifeMs);
        const float lifeRatio = clampf(1.0f - rawAge * s.coolRateMul, 0.0f, 1.0f);
        if (lifeRatio <= 0.01f) continue;

        const int32_t x0 = static_cast<int32_t>(lroundf(s.x));
        const int32_t y0 = static_cast<int32_t>(lroundf(s.y));

        // 两层亮度层次：稍暗外层熔融边缘 + 更亮高温核心
        const uint16_t outerCol = sparkLifeColor(lifeRatio * 0.78f, s.brightness * 0.72f, s.hueShift, false);
        const uint16_t coreCol  = sparkLifeColor(lifeRatio, s.brightness, s.hueShift, s.highEnergyCore);

        // 高速粒子保留克制的短拖尾
        if (s.hasTrail && lifeRatio > 0.25f) {
            const float dx = s.x - s.prevX;
            const float dy = s.y - s.prevY;
            if (dx * dx + dy * dy > 1.6f) {
                const uint16_t trailCol = sparkLifeColor(lifeRatio * 0.54f, s.brightness * 0.56f, s.hueShift, false);
                canvas.drawLine(static_cast<int32_t>(lroundf(s.prevX)),
                                static_cast<int32_t>(lroundf(s.prevY)),
                                x0, y0, trailCol);
            }
        }

        if (s.shapeKind == 1u && lifeRatio > 0.18f) {
            // 形态 B：沿运动方向略微拉长的熔融颗粒（保留体积感，绝非细长光线）
            const float vLen = sqrtf(s.vx * s.vx + s.vy * s.vy);
            if (vLen > 8.0f) {
                const float ux = s.vx / vLen;
                const float uy = s.vy / vLen;
                const float bodyLen = clampf(s.radiusPx * s.aspectRatio * (0.55f + 0.45f * lifeRatio), 1.2f, 3.2f);
                const int32_t bx = static_cast<int32_t>(lroundf(s.x - ux * bodyLen));
                const int32_t by = static_cast<int32_t>(lroundf(s.y - uy * bodyLen));
                canvas.drawLine(bx, by, x0, y0, outerCol);
                if (s.size >= 2u && lifeRatio > 0.45f) {
                    canvas.drawPixel(x0, y0, coreCol);
                    canvas.drawPixel(x0 + ((s.vx >= 0.0f) ? 0 : 1), y0 + 1, outerCol);
                } else {
                    canvas.drawPixel(x0, y0, coreCol);
                }
            } else {
                canvas.drawPixel(x0, y0, coreCol);
            }
        } else if (s.shapeKind == 2u && s.size >= 2u && lifeRatio > 0.24f) {
            // 形态 C：轻微不规则熔融颗粒（由固定种子决定微凸像素位置）
            const int32_t ox = ((s.variationSeed & 1u) != 0u) ? 1 : -1;
            const int32_t oy = ((s.variationSeed & 2u) != 0u) ? 1 : -1;
            canvas.fillRect(x0, y0, 2, 2, outerCol);
            canvas.drawPixel(x0 + ox, y0 + oy, outerCol);
            canvas.drawPixel(x0, y0, coreCol);
        } else {
            // 形态 A：紧凑熔融颗粒（大颗粒两层绘制：暗橙外层 + 高温亮核；小颗粒锐利单像素）
            if (s.size >= 2u && lifeRatio > 0.30f) {
                canvas.fillCircle(x0, y0, 1, outerCol);
                canvas.drawPixel(x0, y0, coreCol);
            } else {
                canvas.drawPixel(x0, y0, coreCol);
            }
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
