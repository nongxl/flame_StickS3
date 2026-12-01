#pragma once
#include <stddef.h>
#include <stdint.h>
#include <M5GFX.h>

namespace scene {

class FireplaceHeatSources;

/**
 * @brief Phase 2C 壁炉火星粒子系统（固定数组，零每帧堆分配，全定点整数运算）
 *
 * 设计特点：
 * - 最大 32 颗粒子固定静态数组。
 * - 产生源集中于木柴交错接触区、余烬高温区与偶发局部燃烧爆发（不均匀撒满底边）。
 * - 使用随机间隔控制频率：大部分时间宁静克制，偶发出现明显的局部火星爆发。
 * - 运动采用连续平滑噪声扰动（无逐帧随机跳向），少量粒子允许短暂平滑变向。
 * - 视觉以单像素为主，少量 2 像素与极短高速拖尾，无大面积光晕。
 */
class SparkSystem {
public:
    static constexpr size_t MAX_SPARKS = 48;

    SparkSystem();

    void reset();

    /**
     * @brief 推进火星产生、连续扰动运动、高度与生命周期衰减
     * @param dtMs        帧间隔（毫秒）
     * @param sources     壁炉多热源系统（用于感知偶发热脉冲触发局部火星爆发）
     * @param windXQ8     当前全局横向风力（Q8.8）
     * @param intensityPct 火焰整体热量百分比（用于微调产生克制度）
     * @param screenW     屏幕宽度（240）
     * @param screenH     屏幕高度（135）
     */
    void update(uint32_t dtMs,
                const FireplaceHeatSources& sources,
                int16_t windXQ8,
                uint8_t sparkRatePct,
                uint16_t screenW,
                uint16_t screenH);

    /**
     * @brief 手动在指定位置触发一次小型火星爆发（用于 Phase 2E 添柴引燃瞬间）
     */
    void triggerIgnitionBurst(int16_t centerPx, int16_t centerPy, int16_t windXQ8 = 0);

    /**
     * @brief 添柴砸落撞击柴堆时的强力火花迸射（8~20 颗高速宽扇面金红火星，视觉冲击感强）
     * @param strength 撞击强度 [0.0..1.0]，受木柴重量与撞击速度共同影响
     */
    void triggerImpactBurst(int16_t centerPx, int16_t centerPy, float strength, int16_t windXQ8 = 0);

    /**
     * @brief 使用 M5GFX 原生接口绘制火星粒子与极短拖尾
     */
    void draw(lgfx::LovyanGFX& dst) const;

    /**
     * @brief 当前活跃粒子数量（用于调试观察）
     */
    uint8_t activeCount() const;

    /**
     * @brief 消费本帧是否发生了木柴爆裂/撞击火花事件（用于触发柴火爆裂音效）
     */
    inline bool consumePopEvent() {
        const bool p = popEventPending_;
        popEventPending_ = false;
        return p;
    }

private:
    struct Spark {
        int32_t  xQ8;        // 位置 X（Q8.8 像素）
        int32_t  yQ8;        // 位置 Y（Q8.8 像素）
        int16_t  vxQ8;       // 水平速度（Q8.8 像素/秒）
        int16_t  vyQ8;       // 垂直速度（Q8.8 像素/秒，向上为负）
        uint16_t life;       // 已存活时间（毫秒）
        uint16_t maxLife;    // 最大生命周期（毫秒）
        uint8_t  brightness; // 基础峰值亮度 [0..255]
        uint8_t  size;       // 尺寸：1=单像素，2=两像素
        uint8_t  swirlSeed;  // 连续扰动独立种子
        uint8_t  flags;      // bit0=active, bit1=hasTrail, bit2=canZigzag, bit3=zigzagDone
    };

    static constexpr uint8_t kFlagActive     = 0x01u;
    static constexpr uint8_t kFlagTrail      = 0x02u;
    static constexpr uint8_t kFlagZigzag     = 0x04u;
    static constexpr uint8_t kFlagZigzagDone = 0x08u;

    uint32_t nextRand();
    uint32_t randRange(uint32_t minVal, uint32_t maxVal);
    int32_t  randSigned(int32_t minVal, int32_t maxVal);

    Spark* allocateSlot(bool allowRecycle);
    void spawnOne(int16_t px, int16_t py, bool burstMode, int16_t windXQ8, bool emberDrift = false);
    void spawnAmbient(int16_t windXQ8, bool emberOnly = false);
    void spawnBurst(int16_t centerPx, int16_t centerPy, int16_t windXQ8);

    static uint16_t sparkColorFromBrightness(uint8_t brightQ8);

    Spark    sparks_[MAX_SPARKS];
    uint32_t rngState_;
    int32_t  timePhaseQ8_;

    // 非均匀随机间隔计时器
    uint32_t nextAmbientMs_;
    bool     popEventPending_;
    uint32_t nextBurstMs_;
    uint32_t burstCooldownMs_;

    // 记录上一帧各热源脉冲状态，用于捕获脉冲上升沿
    uint8_t  prevPulseMask_;
};

} // namespace scene
