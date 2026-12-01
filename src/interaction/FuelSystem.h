#pragma once
#include <stdint.h>

namespace interaction {

/**
 * @brief 燃料系统可调参数
 */
struct FuelConfig {
    float gentleDrainPerMin;  // GENTLE 状态每分钟消耗量（默认 0.2 / min）
    float roaringDrainPerMin; // ROARING 状态每分钟消耗量（默认 1.2 / min）

    static FuelConfig makeDefault() {
        FuelConfig cfg{};
        cfg.gentleDrainPerMin  = 0.2f;
        cfg.roaringDrainPerMin = 1.2f;
        return cfg;
    }
};

/**
 * @brief 壁炉燃料生命周期系统（0 ~ 100，基于真实时间消耗）
 *
 * 规则：
 * - 消耗基于实际经过毫秒数计算，不依赖帧率。
 * - 状态在 GENTLE 与 ROARING 之间切换时不重置燃料。
 * - EMBER 状态下停止消耗。
 * - 声音永远不能补充燃料，仅允许在添柴恢复时调用 refill()。
 */
class FuelSystem {
public:
    explicit FuelSystem(const FuelConfig& cfg = FuelConfig::makeDefault());

    void setConfig(const FuelConfig& cfg);
    inline const FuelConfig& config() const { return cfg_; }

    /**
     * @brief 按当前消耗速率扣除燃料
     * @param dtMs        实际经过时间（毫秒）
     * @param drainPerMin 当前状态消耗速率（单位/分钟，EMBER 时传 0）
     */
    void consume(uint32_t dtMs, float drainPerMin);

    /**
     * @brief 添柴恢复满燃料（100.0）
     */
    void refill();

    /**
     * @brief 调试辅助：设置指定燃料值（自动夹限 [0, 100]）
     */
    void setFuel(float value);

    inline float fuel() const { return fuel_; }
    inline float lastDrainPerMin() const { return lastDrainPerMin_; }
    inline bool isEmpty() const { return fuel_ <= 0.0f; }

private:
    FuelConfig cfg_;
    float      fuel_;
    float      lastDrainPerMin_;
};

} // namespace interaction
