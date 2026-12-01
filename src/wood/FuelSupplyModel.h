#pragma once
#include <stddef.h>
#include <stdint.h>
#include "WoodLifecycleConfig.h"
#include "../interaction/FireStateController.h"

// 可选串口燃料供给诊断开关（默认关闭，避免无串口连接时阻塞 ESP32-S3 USB CDC）
#ifndef FUEL_SUPPLY_DEBUG_SERIAL
#define FUEL_SUPPLY_DEBUG_SERIAL 0
#endif

namespace wood {

/**
 * @brief 燃料供给模型向 FireplaceScene / FlameEngine / FireLightingSystem 输出的平滑目标上限
 */
struct FuelFlameOutput {
    float intensityLimit; // 火焰热源强度上限 [0.0..1.25]
    float heightLimit;    // 火焰整体高度上限 [0.30..1.22]
    float activityLimit;  // 火焰湍流与活跃度上限 [0.35..1.55]
    float lightingLimit;  // 环境暖光亮度上限 [0.24..1.18]
    bool  fuelExhausted;  // 柴堆燃料是否已耗尽（无有效可燃物质且燃烧贡献归零）
};

/**
 * @brief Phase 2G-D 动态燃料供给与火焰强度耦合模型
 *
 * 核心原则：
 * - 区分「潜在燃料储备 totalPotentialFuel」与「当前实际燃烧供给 totalBurningFuel」；
 * - 新木柴加入后先增加潜在燃料储备，经升温/预热/炭化后才逐步提升实际燃烧贡献；
 * - 单根木柴剩余燃料 remainingFuel 严格单调递减，绝不因移动或重新受热恢复；
 * - 麦克风控制燃烧环境（GENTLE/ROARING/EMBER），本模块决定燃烧能力上限；
 * - 全程静态数据结构、受控更新频率（默认 15 Hz）、平滑时间滤波，零 NaN/Inf 传播。
 */
class FuelSupplyModel {
public:
    FuelSupplyModel();

    void initialize(const WoodLifecycleConfig& cfg);

    /**
     * @brief 场景恢复时重置燃料评估节流累积器
     */
    inline void resetAccumulator() { updateAccumSec_ = 0.0f; }

    /**
     * @brief 推进单根木柴燃料贡献评估、单调燃料消耗、总量归一化与目标强度平滑
     * @param logs      固定容量木柴实体数组
     * @param count     数组容量（MAX_WOOD_LOGS）
     * @param mode      Phase 2E 当前燃烧环境模式
     * @param realDtSec 真实时间间隔（秒，用于目标火焰强度平滑）
     * @param lifeDtSec 生命周期时间步（已乘 timeScale，用于燃料消耗）
     */
    void update(WoodLog* logs,
                size_t count,
                interaction::FireMode mode,
                float realDtSec,
                float lifeDtSec);

    inline float getAvailableFuel() const { return totalBurningFuel_; }
    inline float getPotentialFuel() const { return totalPotentialFuel_; }
    inline float getBurningIntensity() const { return smoothedBurningIntensity_; }
    inline float getFuelCapacityRatio() const { return potentialCapacityRatio_; }
    inline const FuelFlameOutput& flameOutput() const { return output_; }

private:
    void evaluateAndConsume(WoodLog* logs,
                            size_t count,
                            interaction::FireMode mode,
                            float lifeDtSec);

    static float computeVolumeFactor(const WoodLog& log);
    static float computeCombustionFactor(const WoodLog& log);

    WoodLifecycleConfig cfg_;
    float               updateAccumSec_;

    float               totalPotentialFuel_;
    float               totalBurningFuel_;
    float               potentialCapacityRatio_;
    float               targetBurningIntensity_;
    float               smoothedBurningIntensity_;
    float               smoothedHeightSupply_;
    float               smoothedActivitySupply_;
    float               smoothedLightingSupply_;
    FuelFlameOutput     output_;
};

} // namespace wood
