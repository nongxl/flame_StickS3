#pragma once
#include <stdint.h>
#include "FlameConfig.h"
#include "VelocityField.h"

namespace flame {

/**
 * @brief 二维火焰温度场（双缓冲 + 半拉格朗日对流 + 扩散 + 冷却）
 *
 * 特点：
 * - 前后双缓冲静态分配，杜绝每帧堆内存分配。
 * - 半拉格朗日回溯采样（Semi-Lagrangian Advection）+ 定点双线性插值，
 *   消除传统元胞自动机/DOOM Fire 的像素闪烁与锯齿。
 * - 支持任意位置、任意尺寸的柔和热源注入，方便后续多热源壁炉与单热源蜡烛复用。
 */
class FlameField {
public:
    FlameField();

    /**
     * @brief 初始化或调整温度场网格尺寸并清零
     */
    bool init(uint16_t width, uint16_t height);

    /**
     * @brief 清空当前温度场
     */
    void clear();

    /**
     * @brief 向当前温度场注入柔和椭圆形热源（采用二次抛物线衰减轮廓）
     * @param source    热源描述
     * @param phaseQ8   用于热源连续脉动的时间相位（可传入 VelocityField::lowPhase()）
     */
    void injectHeat(const HeatSource& source, int32_t phaseQ8 = 0);

    /**
     * @brief 执行单步流体温度场演化（对流 + 扩散 + 冷却 + 交换前后缓冲）
     */
    void step(const VelocityField& vel, const FieldConfig& cfg);

    inline uint16_t width() const { return width_; }
    inline uint16_t height() const { return height_; }
    inline const uint16_t* data() const { return front_; }
    inline uint16_t at(uint16_t x, uint16_t y) const {
        return front_[static_cast<uint32_t>(y) * width_ + x];
    }

    inline uint16_t minTemp() const { return minTemp_; }
    inline uint16_t maxTemp() const { return maxTemp_; }

private:
    uint16_t sampleBilinear(int32_t xQ8, int32_t yQ8) const;

    uint16_t width_;
    uint16_t height_;

    uint16_t* front_;
    uint16_t* back_;

    uint16_t minTemp_;
    uint16_t maxTemp_;

    // 静态双缓冲（3600 * 2 * 2 = 14.4 KB）
    uint16_t bufA_[MAX_SIM_CELLS];
    uint16_t bufB_[MAX_SIM_CELLS];
};

} // namespace flame
