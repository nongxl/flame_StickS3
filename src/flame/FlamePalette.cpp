#include "FlamePalette.h"
#include <string.h>

namespace flame {

FlamePalette::FlamePalette()
    : swapBytes_(false) {
    loadDefaultFire();
}

void FlamePalette::loadDefaultFire() {
    // 黑色 → 深红 → 红色 → 橙色 → 黄色 → 近白色
    static constexpr PaletteStop kDefaultStops[] = {
        {   0,   0,   0,   0 }, // 黑色
        {  28,  32,   2,   0 }, // 极暗红（柔和过渡）
        {  72, 128,  10,   0 }, // 深红
        { 120, 215,  36,   0 }, // 红色
        { 170, 255, 118,   8 }, // 橙色
        { 218, 255, 212,  52 }, // 黄色
        { 255, 255, 250, 228 }  // 近白色
    };
    setStops(kDefaultStops, sizeof(kDefaultStops) / sizeof(kDefaultStops[0]));
}

void FlamePalette::loadFireplace() {
    // Phase 2A 壁炉层次优化调色板：
    // 避免大面积过曝/过饱和，拉开外缘深红、中层橙红、内层橙黄、高温明黄与极少量近白核心的明暗层次
    static constexpr PaletteStop kFireplaceStops[] = {
        {   0,   0,   0,   0 }, // 纯黑背景
        {  22,  18,   1,   0 }, // 极暗红羽化外缘
        {  68,  96,   8,   0 }, // 外缘：深红色
        { 118, 188,  34,   2 }, // 中层：橙红色
        { 168, 240,  96,   6 }, // 内层：橙黄色
        { 212, 255, 178,  26 }, // 高温区：暖黄色
        { 240, 255, 226,  88 }, // 核心外环：亮黄
        { 255, 255, 248, 224 }  // 极少量接近白色的炽热核心（仅最高 6% 温度段）
    };
    setStops(kFireplaceStops, sizeof(kFireplaceStops) / sizeof(kFireplaceStops[0]));
}

void FlamePalette::loadCandle() {
    // Phase 5 蜡烛柔和暖色调色板：柔暗琥珀外缘 -> 暖橙 -> 明亮金黄 -> 奶油白核心
    static constexpr PaletteStop kCandleStops[] = {
        {   0,   0,   0,   0 }, // 纯黑背景
        {  24,  22,   4,   0 }, // 柔暗琥珀羽化外缘
        {  70, 118,  26,   2 }, // 外层暖橙
        { 126, 224,  92,   8 }, // 中层金橙
        { 182, 255, 178,  34 }, // 主体明黄
        { 226, 255, 232, 128 }, // 内核亮奶黄
        { 255, 255, 252, 238 }  // 柔和奶油白核心
    };
    setStops(kCandleStops, sizeof(kCandleStops) / sizeof(kCandleStops[0]));
}

void FlamePalette::loadSpiritBlue() {
    // Phase 6B 实验室酒精灯专用蓝焰调色板：深靛蓝 -> 蓝紫 -> 清澈蓝 -> 浅青白核
    static constexpr PaletteStop kSpiritStops[] = {
        {   0,   0,   0,   0 }, // 纯黑背景
        {  26,   8,   6,  38 }, // 极暗靛蓝外缘
        {  72,  28,  26, 118 }, // 蓝紫过渡外层
        { 128,  36,  92, 215 }, // 清澈实验室蓝主体
        { 186,  72, 178, 252 }, // 亮青蓝内层
        { 232, 168, 232, 255 }, // 浅冰青高温区
        { 255, 232, 248, 255 }  // 柔和淡青白核心
    };
    setStops(kSpiritStops, sizeof(kSpiritStops) / sizeof(kSpiritStops[0]));
}

void FlamePalette::loadForge() {
    // Phase 6C 微型锻炉高温红橙调色板：暗炉红 -> 深炽红 -> 橙红 -> 少量明黄
    static constexpr PaletteStop kForgeStops[] = {
        {   0,   0,   0,   0 },
        {  24,  28,   2,   0 },
        {  76, 132,  12,   0 },
        { 138, 224,  48,   4 },
        { 196, 255, 128,  14 },
        { 238, 255, 206,  64 },
        { 255, 255, 240, 172 }
    };
    setStops(kForgeStops, sizeof(kForgeStops) / sizeof(kForgeStops[0]));
}

void FlamePalette::setStops(const PaletteStop* stops, size_t count) {
    if (stops == nullptr || count == 0) {
        return;
    }

    if (count == 1) {
        const uint16_t c = rgb565(stops[0].r, stops[0].g, stops[0].b);
        for (int i = 0; i < 256; ++i) {
            rawLut_[i] = c;
        }
        rebuildActiveLut();
        return;
    }

    size_t seg = 0;
    for (int i = 0; i < 256; ++i) {
        while (seg + 1 < count && i > stops[seg + 1].pos) {
            ++seg;
        }

        if (i <= stops[0].pos) {
            rawLut_[i] = rgb565(stops[0].r, stops[0].g, stops[0].b);
        } else if (seg + 1 >= count || i >= stops[count - 1].pos) {
            const PaletteStop& last = stops[count - 1];
            rawLut_[i] = rgb565(last.r, last.g, last.b);
        } else {
            const PaletteStop& a = stops[seg];
            const PaletteStop& b = stops[seg + 1];
            const int span = static_cast<int>(b.pos) - static_cast<int>(a.pos);
            if (span <= 0) {
                rawLut_[i] = rgb565(b.r, b.g, b.b);
            } else {
                const int t = i - static_cast<int>(a.pos);
                const uint8_t r = static_cast<uint8_t>(a.r + ((static_cast<int>(b.r) - a.r) * t) / span);
                const uint8_t g = static_cast<uint8_t>(a.g + ((static_cast<int>(b.g) - a.g) * t) / span);
                const uint8_t bl = static_cast<uint8_t>(a.b + ((static_cast<int>(b.b) - a.b) * t) / span);
                rawLut_[i] = rgb565(r, g, bl);
            }
        }
    }

    rebuildActiveLut();
}

void FlamePalette::setRawLut(const uint16_t* lut256) {
    if (lut256 == nullptr) {
        return;
    }
    memcpy(rawLut_, lut256, sizeof(rawLut_));
    rebuildActiveLut();
}

void FlamePalette::setByteSwap(bool enable) {
    if (swapBytes_ == enable) {
        return;
    }
    swapBytes_ = enable;
    rebuildActiveLut();
}

void FlamePalette::rebuildActiveLut() {
    if (swapBytes_) {
        for (int i = 0; i < 256; ++i) {
            activeLut_[i] = swap16(rawLut_[i]);
        }
    } else {
        memcpy(activeLut_, rawLut_, sizeof(activeLut_));
    }
}

} // namespace flame
