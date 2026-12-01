#pragma once
#include <stdint.h>
#include "BaseScene.h"
#include "CandleModel.h"
#include "../flame/FlameConfig.h"
#include "../wood/SmokeWispSystem.h"
#include "../atmosphere/IgnitionEffects.h"

namespace scene {

/**
 * @brief Phase 5 竖屏蜡烛场景（135x240，继承 BaseScene）
 *
 * 特性：
 * - 极简深黑背景 + 单根暖白圆柱蜡烛（含上部半透明透光暖晕、不规则融化顶缘与浅蜡池）。
 * - 独立 5 态生命周期（Unlit / Ignition / Burning / Extinguishing / Spent），
 *   场景切换（BtnB）时完整保留状态；BtnA 重置为全新未点燃蜡烛（Unlit 时再按 BtnA 点燃）。
 * - 固定容量 WaxDrip 系统（14 槽，零堆分配）：黏稠慢流、受重力偏流、冷却凝固锁定不移动。
 * - 独立棉芯炭化（wickCharProgress）与慢速惯性卷曲（wickCurl）。
 * - 复用共享 FlameEngine（45x80）、FireLightingSystem、FireBreathingController 与 SmokeWispSystem，
 *   火焰、蜡液、烟气均响应共享 IMU 重力方向。
 */
class CandleScene : public BaseScene {
public:
    CandleScene();

    const char* name() const override { return "CandleScene"; }

    void enter(SceneContext& ctx) override;
    void exit(SceneContext& ctx) override;
    void update(SceneContext& ctx, uint32_t dtMs) override;
    void render(SceneContext& ctx) override;
    void onOrientationChanged(SceneContext& ctx, uint16_t width, uint16_t height) override;
    void onBtnAClick(SceneContext& ctx) override;
    void onBtnBHold(SceneContext& ctx) override;

    /**
     * @brief 重置蜡烛至全新完整未点燃状态（不触碰全局硬件驱动或其他场景）
     */
    void resetCandle(SceneContext& ctx, bool autoIgnite = false);

    inline const CandleEntity& candle() const { return candle_; }
    inline CandleState state() const { return candle_.state; }

private:
    void initCandleEntity(bool autoIgnite);
    void updateStateMachine(uint32_t dtMs, float soundAct);
    void updateWaxAndPool(float realDtSec, float lifeDtSec, float soundAct);
    void updateWaxDrips(float realDtSec, float lifeDtSec);
    void spawnWaxDrip();
    void updateWick(float realDtSec, float lifeDtSec, float swayNorm);
    void updateFlameAndLighting(SceneContext& ctx, uint32_t dtMs, float soundAct);
    void updateSmoke(uint32_t dtMs);

    void computeWickTip(float& outBaseX, float& outBaseY, float& outTipX, float& outTipY) const;
    float sampleRimHeight(float nx) const;
    float sampleFrontTopY(float nx) const;
    float sampleBackTopY(float nx) const;

    // 分层绘制（按真实 3D 遮挡：后缘杯壁 -> 液态蜡池 -> 前缘蜡柱主体 -> 蜡泪 -> 棉芯）
    void drawCandleBackRim(M5Canvas& canvas, float surfaceLight, float flameGlow, bool byteSwap) const;
    void drawCandleBody(M5Canvas& canvas, float surfaceLight, bool byteSwap) const;
    void drawWaxPool(M5Canvas& canvas, float surfaceLight, float flameGlow, bool byteSwap) const;
    void drawWaxDrips(M5Canvas& canvas, float surfaceLight, float flameGlow, bool byteSwap) const;
    void drawWick(M5Canvas& canvas) const;
    void drawFlameRootBlue(M5Canvas& canvas, bool byteSwap) const;

    uint32_t nextRand();
    float    randFloat(float lo, float hi);

    CandleConfig         cfg_;
    flame::FlameConfig   baseFlameCfg_;
    CandleEntity         candle_;
    WaxDrip              drips_[kMaxWaxDrips];
    wood::SmokeWispSystem smokeSystem_;

    // Polish A：共享点燃淡白烟与火焰建立过渡（与熄灭烟 smokeSystem_ 独立）
    atmosphere::IgnitionSmoke      ignitionSmoke_;
    atmosphere::FlameEstablishment flameEstablish_;
    uint32_t                       nextIgnSmokeMs_;

    uint32_t             stateElapsedMs_;
    uint32_t             nextSmokeMs_;
    float                nextDripTimerSec_;
    uint16_t             nextDripId_;
    int32_t              flameDynPhaseQ8_;
    int32_t              poolShimmerPhaseQ8_; // 液态蜡池低频微动与反光相位（绝不逐帧随机跳动）
    float                poolLightShiftX_;    // 随火焰摆动与重力偏转平滑跟随的高光水平偏移
    uint32_t             rngState_;
    bool                 initialized_;
    bool                 fastDemo_;

    // 平滑重力与浮力方向（由共享 SceneContext 输入，避免抖动）
    float                gravX_;
    float                gravY_;
    float                gravZ_;
    float                buoyX_;
    float                buoyY_;
    float                prevBuoyX_;
    float                tiltWindX_;
};

} // namespace scene
