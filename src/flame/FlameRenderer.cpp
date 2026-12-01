#include "FlameRenderer.h"

namespace flame {

FlameRenderer::FlameRenderer()
    : cachedSrcW_(0),
      cachedDstW_(0) {}

void FlameRenderer::ensureXCache(uint16_t srcW, uint16_t dstW) {
    if (cachedSrcW_ == srcW && cachedDstW_ == dstW) {
        return;
    }

    cachedSrcW_ = srcW;
    cachedDstW_ = dstW;

    if (srcW <= 1 || dstW <= 1) {
        for (uint16_t x = 0; x < dstW; ++x) {
            x0_[x] = 0;
            x1_[x] = 0;
            wx_[x] = 0;
        }
        return;
    }

    // Q16.16 定点步长：将 [0, dstW - 1] 均匀映射到 [0, srcW - 1]
    const uint32_t stepX = (static_cast<uint32_t>(srcW - 1) << 16) / (dstW - 1);
    uint32_t accum = 0;
    for (uint16_t x = 0; x < dstW; ++x) {
        uint16_t ix = static_cast<uint16_t>(accum >> 16);
        uint16_t ix1 = (ix + 1 < srcW) ? static_cast<uint16_t>(ix + 1) : ix;
        uint8_t  frac = static_cast<uint8_t>((accum >> 8) & 0xFFu);

        x0_[x] = ix;
        x1_[x] = ix1;
        wx_[x] = frac;
        accum += stepX;
    }
}

bool FlameRenderer::render(const FlameField& field,
                           const FlamePalette& palette,
                           uint16_t* dstRgb565,
                           uint16_t dstW,
                           uint16_t dstH,
                           uint16_t dstStride) {
    return renderWithBackLayer(field, palette, dstRgb565, dstW, dstH, dstH, dstStride);
}

namespace {

// 轻量 RGB565 饱和加色混合（自动适配是否字节序交换），仅作用于后景木柴被暗红火焰边缘舔舐的少量像素
inline uint16_t addBlendRgb565(uint16_t bg, uint16_t fg, bool swapped) {
    if (swapped) {
        bg = FlamePalette::swap16(bg);
        fg = FlamePalette::swap16(fg);
    }

    uint32_t r = ((bg >> 11) & 0x1Fu) + ((fg >> 11) & 0x1Fu);
    uint32_t g = ((bg >>  5) & 0x3Fu) + ((fg >>  5) & 0x3Fu);
    uint32_t b = ( bg        & 0x1Fu) + ( fg        & 0x1Fu);

    if (r > 31u) r = 31u;
    if (g > 63u) g = 63u;
    if (b > 31u) b = 31u;

    uint16_t out = static_cast<uint16_t>((r << 11) | (g << 5) | b);
    return swapped ? FlamePalette::swap16(out) : out;
}

} // namespace

bool FlameRenderer::renderWithBackLayer(const FlameField& field,
                                        const FlamePalette& palette,
                                        uint16_t* dstRgb565,
                                        uint16_t dstW,
                                        uint16_t dstH,
                                        uint16_t compositeStartY,
                                        uint16_t dstStride) {
    const uint16_t srcW = field.width();
    const uint16_t srcH = field.height();

    if (dstRgb565 == nullptr || srcW == 0 || srcH == 0 ||
        dstW == 0 || dstH == 0 || dstW > MAX_RENDER_WIDTH || srcW > MAX_SIM_WIDTH) {
        return false;
    }

    if (dstStride == 0) {
        dstStride = dstW;
    }

    ensureXCache(srcW, dstW);

    const uint16_t* fieldData = field.data();
    const uint16_t* lut       = palette.lut();
    const bool      swapped   = palette.byteSwap();

    const uint32_t stepY = (srcH > 1 && dstH > 1)
                               ? ((static_cast<uint32_t>(srcH - 1) << 16) / (dstH - 1))
                               : 0u;
    uint32_t accumY = 0;

    for (uint16_t dy = 0; dy < dstH; ++dy) {
        const uint16_t iy  = static_cast<uint16_t>(accumY >> 16);
        const uint16_t iy1 = (iy + 1 < srcH) ? static_cast<uint16_t>(iy + 1) : iy;
        const int32_t  wy  = static_cast<int32_t>((accumY >> 8) & 0xFFu);
        accumY += stepY;

        const uint16_t* srcRow0 = fieldData + static_cast<uint32_t>(iy)  * srcW;
        const uint16_t* srcRow1 = fieldData + static_cast<uint32_t>(iy1) * srcW;

        // Pass 1：纵向插值（仅 srcW 次）
        if (wy == 0 || iy == iy1) {
            for (uint16_t sx = 0; sx < srcW; ++sx) {
                rowTemp_[sx] = srcRow0[sx];
            }
        } else {
            for (uint16_t sx = 0; sx < srcW; ++sx) {
                const int32_t a = srcRow0[sx];
                const int32_t b = srcRow1[sx];
                rowTemp_[sx] = static_cast<uint16_t>(a + (((b - a) * wy) >> 8));
            }
        }

        // Pass 2：横向插值 + 查表
        uint16_t* outRow = dstRgb565 + static_cast<uint32_t>(dy) * dstStride;
        if (dy < compositeStartY) {
            // 快速路径：上半屏直接覆写，零额外开销
            for (uint16_t dx = 0; dx < dstW; ++dx) {
                const int32_t t0 = rowTemp_[x0_[dx]];
                const int32_t t1 = rowTemp_[x1_[dx]];
                const int32_t temp = t0 + (((t1 - t0) * static_cast<int32_t>(wx_[dx])) >> 8);
                outRow[dx] = lut[static_cast<uint32_t>(temp) >> 8];
            }
        } else {
            // 底部木柴带：仅对非黑背景像素做前景火焰覆盖/加色过渡
            for (uint16_t dx = 0; dx < dstW; ++dx) {
                const int32_t t0 = rowTemp_[x0_[dx]];
                const int32_t t1 = rowTemp_[x1_[dx]];
                const uint8_t t8 = static_cast<uint8_t>(
                    static_cast<uint32_t>(t0 + (((t1 - t0) * static_cast<int32_t>(wx_[dx])) >> 8)) >> 8
                );
                const uint16_t bg = outRow[dx];
                if (bg == 0u || t8 >= 152u) {
                    // 纯黑背景或明亮火焰主体直接写入，杜绝色溢与过曝
                    outRow[dx] = lut[t8];
                } else if (t8 > 14u) {
                    // 暗红至橙红外焰与环境光/后景木柴平滑加色过渡，消除硬边界
                    outRow[dx] = addBlendRgb565(bg, lut[t8], swapped);
                }
                // t8 <= 14 时保留背景环境光或后景木柴像素
            }
        }
    }

    return true;
}

} // namespace flame
