#pragma once
#include <stdint.h>
#include "FuelSystem.h"

namespace interaction {

/**
 * @brief 壁炉核心燃烧状态
 */
enum class FireMode : uint8_t {
    GENTLE  = 0, // 安静环境：温柔燃烧，慢速耗油
    ROARING = 1, // 持续热闹：旺盛燃烧，加速耗油
    EMBER   = 2, // 燃料耗尽：只剩余烬，锁定等待 BtnA 添柴
};

/**
 * @brief 状态机滞回与过渡配置参数
 */
struct FireControllerConfig {
    float    enterRoaringActivity; // 进入 ROARING 的活跃度阈值（如 0.56）
    float    exitRoaringActivity;  // 退出 ROARING 的活跃度阈值（如 0.34，形成滞回防抖）
    uint32_t enterRoaringHoldMs;   // 持续超过进入阈值的保持时间（ms，防止拍手误触）
    uint32_t exitRoaringHoldMs;    // 持续低于退出阈值的保持时间（ms）
    uint32_t refuelAnimMs;         // BtnA 添柴重燃动画总时长（ms，如 2400ms）
    FuelConfig fuel;

    static FireControllerConfig makeDefault() {
        FireControllerConfig cfg{};
        cfg.enterRoaringActivity = 0.56f;
        cfg.exitRoaringActivity  = 0.34f;
        cfg.enterRoaringHoldMs   = 2200u;
        cfg.exitRoaringHoldMs    = 2500u;
        cfg.refuelAnimMs         = 2400u;
        cfg.fuel                 = FuelConfig::makeDefault();
        return cfg;
    }
};

/**
 * @brief 状态机向 FireplaceScene 输出的平滑视觉参数（完全解耦绘图接口）
 *
 * 不同参数拥有各自独立的平滑时间常数：
 * - flameIntensity / flameHeight / turbulence：响应较快，柔和跟随声音
 * - sparkRate：中等速度跟随
 * - emberBrightness / ambientGlowScale：极慢热惯性变化
 */
struct FireVisualParams {
    float flameIntensity;     // 火焰热源强度倍率 [0.0..1.25]
    float flameHeight;        // 火焰上升高度/浮力倍率 [0.4..1.25]
    float turbulence;         // 湍流、摇曳与分裂倍率 [0.4..1.65]
    float sparkRate;          // 火星产生频率倍率 [0.0..2.2]
    float emberBrightness;    // 余烬亮度倍率 [0.45..1.25]
    float ambientGlowScale;   // 环境光亮度倍率 [0.22..1.15]
    bool  injectHeat;         // 是否注入火焰热源（EMBER 稳态熄灭后为 false）
    bool  refueling;          // 是否正在播放 BtnA 添柴重燃动画
    float refuelProgress;     // 添柴动画进度 [0.0..1.0]
    bool  ignitionSparkEvent; // 添柴引燃瞬间的单帧火星爆发触发标志
};

/**
 * @brief 壁炉交互状态机（GENTLE <-> ROARING -> EMBER -> BtnA 添柴重燃 -> GENTLE）
 */
class FireStateController {
public:
    FireStateController();

    void init(const FireControllerConfig& cfg = FireControllerConfig::makeDefault());

    /**
     * @brief 单帧推进状态机、燃料消耗与多速率视觉参数平滑
     * @param dtMs          实际经过时间（毫秒）
     * @param soundActivity 环境活跃度 [0.0..1.0]
     */
    void update(uint32_t dtMs, float soundActivity);

    /**
     * @brief BtnA 单击添柴请求：
     *        仅在 EMBER 锁定状态且未处于添柴动画中时生效；
     *        在 GENTLE 或 ROARING 状态下调用不会增加燃料。
     * @return 是否成功触发添柴重燃动画
     */
    bool requestRefuel();

    /**
     * @brief 调试辅助：快速将燃料设为低值以验证熄灭与添柴流程
     */
    void debugDrainFuelTo(float fuelValue);

    inline FireMode mode() const { return mode_; }
    inline const char* modeName() const {
        if (refueling_) return "REFUEL";
        switch (mode_) {
            case FireMode::GENTLE:  return "GENTLE";
            case FireMode::ROARING: return "ROARING";
            case FireMode::EMBER:   return "EMBER";
            default:                return "?";
        }
    }

    inline const FuelSystem& fuelSystem() const { return fuel_; }
    inline const FireVisualParams& visualParams() const { return params_; }
    inline const FireControllerConfig& config() const { return cfg_; }

private:
    static float smoothExp(float cur, float target, float dtSec, float tauSec);

    FireControllerConfig cfg_;
    FuelSystem           fuel_;
    FireMode             mode_;
    FireVisualParams     params_;

    uint32_t roaringEnterAccMs_;
    uint32_t roaringExitAccMs_;

    bool     refueling_;
    uint32_t refuelElapsedMs_;
    bool     ignitionSparkFired_;
};

} // namespace interaction
