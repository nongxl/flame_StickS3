#pragma once
#include <stdint.h>
#include "FireBreathingController.h"

namespace atmosphere {

/**
 * @brief Phase 4D 统一场景氛围参数（只控制视觉表现，不替代燃料和声音状态机）
 */
struct AtmosphereParams {
    float atmosphereIntensity; // 整体氛围光影强度 [0.5..1.3]
    float ambientWarmth;       // 环境暖色调饱和度 [0.6..1.2]
    float lightDiffusion;      // 光晕扩散柔和度 [0.6..1.3]
    float breathEnergy;        // 当前同步呼吸能量
    float visualStability;     // 视觉稳定性（越高越宁静克制）

    static AtmosphereParams makeFireplace() {
        AtmosphereParams a{};
        a.atmosphereIntensity = 1.00f;
        a.ambientWarmth       = 1.00f;
        a.lightDiffusion      = 1.00f;
        a.breathEnergy        = 0.90f;
        a.visualStability     = 0.82f;
        return a;
    }

    static AtmosphereParams makeMatchstick() {
        AtmosphereParams a{};
        a.atmosphereIntensity = 0.92f;
        a.ambientWarmth       = 0.98f;
        a.lightDiffusion      = 0.94f;
        a.breathEnergy        = 0.95f;
        a.visualStability     = 0.90f;
        return a;
    }

    static AtmosphereParams makeCandle() {
        AtmosphereParams a{};
        a.atmosphereIntensity = 0.96f;
        a.ambientWarmth       = 1.04f;
        a.lightDiffusion      = 1.02f;
        a.breathEnergy        = 0.96f;
        a.visualStability     = 0.94f;
        return a;
    }
};

/**
 * @brief 光照系统输出的分层光能（不同通道拥有不同响应滞后，避免同步闪烁）
 */
struct LightingState {
    float flameGlow;       // 火焰外部近场光晕能量（响应略慢于火焰）
    float ambientGlow;     // 远场环境暖光能量（变化最平滑）
    float surfaceLighting; // 木柴 / 蜡烛表面受光能量（带轻微滞后）
    float emberGlow;       // 余烬独立低强度红光能量
    float lightEnergy;     // 统一光照综合能量
};

enum class LightingProfile : uint8_t {
    FIREPLACE  = 0, // 横屏 240x135（60x34 粗网格：火焰外部光晕 + 底部暖橙反光）
    MATCHSTICK = 1, // 竖屏 135x240（34x60 粗网格：跟随燃烧前沿与火焰移动的局部暖光）
};

/**
 * @brief Phase 4C / 4D 统一火焰光晕与环境照明系统（替代单一 AmbientGlow，壁炉与蜡烛共享）
 *
 * 特点：
 * - 使用 1/4 分辨率静态预计算径向衰减掩码（2040 字节，零动态分配、零全屏高斯模糊）。
 * - 64 级低饱和暖橙/暖琥珀预烘焙 RGB565 LUT，避免霓虹感、硬边与过曝，保持阴影接近纯黑。
 * - 不同光照层拥有独立惯性时间常数，随 Phase 4B 呼吸自然起伏而不同步闪烁。
 */
class FireLightingSystem {
public:
    static constexpr uint16_t kMaxMaskCells = 60 * 34; // 2040 bytes，同时兼容 60x34 与 34x60

    FireLightingSystem();

    /**
     * @brief 切换光照模式并重建 1/4 分辨率径向衰减表（仅在场景切换时调用一次）
     */
    void configure(LightingProfile profile, const AtmosphereParams& atmo);

    /**
     * @brief 设置外部状态机缩放倍率（Q8.8，256=1.0，支持 0=完全黑暗）
     */
    inline void setExternalScaleQ8(uint16_t scaleQ8) { externalScaleQ8_ = scaleQ8; }

    /**
     * @brief 设置局部光晕中心偏移（像素，用于火柴燃烧前沿沿木杆向下移动或重力偏移时动态跟随）
     */
    inline void setDynamicOffsetPx(float offsetXPx, float offsetYPx) {
        targetDynOffsetXCells_ = offsetXPx * 0.25f;
        targetDynOffsetYCells_ = offsetYPx * 0.25f;
    }

    /**
     * @brief 设置火焰浮力倾斜方向（由 IMU 重力反方向驱动，使背景光晕形态与重心随火焰自然偏斜）
     * @param buoyX 水平浮力方向 [-1..+1]（+1 向右倾斜，-1 向左倾斜）
     * @param buoyY 垂直浮力方向 [-1..+1]（-1 竖直向上，+1 倒置向下）
     */
    inline void setBuoyancyTilt(float buoyX, float buoyY) {
        targetBuoyX_ = buoyX;
        targetBuoyY_ = buoyY;
    }

    /**
     * @brief 更新分层光照惯性、重心微移与边缘非周期微动
     */
    void update(uint32_t dtMs,
                const FireBreathParams& breath,
                uint8_t leftHeatQ8,
                uint8_t centerHeatQ8,
                uint8_t rightHeatQ8,
                uint8_t emberHeatQ8);

    /**
     * @brief 将背景与火焰外部柔和光晕写入 RGB565 帧缓冲（自动覆盖需合成区域）
     * @param outStartY 返回光晕实际起始行（其上方保持纯黑，零额外合成开销）
     */
    void drawBackgroundGlow(uint16_t* dstRgb565,
                            uint16_t dstW,
                            uint16_t dstH,
                            bool byteSwap,
                            uint16_t& outStartY) const;

    inline const LightingState& state() const { return state_; }
    inline const AtmosphereParams& atmosphere() const { return atmo_; }
    inline uint16_t glowStartY() const { return glowStartY_; }

private:
    void buildFireplaceMask();
    void buildMatchstickMask();
    void rebuildColorLut(bool byteSwap) const;

    static float smoothExp(float cur, float target, float dtSec, float tauSec);

    LightingProfile  profile_;
    AtmosphereParams atmo_;
    LightingState    state_;

    uint16_t maskW_;
    uint16_t maskH_;
    uint16_t glowStartY_;
    uint8_t  mask_[kMaxMaskCells]; // 静态 2.0 KB 预计算径向衰减掩码

    float    shiftXCells_;           // 光晕水平重心缓慢微移
    float    dynamicOffsetXCells_;   // 外部动态光心水平偏移（粗网格格数，平滑后）
    float    dynamicOffsetYCells_;   // 外部动态光心垂直偏移（粗网格格数，平滑后）
    float    targetDynOffsetXCells_; // 目标动态光心水平偏移
    float    targetDynOffsetYCells_; // 目标动态光心垂直偏移
    float    targetBuoyX_;           // 目标浮力水平方向 [-1..+1]
    float    targetBuoyY_;           // 目标浮力垂直方向 [-1..+1]
    float    smoothBuoyX_;           // 平滑后浮力水平方向（驱动光晕倾斜剪切）
    float    smoothBuoyY_;           // 平滑后浮力垂直方向
    int32_t  edgeNoisePhaseQ8_;      // 光晕边缘非周期微幅变化相位
    uint16_t externalScaleQ8_;

    mutable uint16_t colorLut_[64];
    mutable bool     lutBuilt_;
    mutable bool     lutSwapped_;
    mutable LightingProfile lutProfile_;
};

} // namespace atmosphere
