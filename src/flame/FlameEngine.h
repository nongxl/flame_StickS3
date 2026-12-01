#pragma once
#include <stdint.h>
#include "FlameConfig.h"
#include "VelocityField.h"
#include "FlameField.h"
#include "FlamePalette.h"
#include "FlameRenderer.h"

namespace flame {

/**
 * @brief FlameEngine 核心火焰模拟引擎门面
 *
 * 组合 VelocityField + FlameField + FlamePalette + FlameRenderer，
 * 自身不依赖任何显示驱动或 Arduino API，便于：
 * - Phase 1 独立调试与性能验证
 * - Phase 2 FireplaceScene（多热源、木柴余烬、火星叠加）复用
 * - Phase 3 CandleScene（窄热源、蓝色根部调色板、竖屏水滴火焰）复用
 */
class FlameEngine {
public:
    FlameEngine();

    /**
     * @brief 初始化引擎网格尺寸与配置
     */
    bool init(uint16_t simWidth, uint16_t simHeight, const FlameConfig& cfg = FlameConfig::makeDefault());

    /**
     * @brief 切换模拟分辨率（例如横屏 80x45 <-> 竖屏 45x80），保留当前配置与调色板
     */
    bool resize(uint16_t simWidth, uint16_t simHeight);

    /**
     * @brief 重置温度场
     */
    void clear();

    /**
     * @brief 注入一个动态热源（建议在每帧 step() 之前调用，支持多次调用实现多热源融合）
     */
    void injectHeat(const HeatSource& source);

    /**
     * @brief 推进一帧物理模拟（更新速度场 -> 对流/扩散/冷却温度场）
     * @param dtMs 帧间隔（毫秒）
     */
    void step(uint32_t dtMs);

    /**
     * @brief 将当前温度场双线性插值渲染为 RGB565
     */
    bool render(uint16_t* dstRgb565, uint16_t dstW, uint16_t dstH, uint16_t dstStride = 0);

    /**
     * @brief 带底部后景层局部合成的渲染（Phase 2B 后方木柴置于火焰之后）
     */
    bool renderWithBackLayer(uint16_t* dstRgb565,
                             uint16_t dstW,
                             uint16_t dstH,
                             uint16_t compositeStartY,
                             uint16_t dstStride = 0);

    // 参数配置访问
    inline void setConfig(const FlameConfig& cfg) { config_ = cfg; }
    inline FlameConfig& config() { return config_; }
    inline const FlameConfig& config() const { return config_; }

    // 子模块访问（便于后续场景深度定制）
    inline FlameField& field() { return field_; }
    inline const FlameField& field() const { return field_; }
    inline VelocityField& velocity() { return velocity_; }
    inline const VelocityField& velocity() const { return velocity_; }
    inline FlamePalette& palette() { return palette_; }
    inline const FlamePalette& palette() const { return palette_; }
    inline FlameRenderer& renderer() { return renderer_; }

    // 运行统计（供 HUD 显示）
    FlameStats stats() const;

    // 外部可写入耗时统计（保持引擎本身不强绑定 micros()）
    inline void setTimingUs(uint32_t stepUs, uint32_t renderUs) {
        lastStepUs_   = stepUs;
        lastRenderUs_ = renderUs;
    }

private:
    FlameConfig   config_;
    VelocityField velocity_;
    FlameField    field_;
    FlamePalette  palette_;
    FlameRenderer renderer_;

    uint32_t lastStepUs_;
    uint32_t lastRenderUs_;
};

} // namespace flame
