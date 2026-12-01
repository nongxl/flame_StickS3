#pragma once
#include <stddef.h>
#include <stdint.h>
#include "../flame/FlameConfig.h"

namespace flame {
class FlameEngine;
}

namespace scene {

static constexpr size_t MAX_FIREPLACE_SOURCES = 5;

/**
 * @brief 单个壁炉热源的可配置参数
 */
struct FireplaceSourceConfig {
    uint8_t  baseXNormQ8;        // 水平基准位置 [0..255]（128 = 屏幕居中）
    uint16_t baseYFromBottomQ8;  // 距离底边的垂直偏移（Q8.8 网格单元）
    int16_t  radiusXQ8;          // 基础横向半径（Q8.8 网格单元）
    int16_t  radiusYQ8;          // 基础纵向半径（Q8.8 网格单元）
    uint16_t baseIntensity;      // 基础峰值温度 [0..65535]
    uint16_t intensityAmp;       // 缓慢呼吸起伏幅度 [0..65535]
    int16_t  swayAmpXQ8;         // 横向平滑摆动幅度（Q8.8 网格单元）
    int16_t  widthAmpQ8;         // 宽度缓慢伸缩幅度（Q8.8 网格单元）
    uint16_t phaseSpeedQ8;       // 主相位推进速率（Q8.8 单位/秒，各热源互异避免同步）
    uint8_t  phaseOffset;        // 初始相位偏移 [0..255]
    uint8_t  flicker;            // 注入热源内部连续扰动幅度 [0..255]
    uint32_t noiseSeed;          // 独立噪声通道种子

    // 热量脉冲参数（偶尔火焰窜高）
    uint16_t pulseBoost;         // 脉冲峰值附加温度
    int16_t  pulseRadiusYBoostQ8;// 脉冲期间纵向拉伸增益（Q8.8）
    uint16_t pulseAttackMs;      // 脉冲上升时间（毫秒）
    uint16_t pulseDecayMs;       // 脉冲衰减时间（毫秒）
    uint16_t pulseMinIntervalMs; // 两次脉冲最小间隔（毫秒）
    uint16_t pulseMaxIntervalMs; // 两次脉冲最大间隔（毫秒）
};

/**
 * @brief 单个热源的实时运行快照（可供调试显示及 Phase 2B 余烬发光同步读取）
 */
struct FireplaceSourceRuntime {
    flame::HeatSource currentSource; // 当前帧实际注入的 HeatSource
    uint8_t           pulseEnvQ8;    // 当前脉冲包络 [0..255]
    bool              pulsing;       // 是否正处于脉冲窜高阶段
};

/**
 * @brief 壁炉多热源系统（默认 5 个非同步动态热源：1 主 + 2 侧辅 + 2 弱外辅）
 *
 * 特点：
 * - 全静态内存分配，零堆分配。
 * - 每个热源拥有独立非同步相位与平滑摆动曲线，无突兀位置跳变。
 * - 支持独立 Attack-Decay 热量脉冲包络，偶尔产生自然的单股火舌窜高效果。
 */
class FireplaceHeatSources {
public:
    FireplaceHeatSources();

    /**
     * @brief 加载默认的 5 热源壁炉配置（中央主 + 左右辅 + 左右外侧弱辅）
     */
    void loadDefaultLayout();

    /**
     * @brief 替换指定索引的热源配置
     */
    bool setSourceConfig(size_t index, const FireplaceSourceConfig& cfg);

    /**
     * @brief 获取指定索引的热源配置（支持外部微调）
     */
    FireplaceSourceConfig* sourceConfig(size_t index);
    const FireplaceSourceConfig* sourceConfig(size_t index) const;

    inline size_t count() const { return count_; }

    /**
     * @brief 设置全局强度倍率（百分比，100=标准）与脉冲频率倍率（百分比，100=标准）
     */
    void setGlobalScale(uint8_t intensityPct, uint8_t pulseRatePct);

    /**
     * @brief 手动触发某个热源的热量脉冲（index >= count 时自动选择随机热源）
     */
    void triggerPulse(size_t index);

    /**
     * @brief 推进所有热源的连续动态演化与脉冲包络
     */
    void update(uint32_t dtMs, uint16_t simWidth, uint16_t simHeight);

    /**
     * @brief 将所有热源统一注入到同一张 FlameEngine 温度场
     */
    void injectAll(flame::FlameEngine& engine) const;

    /**
     * @brief 读取指定热源的实时状态（供调试 HUD 与 Phase 2B 余烬系统复用）
     */
    const FireplaceSourceRuntime& runtime(size_t index) const;

private:
    struct InternalState {
        int32_t  phaseQ8;         // 连续主相位（Q8.8）
        int32_t  secPhaseQ8;      // 次谐波相位（避免单调正弦循环）
        uint32_t nextPulseWaitMs; // 距离下次偶发脉冲的倒计时
        uint32_t pulseElapsedMs;  // 当前脉冲已持续时间
        bool     pulseActive;
        uint8_t  pulseEnvQ8;      // 当前脉冲包络 [0..255]
    };

    uint32_t nextRand();
    uint32_t randRange(uint32_t minVal, uint32_t maxVal);

    size_t                count_;
    uint8_t               intensityPct_;
    uint8_t               pulseRatePct_;
    uint32_t              rngState_;

    FireplaceSourceConfig configs_[MAX_FIREPLACE_SOURCES];
    InternalState         states_[MAX_FIREPLACE_SOURCES];
    FireplaceSourceRuntime runtimes_[MAX_FIREPLACE_SOURCES];
};

} // namespace scene
