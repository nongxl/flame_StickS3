#pragma once
#include <stddef.h>
#include <stdint.h>
#include "WoodLifecycleConfig.h"
#include "../interaction/FireStateController.h"

// 可选串口热场诊断开关（默认关闭，避免无串口连接时阻塞 ESP32-S3 USB CDC）
#ifndef FIREWOOD_THERMAL_DEBUG_SERIAL
#define FIREWOOD_THERMAL_DEBUG_SERIAL 0
#endif

namespace wood {

/**
 * @brief Phase 2G-C 木柴空间受热与生命周期演化模块
 *
 * 职责：
 * - 基于解析热源集合（FireplaceHeatSources + EmberBed，严禁读取火焰视觉像素）构建简化空间热场
 * - 沿每根木柴轴向计算 LOG_THERMAL_SAMPLES(9) 个采样点的距离衰减热流 H(x, y)
 * - 结合木柴实时位置、倾角与邻近木柴几何遮挡计算暴露系数 E_i 与迎火侧偏置
 * - 以受控频率（默认 15 Hz，木柴移动时立即刷新）做低通热惯性平滑（升温/降温独立时间常数）
 * - 驱动不可逆预热(Heating)、不可逆炭化(Charring)、裂纹生长、活跃/衰减余烬、灰烬覆盖与 6 态转换
 */
class FirewoodThermalSystem {
public:
    FirewoodThermalSystem();

    void initialize(const WoodLifecycleConfig& cfg);

    /**
     * @brief 场景恢复时重置采样节流累积器，确保首帧立即同步热场
     */
    inline void resetAccumulator() { sampleAccumSec_ = 1.0f; }

    /**
     * @brief 推进木柴空间受热评估与 6 态热演化（不含断裂碎片逻辑）
     * @param logs        固定容量木柴实体数组
     * @param count       数组容量（MAX_WOOD_LOGS）
     * @param sources     当前帧解析热源集合（火焰热源 + 余烬床辐射区）
     * @param mode        Phase 2E 当前燃烧状态（GENTLE / ROARING / EMBER）
     * @param realDtSec   真实帧间隔（秒，用于热惯性、余烬与冷却平滑）
     * @param lifeDtSec   生命周期时间步（已乘 timeScale，用于炭化/灰烬推进）
     * @param glowPhaseQ8 非周期余烬呼吸相位
     * @param pileMoving  当前柴堆是否存在未休眠移动木柴（为 true 时立即刷新空间采样）
     */
    void update(WoodLog* logs,
                size_t count,
                const ThermalSourceSet& sources,
                interaction::FireMode mode,
                float realDtSec,
                float lifeDtSec,
                int32_t glowPhaseQ8,
                bool pileMoving);

    /**
     * @brief 汇总单根木柴 3 段状态并计算确定的 6 态生命周期
     */
    static void syncEntitySummary(WoodLog& log);

private:
    void evaluateSpatialHeat(WoodLog* logs, size_t count, const ThermalSourceSet& sources);
    float computeOcclusionFactor(const WoodLog* logs,
                                 size_t count,
                                 size_t selfIdx,
                                 float px, float py,
                                 float srcX, float srcY) const;
    static float pointToSegmentDistSq(float px, float py,
                                      float ax, float ay,
                                      float bx, float by);

    WoodLifecycleConfig cfg_;
    float               sampleAccumSec_;
};

} // namespace wood
