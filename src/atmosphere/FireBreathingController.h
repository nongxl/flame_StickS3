#pragma once
#include <stdint.h>
#include "../interaction/FireStateController.h"

namespace atmosphere {

/**
 * @brief 呼吸控制器的场景运行模式
 */
enum class BreathProfile : uint8_t {
    FIREPLACE  = 0, // 横屏壁炉：多热源轻微不同步呼吸 + 遵循 Gentle/Roaring/Ember 约束
    MATCHSTICK = 1, // 竖屏火柴：敏捷轻盈的单火苗呼吸，响应快于壁炉
};

/**
 * @brief Phase 4B 自然呼吸与生命节律输出参数（壁炉与蜡烛共享统一接口）
 */
struct FireBreathParams {
    float breathIntensity;   // 当前归一化呼吸能量 [0.0..1.0]
    float flameEnergy;       // 火焰整体综合能量 [0.0..1.35]
    float brightnessFactor;  // 亮度调节倍率 [0.75..1.18]
    float heightFactor;      // 火焰高度调节倍率（顶部响应强于根部，避免等比缩放）
    float heatFactor;        // 热源强度调节倍率
    float glowFactor;        // 光晕与环境照明调节倍率
    float tipSwayNorm;       // 细微非周期尖端摆动 [-1.0..+1.0]（主要用于蜡烛尖端与火舌）
};

/**
 * @brief Phase 4B 多时间尺度自然呼吸控制器
 *
 * 三层时间尺度：
 * 1. 慢速生命节律（6~11 秒非周期二维平滑噪声，绝不用单一固定正弦）
 * 2. 中速燃烧起伏（2.5~4.5 秒次级平滑噪声，高度/亮度/热量呈现非等比差异响应）
 * 3. 快速局部扰动继续由 FlameEngine 负责，不重复叠加随机噪点
 *
 * 与 Phase 2E 声音交互分层协作：
 * - 呼吸控制器提供自主基础生命节律；
 * - 麦克风活跃度叠加轻微受控扰动（绝不让瞬时尖峰直接拉爆参数）；
 * - Roaring / Gentle / Ember 状态约束允许的能量范围。
 */
class FireBreathingController {
public:
    FireBreathingController();

    /**
     * @brief 切换场景配置并平滑初始化（避免切场景时亮度/高度突变）
     */
    void setProfile(BreathProfile profile);

    /**
     * @brief 使用 deltaTime 推进多尺度呼吸演化并限制最大变化速率
     */
    void update(uint32_t dtMs,
                interaction::FireMode fireMode,
                float soundActivity);

    inline const FireBreathParams& params() const { return out_; }
    inline BreathProfile profile() const { return profile_; }

    /**
     * @brief 获取壁炉不同热源的轻微不同步呼吸偏移 [-0.12..+0.12]
     */
    float sourcePhaseOffset(uint8_t sourceIndex) const;

private:
    static float approachSlew(float cur, float target, float dtSec, float tauSec, float maxRatePerSec);

    BreathProfile    profile_;
    FireBreathParams out_;

    int32_t slowPhaseQ8_;
    int32_t medPhaseQ8_;
    int32_t swayPhaseQ8_;
    int32_t driftPhaseQ8_;
};

} // namespace atmosphere
