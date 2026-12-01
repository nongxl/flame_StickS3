#pragma once
#include <stdint.h>
#include <M5GFX.h>
#include "WoodLifecycleConfig.h"

namespace wood {

class EmberBed;
class AshParticleSystem;

/**
 * @brief Phase 2F-C 断裂炭块系统（与 SparkSystem 完全独立）
 *
 * 特点：
 * - 固定容量数组（12 块），零每帧动态内存分配。
 * - 继承原木柴分段的炭化、灰烬与温度数据。
 * - 轻量近似重力、旋转与余烬床落地滚动，落地稳定后停止运动更新以节省 CPU。
 * - 不规则炭块断面（深黑炭质 + 裂口暗红余烬 + 外缘灰白灰烬），避免整齐平直切口。
 */
class WoodFragmentSystem {
public:
    WoodFragmentSystem();

    void reset();

    /**
     * @brief 从断裂的木柴分段生成一块独立炭块
     */
    void spawnFromSegment(float cx, float cy,
                          float halfLen, float radius,
                          float initialAngleRad,
                          float charLevel, float ashCoverage,
                          float temperature, float rollDir);

    /**
     * @brief 推进坠落/滚动炭块的近似运动与已稳定炭块的低频缓慢冷却
     */
    void update(uint32_t dtMs,
                bool hasFlame,
                float coolRate,
                float maxAshHeightPx,
                EmberBed& bed,
                AshParticleSystem& ash);

    /**
     * @brief 绘制全部活跃炭块（含已稳定融入余烬床的炭块）
     */
    void draw(lgfx::LovyanGFX& dst) const;

    uint8_t activeCount() const;

private:
    enum class FragState : uint8_t {
        INACTIVE = 0,
        DROPPING = 1,
        ROLLING  = 2,
        SETTLED  = 3,
    };

    struct WoodFragment {
        float     x, y;
        float     vx, vy;
        float     angle;
        float     angVel;
        float     halfLen;
        float     radius;
        float     charLevel;
        float     ashCoverage;
        float     temperature;
        float     impactFlash; // 落地瞬间短暂余烬增强
        float     coolMul;
        uint8_t   jaggedSeed;  // 不规则断面形状种子（创建时固定）
        bool      mergedIntoBed;
        FragState state;
    };

    uint32_t nextRand();
    size_t   allocateSlot();

    WoodFragment frags_[MAX_FRAGMENTS];
    uint32_t     rngState_;
    uint32_t     coolAccumMs_; // 稳定炭块低频冷却节流计时
};

} // namespace wood
