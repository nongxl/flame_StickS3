#pragma once
#include <stdint.h>
#include <M5GFX.h>
#include "WoodLifecycleConfig.h"

namespace wood {

/**
 * @brief Phase 2G-A 独立程序化木柴渲染器（FirewoodRenderer）
 *
 * 职责：
 * - 根据 WoodLog（FirewoodEntity）的预计算 7 点弯曲/不规则轮廓与 angle 进行局部坐标变换并绘制。
 * - 绘制层次清晰、适合 240x135 的木材细节：
 *   1. 木柴主体侧面（弯曲、两端粗细差异、局部凹凸）
 *   2. 树皮深浅棕褐渐变、纵向树皮纹与局部剥落天然缺陷
 *   3. 适度木纹线条与不规则木节
 *   4. 带年轮与微裂纹的立体可见端面（依 angle/朝向决定可见端）
 *   5. 兼容 Phase 2F 分段炭化、灰烬覆盖、三态余烬裂纹与受热反光
 * - 全程零动态内存分配，最终全部转换为整数屏幕坐标交给 M5GFX 原生绘图接口。
 */
class FirewoodRenderer {
public:
    /**
     * @brief 绘制单根完整木柴（含局部坐标变换、纹理、可见端面与 Phase 2F 生命周期叠加）
     */
    static void drawLog(lgfx::LovyanGFX& dst,
                        const WoodLog& log,
                        uint8_t rimHeatQ8,
                        uint8_t underEmberQ8,
                        float surfaceLight = 1.0f);

private:
    static void localToScreen(const WoodLog& log,
                              float dropY,
                              float cosA, float sinA,
                              float localX, float localY,
                              int16_t& outX, int16_t& outY);

    static void drawVisibleEndFace(lgfx::LovyanGFX& dst,
                                   const WoodLog& log,
                                   float dropY,
                                   float cosA, float sinA,
                                   float endChar,
                                   float endLightMul);

    static uint16_t lerpRgb565(uint8_t r0, uint8_t g0, uint8_t b0,
                               uint8_t r1, uint8_t g1, uint8_t b1,
                               float t);
    static uint16_t crackGlowColor(float glow);
};

} // namespace wood
