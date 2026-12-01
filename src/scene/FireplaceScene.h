#pragma once
#include <stdint.h>
#include <M5GFX.h>
#include "BaseScene.h"
#include "../flame/FlameConfig.h"
#include "../flame/FlameEngine.h"
#include "FireplaceHeatSources.h"
#include "SparkSystem.h"
#include "../wood/WoodLifecycleSystem.h"
#include "../interaction/FireStateController.h"
#include "../atmosphere/FireBreathingController.h"
#include "../atmosphere/FireLightingSystem.h"

namespace scene {

/**
 * @brief 壁炉场景运行参数
 */
struct FireplaceConfig {
    flame::FlameConfig engine;
    uint8_t            intensityPct;
    uint8_t            pulseRatePct;
    bool               enableAmbientGlow;
    bool               enableLogsEmbers;
    bool               enableSparks;

    static FireplaceConfig makeDefault() {
        FireplaceConfig cfg{};
        cfg.engine            = flame::FlameConfig::makeFireplace();
        cfg.intensityPct      = 100;
        cfg.pulseRatePct      = 100;
        cfg.enableAmbientGlow = true;
        cfg.enableLogsEmbers  = true;
        cfg.enableSparks      = true;
        return cfg;
    }
};

/**
 * @brief 各渲染模块微秒级耗时统计
 */
struct FireplaceTimings {
    uint32_t glowUs;
    uint32_t flameUs;
    uint32_t woodEmberUs;
    uint32_t sparkUs;
};

/**
 * @brief 横屏壁炉完整场景（继承 BaseScene，整合 Phase 2A~2F 与 Phase 4A~4D）
 *
 * 保留全部既有壁炉功能（FlameEngine、多热源融合、木柴生命周期、余烬床、火星粒子、
 * 声音交互与燃料系统），并接入统一的 FireBreathingController（4B）与 FireLightingSystem（4C/4D）。
 */
class FireplaceScene : public BaseScene {
public:
    FireplaceScene();

    const char* name() const override { return "FireplaceScene"; }

    // BaseScene 生命周期接口（由 SceneManager 统一调度）
    void enter(SceneContext& ctx) override;
    void exit(SceneContext& ctx) override;
    void update(SceneContext& ctx, uint32_t dtMs) override;
    void render(SceneContext& ctx) override;
    void onOrientationChanged(SceneContext& ctx, uint16_t width, uint16_t height) override;
    void onBtnAClick(SceneContext& ctx) override;
    void onBtnBHold(SceneContext& ctx) override;

    /**
     * @brief Phase 2G-B 统一添柴入口：检查槽位与场景状态，创建 Fresh Wood 实体并交由动力学系统投入；
     *        若当前处于 EMBER 状态则同步触发重燃过渡；池满时直接返回 false 不覆盖旧木柴。
     */
    bool tryAddFirewood(SceneContext& ctx);

    inline const FireplaceConfig& config() const { return config_; }
    inline FireplaceHeatSources& heatSources() { return heatSources_; }
    inline wood::WoodLifecycleSystem& woodLifecycle() { return woodLifecycle_; }
    inline SparkSystem& sparkSystem() { return sparkSystem_; }
    inline const FireplaceTimings& timings() const { return timings_; }

private:
    void applyVisualAndBreathParams(SceneContext& ctx,
                                    interaction::FireMode mode,
                                    const interaction::FireVisualParams& vp,
                                    const atmosphere::FireBreathParams& bp);

    wood::RegionalHeat computeRegionalHeat() const;
    wood::ThermalSourceSet buildThermalSources(uint16_t screenW, uint16_t screenH) const;
    void drawHearthBackdrop(uint16_t* frameBuf, uint16_t dstW, uint16_t dstH,
                            float surfaceLight, float emberLight, bool byteSwap) const;

    FireplaceConfig           config_;
    FireplaceHeatSources      heatSources_;
    wood::WoodLifecycleSystem woodLifecycle_;
    SparkSystem               sparkSystem_;
    FireplaceTimings          timings_;
    uint16_t                  simWidth_;
    uint16_t                  simHeight_;

    bool                      woodInitialized_;
    bool                      fastLifecycle_;
    interaction::FireMode     fireMode_;
    float                     flameIntensity_;
    bool                      injectHeat_;
    uint8_t                   sparkRatePct_;
    bool                      prevRefueling_;
    float                     prevBuoyX_;
    float                     lastDtSec_;
};

} // namespace scene
