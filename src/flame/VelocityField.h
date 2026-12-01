#pragma once
#include <stdint.h>
#include "FlameConfig.h"

namespace flame {

// 半分辨率粗网格上限（用于缓存中低频噪声，降低 75% 噪声采样开销）
static constexpr uint16_t MAX_COARSE_W     = (MAX_SIM_WIDTH  + 3) / 2;
static constexpr uint16_t MAX_COARSE_H     = (MAX_SIM_HEIGHT + 3) / 2;
static constexpr uint32_t MAX_COARSE_CELLS = MAX_COARSE_W * MAX_COARSE_H;

/**
 * @brief 二维多尺度连续速度场与冷却调制场（全定点整数实现）
 *
 * 性能优化与视觉升级（Phase 2A）：
 * 1. 超低频整体摇曳（Sway）：按行预计算 1D 波列（仅 height 次），随高度传递相位延迟。
 * 2. 中低频湍流与冷却调制：在 1/2 粗网格上采样 2D 平滑值噪声并双线性展开到全网格，
 *    将最耗时的 2D 噪声计算量降低至 1/4，同时输出连续的 coolMod_ 供火焰边缘收缩扩张与火舌分裂。
 * 3. 高频边缘扰动：使用 256 项预计算正弦 LUT 叠加双方向行波，零哈希开销、连续无像素噪点。
 *
 * 约定：屏幕坐标系中 y=0 为顶部，y=height-1 为底部；
 * 因此向上对流表现为 vy < 0，向右风力表现为 vx > 0。
 */
class VelocityField {
public:
    VelocityField();

    /**
     * @brief 初始化或调整速度场网格尺寸（静态缓冲区，不触发堆分配）
     */
    bool init(uint16_t width, uint16_t height);

    /**
     * @brief 更新速度场与冷却调制场时间演化
     * @param dtMs 距离上一帧的时间间隔（毫秒）
     * @param cfg  速度场配置参数
     */
    void update(uint32_t dtMs, const VelocityConfig& cfg);

    inline int16_t vxAt(uint16_t x, uint16_t y) const {
        return vx_[static_cast<uint32_t>(y) * width_ + x];
    }

    inline int16_t vyAt(uint16_t x, uint16_t y) const {
        return vy_[static_cast<uint32_t>(y) * width_ + x];
    }

    inline const int16_t* vxData() const { return vx_; }
    inline const int16_t* vyData() const { return vy_; }

    /**
     * @brief 空间连续冷却调制场 [-128, +127]，正值表示局部加速冷却（收缩/分裂），负值表示减速冷却（扩张/窜高）
     */
    inline const int8_t* coolModData() const { return coolMod_; }

    inline uint16_t width() const { return width_; }
    inline uint16_t height() const { return height_; }

    /**
     * @brief 采样连续二维平滑值噪声（供热源脉动等模块复用），返回 [-256, +255]
     */
    static int16_t sampleSmoothNoise2D(int32_t xQ8, int32_t yQ8, uint32_t seed);

    /**
     * @brief 256 级快速定点正弦查表，phase 为 [0, 255]（自动取模），返回 [-256, +256]
     */
    static int16_t fastSinQ8(int32_t phase);

    inline int32_t lowPhase() const { return phaseLowQ8_; }
    inline int16_t buoyancyDirXQ8() const { return buoyancyDirXQ8_; }
    inline int16_t buoyancyDirYQ8() const { return buoyancyDirYQ8_; }

private:
    static int16_t hashLattice(int32_t ix, int32_t iy, uint32_t seed);

    uint16_t width_;
    uint16_t height_;
    int16_t  buoyancyDirXQ8_;
    int16_t  buoyancyDirYQ8_;

    // 累积时间相位（Q8.8），随 dt 连续递增
    int32_t phaseSwayQ8_;
    int32_t phaseLowQ8_;
    int32_t phaseHighQ8_;

    // 半分辨率噪声缓存（约 41*24*3*2 ≈ 5.9 KB，大幅节省每帧 CPU）
    int16_t coarseLowX_[MAX_COARSE_CELLS];
    int16_t coarseLowY_[MAX_COARSE_CELLS];
    int16_t coarseCool_[MAX_COARSE_CELLS];

    // 静态全分辨率速度场与冷却调制场（无动态内存分配）
    int16_t vx_[MAX_SIM_CELLS];
    int16_t vy_[MAX_SIM_CELLS];
    int8_t  coolMod_[MAX_SIM_CELLS];
};

} // namespace flame
