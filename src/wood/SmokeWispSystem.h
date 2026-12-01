#pragma once
#include <stddef.h>
#include <stdint.h>
#include <M5GFX.h>

namespace wood {

/**
 * @brief 壁炉轻柔烟缕系统（复用火柴模式备受欢迎的半透明扭曲细烟视觉风格）
 *
 * 特点：
 * - 固定容量数组（20 槽，约 0.5 KB RAM，零每帧堆分配）。
 * - 克制触发：主要在 EMBER 熄火余温期、新木柴刚落入炭床的引燃前夕、以及木柴断裂瞬间升起；
 *   旺盛明火期保持画面通透不乱产烟。
 * - 缓慢向上飘升、连续平滑噪声左右扭曲漂移、渐宽扩散并柔和淡出，不作为光源。
 */
class SmokeWispSystem {
public:
    static constexpr size_t kMaxWisps = 20;

    SmokeWispSystem();

    void reset();

    /**
     * @brief 在指定位置生成一缕轻烟
     * @param cx        屏幕 X（0..239）
     * @param cy        屏幕 Y（0..134）
     * @param windXQ8   当前全局横向微风（Q8.8）
     * @param alphaMax  基础最大透明度 [30..95]
     */
    void spawnWisp(float cx, float cy, int16_t windXQ8, uint8_t alphaMax = 68u);

    /**
     * @brief 添柴或断裂时的少量引燃青烟（2~4 缕，克制不夸张）
     */
    void spawnPuff(float cx, float cy, uint8_t count, int16_t windXQ8);

    /**
     * @brief 推进全部活跃烟缕的缓慢上升、扭曲漂移与扩散淡出（沿真实重力反方向浮力飘升）
     */
    void update(uint32_t dtMs, int16_t windXQ8, float buoyX = 0.0f, float buoyY = -1.0f);

    /**
     * @brief 使用轻量半透明 RGB565 混合绘制斜向扭曲烟丝（支持 M5Canvas 大端缓冲）
     */
    void draw(M5Canvas& canvas, bool byteSwap) const;

private:
    struct Wisp {
        float    x, y;
        float    vx, vy;
        float    width;
        uint16_t lifeMs;
        uint16_t maxLifeMs;
        uint8_t  baseAlpha;
        uint8_t  driftSeed;
        bool     active;
    };

    uint32_t nextRand();
    float    randFloat(float lo, float hi);

    static uint16_t alphaBlend565(uint16_t bg, uint8_t r, uint8_t g, uint8_t b, uint8_t alphaQ8, bool swapped);

    Wisp     wisps_[kMaxWisps];
    int32_t  timePhaseQ8_;
    uint32_t rngState_;
};

} // namespace wood
