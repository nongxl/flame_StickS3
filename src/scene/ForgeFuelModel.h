#pragma once
#include <stddef.h>
#include <stdint.h>

namespace scene {

/**
 * @brief 锻造炉燃料生命周期阶段（由连续燃料与温度变量驱动，非硬编码计时器）
 */
enum class ForgeBurnPhase : uint8_t {
    IGNITING = 0,
    ACTIVE_BURNING,
    DECLINING,
    EMBER_ONLY,
    EXHAUSTED
};

/**
 * @brief 单块炭块独立状态（固定容量数组，零动态分配）
 */
struct ForgeCoalState {
    float    x, y;
    float    rx, ry;
    float    angle;
    float    fuel;          // 剩余燃料量 [0.0..1.0]
    float    temperature;   // 当前温度 [0.0..1.0]
    float    charProgress;  // 表面炭化程度 [0.0..1.0]
    float    emberLevel;    // 内部余烬强度 [0.0..1.0]
    float    ashProgress;   // 表面灰烬质感覆盖率 [0.0..1.0]
    float    burnRateMul;   // 个体燃烧速率差异因子 [0.72..1.32]
    float    spatialBias;   // 中心高/边缘低热区权重 [0.45..1.0]
    uint32_t seed;          // 固定形态与裂纹种子
};

/**
 * @brief ForgeFuelModel 向外部子系统输出的只读热力与光影快照
 */
struct ForgeHeatOutput {
    float          flameHeat;     // 火焰热输入分量 [0.0..1.0]
    float          emberHeat;     // 余烬热输入分量 [0.0..1.0]
    float          totalHeat;     // 综合热输入（供给 MetalThermalModel）[0.0..1.0]
    float          ambientGlow;   // 炉膛环境光强度（供给 FireLightingSystem）[0.0..1.0]
    float          flameScale;    // 火焰高度与活跃度缩放 [0.0..1.0]
    ForgeBurnPhase phase;
};

/**
 * @brief 锻造炉生命周期可调参数（集中管理，便于实机调参）
 */
struct ForgeFuelConfig {
    float initialFuel;        // 初始燃料量 [0..1]
    float fuelBurnRate;       // 基础燃料消耗速率 (1/s)
    float coalHeatRate;       // 炭块升温速率 (1/s)
    float coalCoolRate;       // 炭块散热速率 (1/s)
    float emberDecayRate;     // 余烬冷却衰减速率 (1/s)
    float ashGrowRate;        // 灰烬化推进速率 (1/s)

    static ForgeFuelConfig makeDefault() {
        ForgeFuelConfig cfg{};
        cfg.initialFuel    = 0.88f;
        cfg.fuelBurnRate   = 0.0115f; // ~55s 旺火+衰退，随后进入 ~30s 余烬期并自然耗尽
        cfg.coalHeatRate   = 0.28f;
        cfg.coalCoolRate   = 0.085f;
        cfg.emberDecayRate = 0.042f;
        cfg.ashGrowRate    = 0.032f;
        return cfg;
    }
};

/**
 * @brief Phase 6D 锻造炉独立燃料、炭块与余烬生命周期模型
 */
class ForgeFuelModel {
public:
    static constexpr size_t kCoalCount = 18;

    ForgeFuelModel();

    void reset(const ForgeFuelConfig& cfg = ForgeFuelConfig::makeDefault());
    void update(float dtSec, uint32_t dtMs, float tiltBiasX);

    inline const ForgeCoalState& coal(size_t idx) const { return coals_[idx]; }
    inline const ForgeHeatOutput& heatOutput() const { return heatOut_; }
    inline ForgeBurnPhase phase() const { return phase_; }
    inline float fuelAmount() const { return fuelAmount_; }
    inline float burnIntensity() const { return burnIntensity_; }
    inline float emberIntensity() const { return emberIntensity_; }
    inline float avgCoalTemperature() const { return avgCoalTemp_; }

private:
    uint32_t nextRand();
    float    randFloat(float lo, float hi);
    void     updatePhase();

    ForgeFuelConfig cfg_;
    ForgeCoalState  coals_[kCoalCount];
    ForgeHeatOutput heatOut_;
    ForgeBurnPhase  phase_;

    float           fuelAmount_;
    float           burnIntensity_;
    float           emberIntensity_;
    float           avgCoalTemp_;
    float           smoothTiltX_;
    float           simAccumSec_;
    int32_t         breathPhaseQ8_;
    uint32_t        rngState_;
};

} // namespace scene
