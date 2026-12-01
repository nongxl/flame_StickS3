#pragma once
#include <stdint.h>
#include <M5GFX.h>
#include "WoodLifecycleConfig.h"
#include "AshParticleSystem.h"
#include "WoodFragmentSystem.h"
#include "EmberBed.h"
#include "SmokeWispSystem.h"
#include "FirewoodDynamicsSystem.h"
#include "FirewoodThermalSystem.h"
#include "FuelSupplyModel.h"
#include "../interaction/FireStateController.h"

namespace scene {
class SparkSystem;
}

namespace wood {

/**
 * @brief Phase 2F-E 统一木柴生命周期管理系统（整合 2F-A 炭化 / 2F-B 灰烬 / 2F-C 断裂塌缩 / 2F-D 余烬床）
 *
 * 严格遵循统一 deltaTime 更新顺序：
 * 1. 获取当前火焰模式、区域热量与燃料上下文
 * 2. 更新每根木柴各分段的受热暴露与累计燃烧进度
 * 3. 推进不可逆渐进炭化、裂纹生长与慢速非周期余烬光（2F-A）
 * 4. 推进灰烬覆盖与附着衰减（2F-B）
 * 5. 推进结构完整度不可逆下降，触发 CRACKING -> FRACTURED 断裂与上层渐进下沉（2F-C）
 * 6. 更新 WoodFragmentSystem 断裂炭块运动与冷却
 * 7. 稀疏触发灰烬碎屑脱落并更新 AshParticleSystem 沉积入 EmberBed
 * 8. 更新 EmberBed 独立温度、厚灰保温与差异化冷却（2F-D）
 */
class WoodLifecycleSystem {
public:
    static constexpr uint16_t kBackLogTopY = 96;

    WoodLifecycleSystem();

    void init(const WoodLifecycleConfig& cfg = WoodLifecycleConfig::makeDefault(),
              uint32_t masterSeed = 0x51A7F3B9u);

    inline WoodLifecycleConfig& config() { return cfg_; }
    inline const WoodLifecycleConfig& config() const { return cfg_; }
    inline void setTimeScale(float scale) { cfg_.timeScale = (scale < 0.1f) ? 0.1f : scale; }

    /**
     * @brief BtnA 添柴：在固定池有空闲槽位时创建一根全新 Fresh 木柴并交由 FirewoodDynamicsSystem 从上方投入；
     *        池满时直接返回 false，绝不覆盖已有木柴或清除炭化/余烬状态。
     */
    bool addFreshLog(int16_t windXQ8);

    // Phase 2G-A/B/E 固定容量木柴实体池、优雅回收与动力学查询接口
    size_t activeLogCount() const;
    int    findAvailableSlot() const;
    int    findRecyclableSlot() const;
    inline bool hasAvailableSlot() const { return findAvailableSlot() >= 0 || findRecyclableSlot() >= 0; }
    static bool canRecycleLog(const WoodLog& log);
    const WoodLog* logAt(size_t index) const;
    inline bool isPileSettled() const { return dynamics_.isSettled(logs_, MAX_WOOD_LOGS); }
    inline int16_t flameDisturbanceWindQ8() const { return static_cast<int16_t>(flameDisturbWind_); }

    /**
     * @brief 场景从暂停或竖屏切换恢复时调用：仅重置时间步累积器，完整保留全部木柴与燃料状态
     */
    void onSceneResume();

    /**
     * @brief 获取最近一帧的微秒级耗时与燃料统计（供可关闭串口调试输出）
     */
    inline const WoodSystemMetrics& metrics() const { return metrics_; }

    /**
     * @brief 设置余烬床外部亮度倍率（来自 FireStateController）
     */
    inline void setEmberBrightnessScaleQ8(uint16_t scaleQ8) {
        emberBed_.setBrightnessScaleQ8(scaleQ8);
    }

    /**
     * @brief 统一生命周期单帧更新（动力学 -> 空间受热与 6 态演化 -> 结构断裂 -> 灰烬/余烬床/轻烟）
     */
    void update(uint32_t dtMs,
                interaction::FireMode mode,
                float flameIntensity,
                const RegionalHeat& flameHeat,
                const ThermalSourceSet* flameSources,
                int16_t windXQ8,
                scene::SparkSystem* sparks,
                float gravX = 0.0f,
                float gravY = 1.0f);

    /**
     * @brief 绘制后层木柴（位于环境光之上、火焰主体之后）
     */
    void drawBackLayer(lgfx::LovyanGFX& dst, float surfaceLight = 1.0f) const;

    /**
     * @brief 绘制底层与中层余烬床（位于火焰之后、前景木柴之前）
     */
    void drawEmberBed(lgfx::LovyanGFX& dst) const;

    /**
     * @brief 绘制前景交错木柴、添柴落入新木柴与断裂炭块
     */
    void drawFrontLayer(lgfx::LovyanGFX& dst, float surfaceLight = 1.0f) const;

    /**
     * @brief 绘制前缘融合余烬与缓慢飘落的轻质灰烬碎屑
     */
    void drawFrontEmbersAndAsh(lgfx::LovyanGFX& dst) const;

    /**
     * @brief 绘制壁炉余温/添柴/断裂升起的轻柔烟缕
     */
    void drawSmoke(M5Canvas& canvas, bool byteSwap) const;

    inline EmberBed& emberBed() { return emberBed_; }
    inline const EmberBed& emberBed() const { return emberBed_; }
    inline const AshParticleSystem& ashSystem() const { return ashSystem_; }
    inline const WoodFragmentSystem& fragmentSystem() const { return fragmentSystem_; }
    inline const FuelSupplyModel& fuelSupply() const { return fuelSupply_; }

private:
    uint32_t nextRand();
    float    randFloat(float lo, float hi);

    void initLogInstance(WoodLog& log,
                         bool isBackLayer,
                         uint8_t region,
                         float x0, float y0, float r0,
                         float x1, float y1, float r1,
                         bool withDropAnim,
                         FirewoodShape shape = FirewoodShape::ROUND_LOG);

    void generateProceduralProfile(WoodLog& log);
    void syncEntitySummary(WoodLog& log);

    uint8_t smoothedRimForRegion(uint8_t region) const;
    uint8_t smoothedUnderForRegion(uint8_t region) const;

    WoodLifecycleConfig cfg_;
    WoodLog             logs_[MAX_WOOD_LOGS];
    uint32_t            nextLogId_;
    uint32_t            rngState_;

    AshParticleSystem      ashSystem_;
    WoodFragmentSystem     fragmentSystem_;
    EmberBed               emberBed_;
    SmokeWispSystem        smokeSystem_;
    FirewoodDynamicsSystem dynamics_;
    FirewoodThermalSystem  thermal_;
    FuelSupplyModel        fuelSupply_;

    // 碰撞对火焰的短暂轻微气流扰动（Q8 像素风速，快速指数衰减）
    float    flameDisturbWind_;

    // 慢速热惯性受热反光（左/中/右，避免逐帧颜色突变）
    float    rimSmooth_[3];
    float    underSmooth_[3];
    int32_t  glowPhaseQ8_;

    // 稀疏因果灰烬脱落、余温烟缕与撞击火花冷却计时器
    uint32_t      nextFlakeMs_;
    uint32_t      nextSmokeMs_;
    uint32_t      emberModeElapsedMs_;
    uint32_t      impactSparkCooldownMs_;
    uint8_t       freshLogSlotToggle_;
    FirewoodShape lastAddedShape_;

    WoodSystemMetrics metrics_;
};

} // namespace wood
