#pragma once
#include <stdint.h>

namespace flame {

// 固定容量上限：支持横屏 80x45 与竖屏 45x80，全程零每帧动态内存分配
static constexpr uint16_t MAX_SIM_WIDTH  = 80;
static constexpr uint16_t MAX_SIM_HEIGHT = 80;
static constexpr uint32_t MAX_SIM_CELLS  = 80 * 45; // 3600 cells (适用于 80x45 或 45x80)

// 定点数约定：Q8.8 (1.0 == 256)
static constexpr int32_t FP_SHIFT = 8;
static constexpr int32_t FP_ONE   = (1 << FP_SHIFT); // 256

// 温度范围：16-bit 无符号定点数 [0, 65535]
static constexpr uint16_t TEMP_MAX = 65535;

/**
 * @brief 单个热源描述（支持多热源壁炉与单热源蜡烛复用）
 */
struct HeatSource {
    int16_t  centerX;    // 热源中心 X（网格坐标，Q8.8 定点数）
    int16_t  centerY;    // 热源中心 Y（网格坐标，Q8.8 定点数）
    int16_t  radiusX;    // 横向半径（网格单元，Q8.8 定点数，> 0）
    int16_t  radiusY;    // 纵向半径（网格单元，Q8.8 定点数，> 0）
    uint16_t intensity;  // 热源峰值温度 [0, 65535]
    uint8_t  flicker;    // 热源脉动幅度 [0, 255]（连续低频调制，非随机噪点）
    uint32_t noiseSeed;  // 独立噪声通道种子（避免多热源同步闪烁）
};

/**
 * @brief 速度场参数配置（支持三尺度连续扰动与火舌分裂调制）
 */
struct VelocityConfig {
    int16_t  upwardSpeed;     // 基础浮力对流速率（Q8.8 格/步，沿浮力方向推动）
    int16_t  buoyancyDirXQ8;  // 浮力方向 X 分量（Q8.8，[-256..+256]，默认 0；重力反方向）
    int16_t  buoyancyDirYQ8;  // 浮力方向 Y 分量（Q8.8，[-256..+256]，默认 -256 竖直向上）
    int16_t  windX;           // 全局横向风力（Q8.8 格/步，正值向右，负值向左）
    int16_t  swayAmpX;        // 超低频大尺度左右摇曳振幅（Q8.8，随高度呈波状传递）
    uint16_t swaySpeed;       // 超低频摇曳时间速率（Q8.8 单位/秒）
    int16_t  lowFreqAmpX;     // 中低频湍流横向振幅（Q8.8，驱动火舌融合与分裂）
    int16_t  lowFreqAmpY;     // 中低频湍流纵向振幅（Q8.8，形成各股火舌高度起伏）
    int16_t  highFreqAmpX;    // 高频边缘扰动横向振幅（Q8.8，细腻边缘波纹）
    int16_t  highFreqAmpY;    // 高频边缘扰动纵向振幅（Q8.8）
    uint16_t lowFreqScale;    // 中低频空间频率（Q8.8 缩放）
    uint16_t highFreqScale;   // 高频空间频率（Q8.8 缩放）
    uint16_t lowFreqSpeed;    // 中低频时间演化速率（Q8.8 单位/秒）
    uint16_t highFreqSpeed;   // 高频时间演化速率（Q8.8 单位/秒）
};

/**
 * @brief 温度场物理参数配置
 */
struct FieldConfig {
    uint8_t  diffusion;       // 温度扩散系数 [0, 255]（0=无扩散，64=适度柔和扩散）
    uint8_t  coolingDecay;    // 比例冷却衰减 [0, 255]（每步乘以 (256 - coolingDecay)/256）
    uint16_t coolingLinear;   // 线性冷却扣除 [0, 65535]（消除低温拖尾，使火舌自然收尖）
    uint16_t topCoolingExtra; // 顶部附加线性冷却（随高度递增，保证火焰顶部柔和消失）
    uint16_t edgeCoolModAmp;  // 空间连续冷却调制振幅（驱动边缘不规则收缩/扩张与火舌分裂）
    uint8_t  buoyancyBoost;   // 温度对上升速度的额外浮力增益 [0, 255]（高温核心上升更快）
};

/**
 * @brief 火焰引擎总配置（聚合速度场与温度场参数，便于场景按需切换）
 */
struct FlameConfig {
    VelocityConfig velocity;
    FieldConfig    field;

    static FlameConfig makeDefault() {
        FlameConfig cfg{};
        // 速度场默认参数：柔和上升 + 连续摇曳 + 多尺度湍流
        cfg.velocity.upwardSpeed    = 295;  // ~1.15 cells/step
        cfg.velocity.buoyancyDirXQ8 = 0;
        cfg.velocity.buoyancyDirYQ8 = -FP_ONE;
        cfg.velocity.windX          = 0;
        cfg.velocity.swayAmpX      = 52;   // ~0.20 cells/step 整体轻柔摇曳
        cfg.velocity.swaySpeed     = 185;
        cfg.velocity.lowFreqAmpX   = 155;  // ~0.60 cells/step
        cfg.velocity.lowFreqAmpY   = 85;   // ~0.33 cells/step
        cfg.velocity.highFreqAmpX  = 70;   // ~0.27 cells/step
        cfg.velocity.highFreqAmpY  = 40;   // ~0.16 cells/step
        cfg.velocity.lowFreqScale  = 34;
        cfg.velocity.highFreqScale = 96;
        cfg.velocity.lowFreqSpeed  = 360;
        cfg.velocity.highFreqSpeed = 820;

        // 温度场默认参数
        cfg.field.diffusion        = 52;
        cfg.field.coolingDecay     = 11;
        cfg.field.coolingLinear    = 420;
        cfg.field.topCoolingExtra  = 900;
        cfg.field.edgeCoolModAmp   = 320;
        cfg.field.buoyancyBoost    = 90;
        return cfg;
    }

    /**
     * @brief Phase 2A/2B 壁炉火焰专用物理预设（连贯合并燃烧 + 自然不对称火舌分裂）
     */
    static FlameConfig makeFireplace() {
        FlameConfig cfg{};
        cfg.velocity.upwardSpeed    = 275;  // ~1.07 cells/step
        cfg.velocity.buoyancyDirXQ8 = 0;
        cfg.velocity.buoyancyDirYQ8 = -FP_ONE;
        cfg.velocity.windX          = 0;
        cfg.velocity.swayAmpX      = 92;   // 明显的大尺度不规则左右摇曳
        cfg.velocity.swaySpeed     = 225;
        cfg.velocity.lowFreqAmpX   = 215;  // 强横向剪切，促使多股火焰融合并随机甩出不对称火舌
        cfg.velocity.lowFreqAmpY   = 128;  // 明显纵向起伏，拉出高低错落的火舌
        cfg.velocity.highFreqAmpX  = 78;
        cfg.velocity.highFreqAmpY  = 48;
        cfg.velocity.lowFreqScale  = 32;   // 更宽的大尺度涡旋，使火焰成团翻滚融合
        cfg.velocity.highFreqScale = 88;
        cfg.velocity.lowFreqSpeed  = 410;
        cfg.velocity.highFreqSpeed = 880;

        cfg.field.diffusion        = 64;   // 增强横向热扩散，消除独立火柱间的冷槽，促进合并燃烧
        cfg.field.coolingDecay     = 11;
        cfg.field.coolingLinear    = 410;
        cfg.field.topCoolingExtra  = 1120;
        cfg.field.edgeCoolModAmp   = 620;  // 强连续冷却调制，在合并火团中上部随机切出不对称火舌
        cfg.field.buoyancyBoost    = 122;
        return cfg;
    }

    /**
     * @brief Phase 3-A 竖屏火柴专用物理预设（单一集中热源、较窄轮廓、明显尖端、敏捷扰动）
     */
    static FlameConfig makeMatchstick() {
        FlameConfig cfg{};
        cfg.velocity.upwardSpeed    = 295;  // 清晰向上的单一热流
        cfg.velocity.buoyancyDirXQ8 = 0;
        cfg.velocity.buoyancyDirYQ8 = -FP_ONE;
        cfg.velocity.windX          = 0;
        cfg.velocity.swayAmpX      = 54;   // 敏捷轻盈的整体微摆
        cfg.velocity.swaySpeed     = 260;
        cfg.velocity.lowFreqAmpX   = 115;  // 比壁炉更收束的横向湍流，维持火柴火焰纤细形态
        cfg.velocity.lowFreqAmpY   = 76;
        cfg.velocity.highFreqAmpX  = 46;
        cfg.velocity.highFreqAmpY  = 28;
        cfg.velocity.lowFreqScale  = 44;
        cfg.velocity.highFreqScale = 104;
        cfg.velocity.lowFreqSpeed  = 480;
        cfg.velocity.highFreqSpeed = 960;

        cfg.field.diffusion        = 34;   // 较低扩散保持清晰的火焰尖端与窄轮廓
        cfg.field.coolingDecay     = 15;   // 较快收束，适配火柴小火焰尺度
        cfg.field.coolingLinear    = 580;
        cfg.field.topCoolingExtra  = 1100;
        cfg.field.edgeCoolModAmp   = 290;
        cfg.field.buoyancyBoost    = 138;  // 高温核心向上拉出明显尖端
        return cfg;
    }

    /**
     * @brief Phase 5 竖屏蜡烛专用物理预设（柔和宁静、收束水滴形、低湍流、优雅拉尖）
     */
    static FlameConfig makeCandle() {
        FlameConfig cfg{};
        cfg.velocity.upwardSpeed    = 265;  // 柔缓稳定的上升浮力
        cfg.velocity.buoyancyDirXQ8 = 0;
        cfg.velocity.buoyancyDirYQ8 = -FP_ONE;
        cfg.velocity.windX          = 0;
        cfg.velocity.swayAmpX       = 34;   // 宁静轻柔的微摆
        cfg.velocity.swaySpeed      = 175;
        cfg.velocity.lowFreqAmpX    = 68;   // 低横向湍流，维持饱满水滴形态
        cfg.velocity.lowFreqAmpY    = 48;
        cfg.velocity.highFreqAmpX   = 26;
        cfg.velocity.highFreqAmpY   = 18;
        cfg.velocity.lowFreqScale   = 40;
        cfg.velocity.highFreqScale  = 96;
        cfg.velocity.lowFreqSpeed   = 320;
        cfg.velocity.highFreqSpeed  = 640;

        cfg.field.diffusion         = 36;   // 温和扩散，边缘柔滑不毛糙
        cfg.field.coolingDecay      = 13;
        cfg.field.coolingLinear     = 520;
        cfg.field.topCoolingExtra   = 980;
        cfg.field.edgeCoolModAmp    = 160;  // 极克制分裂调制，保持单股完整水滴
        cfg.field.buoyancyBoost     = 148;  // 高温核心自然拉出修长尖端
        return cfg;
    }
};

/**
 * @brief 引擎运行时统计信息（用于调试 HUD 与性能分析）
 */
struct FlameStats {
    uint16_t simWidth;
    uint16_t simHeight;
    uint16_t minTemp;
    uint16_t maxTemp;
    uint32_t stepTimeUs;
    uint32_t renderTimeUs;
};

} // namespace flame
