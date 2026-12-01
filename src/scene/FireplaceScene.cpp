#include "FireplaceScene.h"
#include "../config.h"
#include "../interaction/AmbientSoundAnalyzer.h"
#include "../audio/SoundEffectPlayer.h"
#include <Arduino.h>
#include <math.h>

// Phase 2G-E 统一串口性能与燃料统计开关（默认 0 关闭，避免无串口连接时阻塞 USB CDC；绝不上屏）
#ifndef FIREPLACE_PERF_DEBUG_SERIAL
#define FIREPLACE_PERF_DEBUG_SERIAL 0
#endif

namespace scene {

FireplaceScene::FireplaceScene()
    : config_(FireplaceConfig::makeDefault()),
      timings_{},
      simWidth_(FLAME_SIM_W_L),
      simHeight_(FLAME_SIM_H_L),
      woodInitialized_(false),
      fastLifecycle_(false),
      fireMode_(interaction::FireMode::GENTLE),
      flameIntensity_(0.86f),
      injectHeat_(true),
      sparkRatePct_(100u),
      prevRefueling_(false),
      prevBuoyX_(0.0f),
      lastDtSec_(0.033f) {
    // 适度提升壁炉火焰活跃度与倾斜跟手感，减少沉闷阻尼
    config_.engine.velocity.upwardSpeed   = static_cast<int16_t>((static_cast<int32_t>(config_.engine.velocity.upwardSpeed) * 112) / 100);
    config_.engine.velocity.swayAmpX      = static_cast<int16_t>((static_cast<int32_t>(config_.engine.velocity.swayAmpX) * 125) / 100);
    config_.engine.velocity.lowFreqSpeed  = static_cast<uint16_t>((static_cast<uint32_t>(config_.engine.velocity.lowFreqSpeed) * 120) / 100);
    config_.engine.velocity.highFreqSpeed = static_cast<uint16_t>((static_cast<uint32_t>(config_.engine.velocity.highFreqSpeed) * 120) / 100);
}

void FireplaceScene::enter(SceneContext& ctx) {
    simWidth_  = FLAME_SIM_W_L;
    simHeight_ = FLAME_SIM_H_L;
    timings_   = {};

    if (ctx.engine != nullptr) {
        ctx.engine->init(simWidth_, simHeight_, config_.engine);
        ctx.engine->palette().loadFireplace();
    }

    heatSources_.loadDefaultLayout();
    heatSources_.setGlobalScale(config_.intensityPct, config_.pulseRatePct);
    sparkSystem_.reset();

    // 仅首次进入时初始化木柴生命周期；横竖屏切换回来时完整保留炭化、灰烬床、燃料与稳定炭块，
    // 仅重置子步累积器防止跨场景时间差引起异常步进
    if (!woodInitialized_) {
        woodLifecycle_.init(wood::WoodLifecycleConfig::makeDefault());
        woodInitialized_ = true;
    } else {
        woodLifecycle_.onSceneResume();
    }

    if (ctx.breathing != nullptr) {
        ctx.breathing->setProfile(atmosphere::BreathProfile::FIREPLACE);
    }
    if (ctx.lighting != nullptr) {
        ctx.lighting->configure(atmosphere::LightingProfile::FIREPLACE,
                                atmosphere::AtmosphereParams::makeFireplace());
    }
}

void FireplaceScene::exit(SceneContext& ctx) {
    (void)ctx;
    // 离开壁炉时保留 woodLifecycle_ 与 fireCtrl 状态，不销毁全局资源
}

void FireplaceScene::onOrientationChanged(SceneContext& ctx, uint16_t width, uint16_t height) {
    (void)width;
    (void)height;
    enter(ctx);
}

bool FireplaceScene::tryAddFirewood(SceneContext& ctx) {
    if (!config_.enableLogsEmbers || !woodLifecycle_.hasAvailableSlot()) {
        return false;
    }

    // 统一创建一根 Fresh Wood 实体并交由 FirewoodDynamicsSystem 从画面上方投入
    if (!woodLifecycle_.addFreshLog(config_.engine.velocity.windX)) {
        return false;
    }

    // 保留 Phase 2E EMBER 状态添柴重燃交互；GENTLE/ROARING 下仅动态添柴不干扰燃料状态机
    if (ctx.fireCtrl != nullptr && ctx.fireCtrl->mode() == interaction::FireMode::EMBER) {
        ctx.fireCtrl->requestRefuel();
    }
    return true;
}

void FireplaceScene::onBtnAClick(SceneContext& ctx) {
    // 所有壁炉添柴请求统一经由 tryAddFirewood() 入口，避免重复创建或状态冲突
    if (tryAddFirewood(ctx) && ctx.sfx != nullptr) {
        ctx.sfx->play(audio::SoundEffect::WOOD_THUD, 0.90f);
    }
}

void FireplaceScene::onBtnBHold(SceneContext& ctx) {
    (void)ctx;
    // 1x 自然速率 <-> 15x 生命周期快速观察切换（无屏幕文字）
    fastLifecycle_ = !fastLifecycle_;
    woodLifecycle_.setTimeScale(fastLifecycle_ ? 15.0f : 1.0f);
}

void FireplaceScene::applyVisualAndBreathParams(SceneContext& ctx,
                                                interaction::FireMode mode,
                                                const interaction::FireVisualParams& vp,
                                                const atmosphere::FireBreathParams& bp) {
    // Phase 2G-D 分层控制：Phase 2E 麦克风状态机决定燃烧环境目标，FuelSupplyModel 决定燃料能力上限
    const wood::FuelFlameOutput fo = woodLifecycle_.fuelSupply().flameOutput();
    const bool allowRefuelBoost = vp.refueling;

    auto minf = [](float a, float b) -> float { return (a < b) ? a : b; };

    const float effIntensity = allowRefuelBoost ? vp.flameIntensity   : minf(vp.flameIntensity,   fo.intensityLimit);
    const float effHeight    = allowRefuelBoost ? vp.flameHeight      : minf(vp.flameHeight,      fo.heightLimit);
    const float effTurb      = allowRefuelBoost ? vp.turbulence       : minf(vp.turbulence,       fo.activityLimit);
    const float effGlow      = allowRefuelBoost ? vp.ambientGlowScale : minf(vp.ambientGlowScale, fo.lightingLimit);

    fireMode_       = mode;
    flameIntensity_ = effIntensity * bp.heatFactor;
    injectHeat_     = vp.injectHeat && (allowRefuelBoost || !fo.fuelExhausted);
    prevRefueling_  = vp.refueling;

    // 1. 组合燃料受限后的环境参数与呼吸控制器参数（高度变化略强于根部热量，避免机械等比缩放）
    flame::FlameConfig engCfg = config_.engine;

    // 根据真实重力向量计算火焰浮力方向（-gravityX, -gravityY）；平放时保持柔和向上浮力
    float buoyX = 0.0f;
    float buoyY = -1.0f;
    const float gPlanar = sqrtf(ctx.gravityX * ctx.gravityX + ctx.gravityY * ctx.gravityY);
    if (ctx.imuReady && gPlanar > 0.22f) {
        const float invG = 1.0f / gPlanar;
        buoyX = -ctx.gravityX * invG;
        buoyY = -ctx.gravityY * invG;
        // 壁炉场景保留轻微向上倾向（倒置时火焰受压贴近炭床但不完全消失）
        if (buoyY > 0.30f) buoyY = 0.30f;
    } else if (ctx.imuReady && fabsf(ctx.gravityZ) > 0.85f) {
        buoyX = 0.0f;
        buoyY = -0.78f;
    }
    engCfg.velocity.buoyancyDirXQ8 = static_cast<int16_t>(buoyX * 256.0f);
    engCfg.velocity.buoyancyDirYQ8 = static_cast<int16_t>(buoyY * 256.0f);

    // 根据倾斜角变化率产生瞬态切向风场，使倾斜设备时火苗立刻灵动飘斜
    const float dtSafe = (lastDtSec_ > 0.005f) ? lastDtSec_ : 0.033f;
    float dBuoyX = (buoyX - prevBuoyX_) / dtSafe;
    prevBuoyX_ = buoyX;
    if (dBuoyX >  5.0f) dBuoyX =  5.0f;
    if (dBuoyX < -5.0f) dBuoyX = -5.0f;
    const int32_t tiltWindX = static_cast<int32_t>(dBuoyX * 16.0f);

    const float tiltTurbBoost = ctx.imuReady ? (1.0f + fabsf(ctx.gravityX) * 0.24f) : 1.0f;
    const int32_t heightPct = static_cast<int32_t>(effHeight * bp.heightFactor * 100.0f);
    const int32_t turbPct   = static_cast<int32_t>(effTurb * tiltTurbBoost * 100.0f);

    engCfg.velocity.upwardSpeed = static_cast<int16_t>((static_cast<int32_t>(config_.engine.velocity.upwardSpeed) * heightPct) / 100);
    if (engCfg.velocity.upwardSpeed < 105) engCfg.velocity.upwardSpeed = 105;

    // 轻微叠加自然呼吸、瞬态倾斜风与新木柴落入碰撞带来的短暂气流扰动
    engCfg.velocity.windX = static_cast<int16_t>(
        config_.engine.velocity.windX +
        tiltWindX +
        static_cast<int32_t>(bp.tipSwayNorm * 22.0f) +
        static_cast<int32_t>(woodLifecycle_.flameDisturbanceWindQ8())
    );

    engCfg.velocity.swayAmpX     = static_cast<int16_t>((static_cast<int32_t>(config_.engine.velocity.swayAmpX)     * turbPct) / 100);
    engCfg.velocity.lowFreqAmpX  = static_cast<int16_t>((static_cast<int32_t>(config_.engine.velocity.lowFreqAmpX)  * turbPct) / 100);
    engCfg.velocity.lowFreqAmpY  = static_cast<int16_t>((static_cast<int32_t>(config_.engine.velocity.lowFreqAmpY)  * turbPct) / 100);
    engCfg.velocity.highFreqAmpX = static_cast<int16_t>((static_cast<int32_t>(config_.engine.velocity.highFreqAmpX) * turbPct) / 100);
    engCfg.velocity.highFreqAmpY = static_cast<int16_t>((static_cast<int32_t>(config_.engine.velocity.highFreqAmpY) * turbPct) / 100);
    engCfg.field.edgeCoolModAmp  = static_cast<uint16_t>((static_cast<uint32_t>(config_.engine.field.edgeCoolModAmp) * static_cast<uint32_t>(turbPct)) / 100u);

    int32_t coolScalePct = 200 - heightPct;
    if (coolScalePct < 72)  coolScalePct = 72;
    if (coolScalePct > 175) coolScalePct = 175;
    engCfg.field.coolingLinear = static_cast<uint16_t>((static_cast<uint32_t>(config_.engine.field.coolingLinear) * static_cast<uint32_t>(coolScalePct)) / 100u);

    if (ctx.engine != nullptr) {
        ctx.engine->setConfig(engCfg);
    }

    // 2. 分发受燃料供给约束的热源强度与脉冲频率（不每帧重建热源）
    int32_t intenPct = static_cast<int32_t>(effIntensity * bp.heatFactor * bp.brightnessFactor * 100.0f);
    if (intenPct < 30)  intenPct = 30;
    if (intenPct > 138) intenPct = 138;

    int32_t pulsePct = static_cast<int32_t>(effTurb * 100.0f);
    if (pulsePct < 30)  pulsePct = 30;
    if (pulsePct > 220) pulsePct = 220;
    heatSources_.setGlobalScale(static_cast<uint8_t>(intenPct), static_cast<uint8_t>(pulsePct));

    // 3. 分发火星产生速率（随燃料能力同步衰减）与引燃瞬间火星爆发
    const float sparkFuelScale = (vp.flameIntensity > 0.05f) ? minf(1.0f, effIntensity / vp.flameIntensity) : 0.25f;
    int32_t sparkPct = static_cast<int32_t>(vp.sparkRate * sparkFuelScale * 100.0f);
    if (sparkPct < 0)   sparkPct = 0;
    if (sparkPct > 240) sparkPct = 240;
    sparkRatePct_ = static_cast<uint8_t>(sparkPct);

    if (vp.ignitionSparkEvent && config_.enableSparks) {
        sparkSystem_.triggerIgnitionBurst(120, 114, engCfg.velocity.windX);
    }

    // 4. 分发余烬床与统一光照系统倍率（火焰减弱时光照缓降，余烬保留低强度暖光）
    int32_t emberQ8 = static_cast<int32_t>(vp.emberBrightness * 256.0f);
    if (emberQ8 < 80)  emberQ8 = 80;
    if (emberQ8 > 320) emberQ8 = 320;
    woodLifecycle_.setEmberBrightnessScaleQ8(static_cast<uint16_t>(emberQ8));

    if (ctx.lighting != nullptr) {
        int32_t glowQ8 = static_cast<int32_t>(effGlow * 256.0f);
        if (glowQ8 < 40)  glowQ8 = 40;
        if (glowQ8 > 300) glowQ8 = 300;
        ctx.lighting->setExternalScaleQ8(static_cast<uint16_t>(glowQ8));
        // 背景光晕随真实重力方向偏移与倾斜，包裹倾斜后的火焰形态
        ctx.lighting->setBuoyancyTilt(buoyX, buoyY);
        ctx.lighting->setDynamicOffsetPx(buoyX * 26.0f, (buoyY + 1.0f) * 14.0f);
    }
}

wood::RegionalHeat FireplaceScene::computeRegionalHeat() const {
    auto sampleToQ8 = [](const FireplaceSourceRuntime& rt) -> uint32_t {
        uint32_t v = (static_cast<uint32_t>(rt.currentSource.intensity) >> 8)
                     + (static_cast<uint32_t>(rt.pulseEnvQ8) >> 2);
        return (v > 255u) ? 255u : v;
    };

    const uint32_t hCenter = (sampleToQ8(heatSources_.runtime(0)) +
                              sampleToQ8(heatSources_.runtime(1))) >> 1;
    const uint32_t hLeft   = (sampleToQ8(heatSources_.runtime(2)) * 3u +
                              sampleToQ8(heatSources_.runtime(4))) >> 2;
    const uint32_t hRight  = (sampleToQ8(heatSources_.runtime(1)) +
                              sampleToQ8(heatSources_.runtime(3)) * 3u) >> 2;

    wood::RegionalHeat out{};
    out.leftQ8   = static_cast<uint8_t>((hLeft   > 255u) ? 255u : hLeft);
    out.centerQ8 = static_cast<uint8_t>((hCenter > 255u) ? 255u : hCenter);
    out.rightQ8  = static_cast<uint8_t>((hRight  > 255u) ? 255u : hRight);
    return out;
}

wood::ThermalSourceSet FireplaceScene::buildThermalSources(uint16_t screenW, uint16_t screenH) const {
    wood::ThermalSourceSet out{};
    if (!injectHeat_ || simWidth_ == 0u || simHeight_ == 0u) {
        return out;
    }

    const float sx = static_cast<float>(screenW) / static_cast<float>(simWidth_);
    const float sy = static_cast<float>(screenH) / static_cast<float>(simHeight_);
    const float invFp = 1.0f / static_cast<float>(flame::FP_ONE);
    const float invTemp = 1.0f / static_cast<float>(flame::TEMP_MAX);

    const size_t n = (heatSources_.count() <= 5u) ? heatSources_.count() : 5u;
    for (size_t i = 0; i < n && out.count < wood::MAX_THERMAL_SOURCES; ++i) {
        const flame::HeatSource& hs = heatSources_.runtime(i).currentSource;
        wood::ThermalHeatSource& dst = out.sources[out.count++];
        dst.x        = static_cast<float>(hs.centerX) * invFp * sx;
        dst.y        = static_cast<float>(hs.centerY) * invFp * sy;
        dst.radiusX  = static_cast<float>(hs.radiusX) * invFp * sx * 1.15f;
        dst.radiusY  = static_cast<float>(hs.radiusY) * invFp * sy * 2.10f;
        dst.strength = (static_cast<float>(hs.intensity) * invTemp) * (0.45f + 0.55f * flameIntensity_);
        if (dst.radiusX < 12.0f) dst.radiusX = 12.0f;
        if (dst.radiusY < 14.0f) dst.radiusY = 14.0f;
    }
    return out;
}

void FireplaceScene::update(SceneContext& ctx, uint32_t dtMs) {
    if (ctx.engine == nullptr) {
        return;
    }

    lastDtSec_ = static_cast<float>(dtMs > 100u ? 100u : dtMs) / 1000.0f;
    const float soundAct = (ctx.sound != nullptr) ? ctx.sound->activity() : 0.0f;

    // 1. 推进 Phase 2E 状态机与燃料系统
    interaction::FireMode mode = interaction::FireMode::GENTLE;
    interaction::FireVisualParams vp{};
    if (ctx.fireCtrl != nullptr) {
        ctx.fireCtrl->update(dtMs, soundAct);
        mode = ctx.fireCtrl->mode();
        vp   = ctx.fireCtrl->visualParams();
    } else {
        vp.flameIntensity   = 1.0f;
        vp.flameHeight      = 1.0f;
        vp.turbulence       = 1.0f;
        vp.sparkRate        = 1.0f;
        vp.emberBrightness  = 1.0f;
        vp.ambientGlowScale = 1.0f;
        vp.injectHeat       = true;
    }

    // 2. 推进 Phase 4B 自然呼吸控制器（按当前燃烧状态约束呼吸幅度）
    atmosphere::FireBreathParams bp{};
    if (ctx.breathing != nullptr) {
        ctx.breathing->update(dtMs, mode, soundAct);
        bp = ctx.breathing->params();
    } else {
        bp.flameEnergy      = 1.0f;
        bp.brightnessFactor = 1.0f;
        bp.heightFactor     = 1.0f;
        bp.heatFactor       = 1.0f;
        bp.glowFactor       = 1.0f;
    }

    // 3. 演化 5 个独立解析热源（热量计算绝不依赖上一帧视觉像素）
    heatSources_.update(dtMs, simWidth_, simHeight_);

    wood::RegionalHeat regional = computeRegionalHeat();
    if (!injectHeat_) {
        regional.leftQ8   = 26u;
        regional.centerQ8 = 34u;
        regional.rightQ8  = 26u;
    }

    // 4. 推进 Phase 2G 统一木柴管线：动力学 -> 空间受热 -> 燃料供给 -> 生命周期与断裂
    if (config_.enableLogsEmbers) {
        const uint16_t scrW = (ctx.screenWidth  > 0u) ? ctx.screenWidth  : 240u;
        const uint16_t scrH = (ctx.screenHeight > 0u) ? ctx.screenHeight : 135u;
        const wood::ThermalSourceSet flameThermal = buildThermalSources(scrW, scrH);
        woodLifecycle_.update(dtMs,
                              mode,
                              vp.flameIntensity * bp.heatFactor,
                              regional,
                              &flameThermal,
                              ctx.engine->config().velocity.windX,
                              config_.enableSparks ? &sparkSystem_ : nullptr,
                              ctx.imuReady ? ctx.gravityX : 0.0f,
                              ctx.imuReady ? ctx.gravityY : 1.0f);

        // 若真实木柴燃料已耗尽且不在添柴重燃中，通知状态机自然转入 EMBER，防止噪音凭空拉起旺火
        if (woodLifecycle_.fuelSupply().flameOutput().fuelExhausted &&
            ctx.fireCtrl != nullptr &&
            ctx.fireCtrl->mode() != interaction::FireMode::EMBER &&
            !vp.refueling) {
            ctx.fireCtrl->debugDrainFuelTo(0.0f);
        }
    }

    // 5. 使用本帧最新 FuelSupplyModel 与碰撞气流扰动分发视觉、热源、光照与呼吸参数（同帧数据一致）
    applyVisualAndBreathParams(ctx, mode, vp, bp);

    // 6. 注入火焰热源并推进火焰温度场与速度场步进
    const uint32_t tEng0 = micros();
    if (injectHeat_) {
        if (ctx.breathing != nullptr) {
            for (size_t i = 0; i < heatSources_.count(); ++i) {
                flame::HeatSource hs = heatSources_.runtime(i).currentSource;
                const float offset = 1.0f + ctx.breathing->sourcePhaseOffset(static_cast<uint8_t>(i));
                uint32_t adj = static_cast<uint32_t>(static_cast<float>(hs.intensity) * offset);
                hs.intensity = static_cast<uint16_t>((adj > flame::TEMP_MAX) ? flame::TEMP_MAX : adj);
                ctx.engine->injectHeat(hs);
            }
        } else {
            heatSources_.injectAll(*ctx.engine);
        }
    }
    ctx.engine->step(dtMs);
    const uint32_t engStepUs = micros() - tEng0;
    (void)engStepUs;

#if FIREPLACE_PERF_DEBUG_SERIAL
    static uint32_t sPerfAccumMs = 0u;
    sPerfAccumMs += dtMs;
    if (sPerfAccumMs >= 1000u) {
        sPerfAccumMs = 0u;
        const wood::WoodSystemMetrics& m = woodLifecycle_.metrics();
        Serial.printf("[2G-E] logs=%u/%u dyn=%luu thm=%luu fuel=%luu life=%luu eng=%luu pot=%.2f burn=%.2f int=%.2f\n",
                      static_cast<unsigned>(m.activeLogs),
                      static_cast<unsigned>(wood::MAX_WOOD_LOGS),
                      static_cast<unsigned long>(m.dynamicsUs),
                      static_cast<unsigned long>(m.thermalUs),
                      static_cast<unsigned long>(m.fuelUs),
                      static_cast<unsigned long>(m.lifecycleUs),
                      static_cast<unsigned long>(engStepUs),
                      m.totalPotentialFuel,
                      m.totalBurningFuel,
                      m.burningIntensity);
    }
#endif

    // 7. 推进 Phase 4C/4D 统一火焰光晕与环境照明系统（与余烬床独立联动）
    if (config_.enableAmbientGlow && ctx.lighting != nullptr) {
        const wood::RegionalHeat bedH = woodLifecycle_.emberBed().regionalBedHeat();
        const uint8_t emberAvg = static_cast<uint8_t>((static_cast<uint16_t>(bedH.leftQ8) +
                                                       static_cast<uint16_t>(bedH.centerQ8) +
                                                       static_cast<uint16_t>(bedH.rightQ8)) / 3u);
        ctx.lighting->update(dtMs, bp, regional.leftQ8, regional.centerQ8, regional.rightQ8, emberAvg);
    }

    // 8. 推进火星粒子系统（叠加重力倾斜产生的横向气流偏移）
    if (config_.enableSparks) {
        const int16_t sparkWindX = static_cast<int16_t>(
            ctx.engine->config().velocity.windX +
            (ctx.imuReady ? static_cast<int32_t>(-ctx.gravityX * 140.0f) : 0)
        );
        sparkSystem_.update(dtMs,
                            heatSources_,
                            sparkWindX,
                            sparkRatePct_,
                            ctx.screenWidth,
                            ctx.screenHeight);
        if (sparkSystem_.consumePopEvent() && ctx.sfx != nullptr &&
            fireMode_ != interaction::FireMode::EMBER) {
            ctx.sfx->play(audio::SoundEffect::FIRE_CRACKLE,
                          (fireMode_ == interaction::FireMode::ROARING) ? 1.0f : 0.78f);
        }
    }

    // 9. 持续柔和的壁炉燃烧底噪（与爆裂声互补，营造完整篝火/壁炉氛围）
    if (ctx.sfx != nullptr && fireMode_ != interaction::FireMode::EMBER) {
        const float ambInt = (fireMode_ == interaction::FireMode::ROARING) ? 0.92f : 0.62f;
        ctx.sfx->play(audio::SoundEffect::FIRE_AMBIENT, ambInt);
    }
}

void FireplaceScene::drawHearthBackdrop(uint16_t* frameBuf,
                                        uint16_t dstW,
                                        uint16_t dstH,
                                        float surfaceLight,
                                        float emberLight,
                                        bool byteSwap) const {
    if (frameBuf == nullptr || dstW < 40u || dstH < 60u) {
        return;
    }

    // Phase 4 & Polish D2：炉膛深色耐火砖内壁（火焰主光源照亮）+ 底部暗色积灰炉床（独立余烬辅助光源照亮）
    // 仅在已被暖光晕照亮的局部区域微弱浮现砖缝与砖面明暗，暗处自动隐入纯黑，绝不抢火焰重心
    const uint16_t yTop = 26u;
    const uint16_t yFloor = (dstH > 16u) ? static_cast<uint16_t>(dstH - 16u) : dstH;
    const uint16_t xMargin = 10u;

    for (uint16_t y = yTop; y < yFloor; ++y) {
        uint16_t* row = frameBuf + static_cast<uint32_t>(y) * dstW;
        const uint16_t brickRow  = static_cast<uint16_t>((y - yTop) / 14u);
        const bool     isMortarH = (((y - yTop) % 14u) == 0u);
        const uint16_t rowOffset = (brickRow & 1u) ? 14u : 0u;

        for (uint16_t x = xMargin; x < dstW - xMargin; ++x) {
            uint16_t bg = row[x];
            if (bg == 0u) {
                continue; // 未被火光照亮的纯黑区域保持纯黑
            }
            if (byteSwap) {
                bg = flame::FlamePalette::swap16(bg);
            }
            uint32_t r = (bg >> 11) & 0x1Fu;
            uint32_t g = (bg >>  5) & 0x3Fu;
            uint32_t b =  bg        & 0x1Fu;
            if (r < 2u && g < 3u) {
                continue;
            }

            const uint16_t bx = static_cast<uint16_t>(x + rowOffset);
            const bool isMortarV = ((bx % 28u) == 0u);
            if (isMortarH || isMortarV) {
                // 深色砖缝轻微压暗，呈现隐约可见的炉膛耐火砖层次
                r = (r * 74u) >> 7;
                g = (g * 72u) >> 7;
                b = (b * 70u) >> 7;
            } else {
                // 单块耐火砖极克制的固定哈希色调微差（无每帧随机，无噪点）
                const uint32_t brickId = (static_cast<uint32_t>(brickRow) * 19u + static_cast<uint32_t>(bx / 28u) * 7u) & 7u;
                const uint32_t scale = 122u + brickId * 2u; // ~0.95..1.06
                r = (r * scale) >> 7;
                g = (g * scale) >> 7;
                b = (b * scale) >> 7;
                if (r > 31u) r = 31u;
                if (g > 63u) g = 63u;
                if (b > 31u) b = 31u;
            }

            uint16_t out = static_cast<uint16_t>((r << 11) | (g << 5) | b);
            row[x] = byteSwap ? flame::FlamePalette::swap16(out) : out;
        }
    }

    // 炉膛底部积灰暗床：由独立的缓慢余烬辅助光源 emberLight 主导 + 火焰主光源微幅补充
    // 即使进入 EMBER 态火焰衰减，底部仍维持柔和暗红微光，画面绝不突然变黑
    const float fLit = (surfaceLight < 0.0f) ? 0.0f : ((surfaceLight > 1.2f) ? 1.2f : surfaceLight);
    const float eLit = (emberLight   < 0.0f) ? 0.0f : ((emberLight   > 1.0f) ? 1.0f : emberLight);
    const uint8_t baseR = static_cast<uint8_t>(9.0f + eLit * 18.0f + fLit * 7.0f);
    const uint8_t baseG = static_cast<uint8_t>(5.0f + eLit *  5.0f + fLit * 4.0f);
    const uint8_t baseB = static_cast<uint8_t>(4.0f + eLit *  2.0f + fLit * 3.0f);
    for (uint16_t y = yFloor; y < dstH; ++y) {
        uint16_t* row = frameBuf + static_cast<uint32_t>(y) * dstW;
        const float fy = static_cast<float>(y - yFloor) / static_cast<float>(dstH - yFloor);
        const float fade = 1.0f - fy * 0.48f;
        const uint8_t r8 = static_cast<uint8_t>(static_cast<float>(baseR) * fade);
        const uint8_t g8 = static_cast<uint8_t>(static_cast<float>(baseG) * fade);
        const uint8_t b8 = static_cast<uint8_t>(static_cast<float>(baseB) * fade);
        const uint16_t floorCol = byteSwap ? flame::FlamePalette::swap16(flame::FlamePalette::rgb565(r8, g8, b8))
                                           : flame::FlamePalette::rgb565(r8, g8, b8);
        for (uint16_t x = 14u; x < dstW - 14u; ++x) {
            if (row[x] == 0u) {
                row[x] = floorCol;
            }
        }
    }
}

void FireplaceScene::render(SceneContext& ctx) {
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
    uint32_t glowUs      = 0u;
    uint32_t flameUs     = 0u;
    uint32_t woodEmberUs = 0u;
    uint32_t sparkUs     = 0u;

    uint16_t compositeStartY = dstH;

    const float surfLight = (ctx.lighting != nullptr) ? ctx.lighting->state().surfaceLighting : 0.85f;
    // 独立余烬辅助光源强度（来自余烬床与独立炭块，变化缓慢，与火焰主光源解耦）
    const wood::RegionalHeat bedHeat = woodLifecycle_.emberBed().regionalBedHeat();
    const float emberLight = static_cast<float>(
        static_cast<uint32_t>(bedHeat.leftQ8) + static_cast<uint32_t>(bedHeat.centerQ8) + static_cast<uint32_t>(bedHeat.rightQ8)
    ) / (3.0f * 255.0f);

    // 1. 动态环境光与火焰外部光晕背景层 + 克制炉膛耐火砖内壁与余烬微光积灰底床
    if (config_.enableAmbientGlow && ctx.lighting != nullptr) {
        const uint32_t t0 = micros();
        ctx.lighting->drawBackgroundGlow(frameBuf, dstW, dstH, byteSwapped, compositeStartY);
        drawHearthBackdrop(frameBuf, dstW, dstH, surfLight, emberLight, byteSwapped);
        glowUs = micros() - t0;
    } else if (config_.enableLogsEmbers) {
        const uint16_t backY = (wood::WoodLifecycleSystem::kBackLogTopY < dstH)
                                   ? wood::WoodLifecycleSystem::kBackLogTopY : dstH;
        canvas.fillRect(0, backY, dstW, dstH - backY, TFT_BLACK);
        compositeStartY = backY;
    }

    // 2. 后层木柴 + 轻柔烟缕（置于火焰主体之前，避免烟气错误遮挡主要火焰核心）
    if (config_.enableLogsEmbers) {
        const uint32_t t0 = micros();
        woodLifecycle_.drawBackLayer(canvas, surfLight);
        woodLifecycle_.drawSmoke(canvas, byteSwapped);
        woodEmberUs += (micros() - t0);
    }

    // 3. 火焰主体合成（自然从后排木柴前方、前排木柴后方夹缝升起）
    {
        const uint32_t t0 = micros();
        if (compositeStartY < dstH) {
            ctx.engine->renderWithBackLayer(frameBuf, dstW, dstH, compositeStartY);
        } else {
            ctx.engine->render(frameBuf, dstW, dstH);
        }
        flameUs = micros() - t0;
    }

    // 4. 演化余烬床与半埋炭块 + 前景木柴/新木柴/断裂炭块 + 前排炭块与飘落灰屑
    if (config_.enableLogsEmbers) {
        const uint32_t t0 = micros();
        woodLifecycle_.drawEmberBed(canvas);
        woodLifecycle_.drawFrontLayer(canvas, surfLight);
        woodLifecycle_.drawFrontEmbersAndAsh(canvas);
        woodEmberUs += (micros() - t0);
    }

    // 5. 前景火星粒子
    if (config_.enableSparks) {
        const uint32_t t0 = micros();
        sparkSystem_.draw(canvas);
        sparkUs = micros() - t0;
    }

    timings_.glowUs      = glowUs;
    timings_.flameUs     = flameUs;
    timings_.woodEmberUs = woodEmberUs;
    timings_.sparkUs     = sparkUs;
}

} // namespace scene
