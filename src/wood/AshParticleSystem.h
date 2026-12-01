#pragma once
#include <stdint.h>
#include <M5GFX.h>
#include "WoodLifecycleConfig.h"

namespace wood {

class EmberBed;

/**
 * @brief Phase 2F-B 轻质灰烬脱落粒子系统（与 SparkSystem 完全独立）
 *
 * 特点：
 * - 固定数组（24 颗），零动态内存分配。
 * - 仅从灰烬覆盖较高、附着度下降的木柴段稀疏脱落，或在断裂/添柴扰动时产生少量灰屑。
 * - 轻质缓慢向下飘落 + 连续微弱横向漂移，绝不像火星一样高速向上飞散。
 * - 落到 EmberBed 表面后消失并将质量计入底部灰烬沉积。
 */
class AshParticleSystem {
public:
    AshParticleSystem();

    void reset();

    /**
     * @brief 从指定木柴表面位置脱落一颗轻质灰烬碎屑
     */
    void spawnFlake(float px, float py, int16_t windXQ8, bool gentlePuff = false);

    /**
     * @brief 在指定位置产生少量灰烬扰动（断裂或新木柴落入时调用，克制不夸张）
     */
    void spawnDisturbance(float cx, float cy, uint8_t count, int16_t windXQ8);

    /**
     * @brief 推进灰烬碎屑缓慢飘落，并在接触余烬床表面时写入沉积
     */
    void update(uint32_t dtMs, int16_t windXQ8, EmberBed& bed);

    /**
     * @brief 使用 M5GFX 原生接口绘制灰白/灰褐轻质灰屑
     */
    void draw(lgfx::LovyanGFX& dst) const;

    uint8_t activeCount() const;

private:
    struct AshFlake {
        float    x;
        float    y;
        float    vx;
        float    vy;
        uint16_t lifeMs;
        uint16_t maxLifeMs;
        uint8_t  shade;     // 灰白/浅灰/灰褐变化 [0..255]
        uint8_t  size;      // 1 或 2 像素
        uint8_t  driftSeed;
        bool     active;
    };

    uint32_t nextRand();
    float    randFloat(float minV, float maxV);

    AshFlake flakes_[MAX_ASH_PARTICLES];
    uint32_t rngState_;
    int32_t  timePhaseQ8_;
};

} // namespace wood
