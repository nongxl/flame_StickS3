#pragma once
#include <stdint.h>
#include <M5GFX.h>
#include "WoodLifecycleConfig.h"

namespace wood {

/**
 * @brief Phase 2F-D 三层演化余烬床（整合原 Phase 2B/2D 余烬系统，无重复冗余）
 *
 * 低分辨率 24 列高度与温度场（覆盖 x=24..216，每列 8px），呈现三个清晰层次：
 * 1. 底层：暗红色局部余烬光与深色灰烬沉积基底
 * 2. 中层：深黑色炭块与从薄灰层中透出的红炭裂缝（厚灰层下发光减弱且冷却更慢）
 * 3. 上层：不规则灰白/灰褐灰烬轮廓覆盖（随灰烬脱落与木柴塌缩逐渐堆积，受上限约束）
 *
 * 温度完全独立于 FlameField 管理，无明火后按各列独立冷却速率缓慢衰减，不会同步熄灭。
 */
class EmberBed {
public:
    static constexpr int16_t kBedLeftX      = 24;
    static constexpr int16_t kBedColW       = 8;  // 24 * 8 = 192px (x = 24..216)
    static constexpr float   kFloorBaseY    = 134.0f;
    static constexpr size_t  kMaxEmberChunks = 18; // Polish C：固定容量不规则炭块池（零堆分配）

    EmberBed();

    void reset();

    /**
     * @brief 在指定 X 位置沉积灰烬（自动向邻列轻微摊平，避免尖刺，并受上限约束）
     */
    void depositAsh(float screenX, float amount, float maxHeightPx = 11.0f);

    /**
     * @brief 炭块落地或木柴塌缩时，增加对应区域炭量与局部余温
     */
    void addCharMass(float screenX, float charDelta, float tempBoost, float maxHeightPx = 11.0f);

    /**
     * @brief 新木柴落入或炭块砸落时，短暂激发附近余烬亮起并轻微拨散灰层
     */
    void disturbAt(float screenX, float heatBoost);

    /**
     * @brief 查询指定 X 处的余烬床表面 Y 坐标（供灰烬粒子与断裂炭块落地检测）
     */
    float surfaceYAt(float screenX) const;

    /**
     * @brief 设置外部余烬亮度倍率（Q8.8，256=1.0，来自 FireStateController）
     */
    inline void setBrightnessScaleQ8(uint16_t scaleQ8) { brightnessScaleQ8_ = scaleQ8; }

    /**
     * @brief 低开销推进余烬床温度、差异化缓慢冷却与偶发局部微光增强
     * @param dtMs        时间间隔（ms）
     * @param flameHeat   上方火焰区域热量（受控参数，不修改 FlameField）
     * @param hasFlame    当前是否存在明火（EMBER 无明火时进入独立缓慢冷却）
     * @param coolRate    基础冷却速率
     * @param maxHeightPx 灰烬沉积高度上限
     */
    void update(uint32_t dtMs,
                const RegionalHeat& flameHeat,
                bool hasFlame,
                float coolRate,
                float maxHeightPx);

    /**
     * @brief 绘制底层与中层余烬床（在火焰之后、前景木柴之前调用）
     */
    void drawBedBase(lgfx::LovyanGFX& dst) const;

    /**
     * @brief 绘制木柴底缘融合余烬、表层灰烬与局部高温亮点（在前景木柴之后调用）
     */
    void drawFrontEmbers(lgfx::LovyanGFX& dst) const;

    /**
     * @brief 输出左/中/右余烬床温度（供木柴底面受热反光联动）
     */
    RegionalHeat regionalBedHeat() const;

private:
    struct BedColumn {
        float   ashHeight;     // 灰烬堆积高度（像素）[0..maxAshHeightPx]
        float   temperature;   // 独立余烬温度 [0..1]
        float   glowIntensity; // 最终视觉发光强度（受厚灰层遮蔽调制）[0..1]
        float   charAmount;    // 炭块沉积量 [0..1]
        float   coolingRate;   // 每列固有冷却速率差异
        uint8_t phaseOffset;   // 独立缓慢起伏相位
        int8_t  contourBias;   // 不规则轮廓微差（-1..+2px）
    };

    /**
     * @brief Polish C：余烬床独立炭块实体（温度、余烬亮度、灰烬覆盖三者独立演化）
     */
    struct EmberChunk {
        float    x, y;          // 屏幕位置
        float    width, height; // 炭块尺寸（明显差异化）
        float    angle;         // 旋转角度（弧度）
        float    temperature;   // 独立热状态 [0..1]
        float    emberLevel;    // 视觉余烬亮度 [0..1]（受灰烬遮蔽与独立慢呼吸调制）
        float    ashCoverage;   // 独立灰烬覆盖程度 [0..1]
        float    charProgress;  // 炭化程度 [0..1]
        float    coolingMul;    // 个体冷却速率差异
        uint8_t  phaseOffset;   // 独立非同步呼吸相位
        uint8_t  variationSeed; // 固定外观不规则角点与灰斑种子
        bool     buried;        // 半埋在灰烬中的后层炭块标记
        bool     active;
    };

    struct HotSpot {
        uint8_t  colIdx;
        uint32_t waitMs;
        uint32_t elapsedMs;
        uint16_t attackMs;
        uint16_t decayMs;
        uint8_t  envQ8;
        bool     active;
    };

    static constexpr size_t kHotSpotCount = 3;

    int      colIndexFromX(float screenX) const;
    void     spawnChunk(float cx, float initTemp, float initAsh, bool buried);
    void     drawChunk(lgfx::LovyanGFX& dst, const EmberChunk& ch) const;
    uint32_t nextRand();
    uint32_t randRange(uint32_t minV, uint32_t maxV);

    static uint16_t emberColor(float glow);
    static uint16_t ashColor(uint8_t level);

    BedColumn  cols_[EMBER_BED_COLS];
    EmberChunk chunks_[kMaxEmberChunks];
    HotSpot    hotSpots_[kHotSpotCount];

    int32_t  breathPhaseQ8_;
    uint16_t brightnessScaleQ8_;
    uint32_t rngState_;
    uint32_t chunkSpawnCooldownMs_;
};

} // namespace wood
