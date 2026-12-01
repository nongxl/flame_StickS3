#pragma once
#include <stddef.h>
#include <stdint.h>

namespace flame {

/**
 * @brief 调色板颜色控制点
 */
struct PaletteStop {
    uint8_t pos; // 位置 [0, 255]
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

/**
 * @brief 温度到 RGB565 的 256 级查找表调色板
 *
 * 支持：
 * - 默认自然火焰渐变：黑 → 深红 → 红色 → 橙色 → 黄色 → 近白色
 * - 自定义控制点渐变（便于后续 FireplaceScene / CandleScene 替换调色板）
 * - 可选字节序交换（预烘焙进 LUT，渲染时零额外开销直接适配 SPI TFT DMA）
 */
class FlamePalette {
public:
    FlamePalette();

    /**
     * @brief 加载默认自然火焰调色板
     */
    void loadDefaultFire();

    /**
     * @brief 加载 Phase 2A 壁炉层次优化调色板：
     *        黑 → 深红外缘 → 橙红中层 → 橙黄内层 → 明黄高温区 → 极少量近白核心
     */
    void loadFireplace();

    /**
     * @brief 加载 Phase 5 蜡烛专用柔和暖色调色板：
     *        黑 → 柔暗琥珀外缘 → 暖橙中层 → 明亮金黄主体 → 奶油白核心
     */
    void loadCandle();

    /**
     * @brief 加载 Phase 6B 酒精灯专用透明蓝焰调色板：
     *        黑 → 深靛蓝 → 蓝紫 → 实验室清澈蓝 → 浅青蓝核心（绝无橙黄主色）
     */
    void loadSpiritBlue();

    /**
     * @brief 加载 Phase 6C 微型锻炉高温炭火调色板：
     *        黑 → 暗炉红 → 炽红 → 亮橙红 → 少量锻炉明黄
     */
    void loadForge();

    /**
     * @brief 通过有序控制点生成 256 级 RGB565 查找表
     */
    void setStops(const PaletteStop* stops, size_t count);

    /**
     * @brief 直接导入外部 256 级标准 RGB565 查找表
     */
    void setRawLut(const uint16_t* lut256);

    /**
     * @brief 设置输出 RGB565 是否进行高低字节交换（M5GFX 16-bit Sprite 内部缓冲需设为 true）
     */
    void setByteSwap(bool enable);
    inline bool byteSwap() const { return swapBytes_; }

    /**
     * @brief 通过 8-bit 归一化温度 [0, 255] 查询 RGB565 颜色
     */
    inline uint16_t colorAt8(uint8_t temp8) const { return activeLut_[temp8]; }

    /**
     * @brief 通过 16-bit 温度 [0, 65535] 查询 RGB565 颜色
     */
    inline uint16_t colorAt16(uint16_t temp16) const { return activeLut_[temp16 >> 8]; }

    /**
     * @brief 获取当前生效的 256 项查找表指针（渲染热循环直接查表）
     */
    inline const uint16_t* lut() const { return activeLut_; }

    /**
     * @brief 888 转标准 RGB565 辅助函数
     */
    static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
        return static_cast<uint16_t>(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
    }

    static inline uint16_t swap16(uint16_t v) {
        return static_cast<uint16_t>((v >> 8) | (v << 8));
    }

private:
    void rebuildActiveLut();

    bool     swapBytes_;
    uint16_t rawLut_[256];     // 标准 RGB565
    uint16_t activeLut_[256];  // 实际输出表（根据 swapBytes_ 预烘焙）
};

} // namespace flame
