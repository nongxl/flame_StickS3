#pragma once
#include <stdint.h>
#include "FlameConfig.h"
#include "FlameField.h"
#include "FlamePalette.h"

namespace flame {

static constexpr uint16_t MAX_RENDER_WIDTH = 320;

/**
 * @brief 火焰双线性插值渲染器（与显示驱动完全解耦）
 *
 * 将低分辨率二维温度场（如 80x45 / 45x80）通过定点可分离双线性插值
 * 放大至任意目标分辨率（如 240x135 / 135x240），并在插值后通过
 * FlamePalette 查表输出 RGB565。
 *
 * 优化说明：
 * 1. 在温度标量空间先做双线性插值，再查 256 级 RGB565 LUT：
 *    相比先转 RGB565 再插值，避免色彩断层且计算量降低约 3 倍。
 * 2. 利用每行 Y 权重恒定的特性，先对 srcW（<=80）做纵向插值，再对 dstW（<=240）做横向插值，
 *    并缓存横向采样索引与权重，内循环仅需 1 次乘移与 1 次查表。
 * 3. 全程使用静态缓冲，无每帧动态内存分配。
 */
class FlameRenderer {
public:
    FlameRenderer();

    /**
     * @brief 渲染整帧温度场到 RGB565 帧缓冲区
     * @param field     输入温度场
     * @param palette   颜色查找表
     * @param dstRgb565 目标 RGB565 缓冲（至少 dstW * dstH 像素）
     * @param dstW      目标宽度（<= MAX_RENDER_WIDTH）
     * @param dstH      目标高度
     * @param dstStride 目标行步长（像素数，默认 0 表示等于 dstW）
     * @return 是否渲染成功
     */
    bool render(const FlameField& field,
                const FlamePalette& palette,
                uint16_t* dstRgb565,
                uint16_t dstW,
                uint16_t dstH,
                uint16_t dstStride = 0);

    /**
     * @brief 带背景局部合成的火焰渲染（用于 Phase 2B 后景木柴置于火焰之后）
     *
     * 仅对 dy >= compositeStartY 且目标像素非纯黑的区域执行轻量前景火焰覆盖/加色混合，
     * 上半屏保持 100% 直接写入零额外开销，避免全屏透明混合。
     */
    bool renderWithBackLayer(const FlameField& field,
                             const FlamePalette& palette,
                             uint16_t* dstRgb565,
                             uint16_t dstW,
                             uint16_t dstH,
                             uint16_t compositeStartY,
                             uint16_t dstStride = 0);

private:
    void ensureXCache(uint16_t srcW, uint16_t dstW);

    uint16_t cachedSrcW_;
    uint16_t cachedDstW_;

    // 横向双线性采样缓存（仅在尺寸变化时更新）
    uint16_t x0_[MAX_RENDER_WIDTH];
    uint16_t x1_[MAX_RENDER_WIDTH];
    uint8_t  wx_[MAX_RENDER_WIDTH];

    // 当前输出行的纵向插值临时温度缓冲
    uint16_t rowTemp_[MAX_SIM_WIDTH];
};

} // namespace flame
