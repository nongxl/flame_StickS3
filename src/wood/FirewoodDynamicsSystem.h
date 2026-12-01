#pragma once
#include <stddef.h>
#include <stdint.h>
#include "WoodLifecycleConfig.h"

// 可选串口物理调试开关（默认关闭，避免无串口连接时阻塞 ESP32-S3 USB CDC）
#ifndef FIREWOOD_DYNAMICS_DEBUG_SERIAL
#define FIREWOOD_DYNAMICS_DEBUG_SERIAL 0
#endif

namespace wood {

/**
 * @brief 单帧碰撞产生的轻量环境扰动摘要（供灰烬、余烬床、轻烟与火焰轻微响应）
 */
struct PileDisturbance {
    bool  hasImpact;
    float impactStrength; // [0.0..1.0]
    float impactX;
    float impactY;
    float lateralPush;    // [-1.0..+1.0] 横向气流扰动方向
};

/**
 * @brief Phase 2G-B 轻量级二维胶囊体柴堆动力学系统
 *
 * 职责：
 * - 接收新进入的 Fresh Wood 实体，赋予自然下落与旋转初速度
 * - 采用固定物理时间步（带最大 dt 截断与受限子步数），与渲染解耦
 * - 基于 2D 胶囊体最近点检测执行有限迭代（默认 4 次）的位置修正、冲量、摩擦与扭矩旋转
 * - 施加壁炉底部/左右边界约束与静止休眠（stability）防抖
 * - 全程零动态内存分配，绝不修改任何外观 Seed 或 Phase 2F 炭化/余烬/灰烬数据
 */
class FirewoodDynamicsSystem {
public:
    FirewoodDynamicsSystem();

    void initialize(const WoodLifecycleConfig& cfg);

    /**
     * @brief 场景暂停/切换恢复时清空子步累积器，防止跨场景时间差导致异常步进
     */
    inline void resetAccumulator() { accumulatorSec_ = 0.0f; }

    /**
     * @brief 为新加入壁炉的木柴设置从画面上方/侧上方进入的初始物理状态
     * @param log     已由上层在固定池中初始化好外观与生命周期的 Fresh Wood 实体
     * @param randVal 外部提供的伪随机数，用于轻微差异化落点、角度与旋转方向
     * @return 是否成功纳入动力学系统
     */
    bool addIncomingFirewood(WoodLog& log, uint32_t randVal);

    /**
     * @brief 唤醒指定位置附近的已静止木柴（例如某段断裂塌缩时让上层木柴自然下落）
     */
    void wakeNear(WoodLog* logs, size_t count, float cx, float cy, float radiusPx);

    /**
     * @brief 推进单帧柴堆动力学更新（固定时间步子步进）
     * @param logs      固定容量木柴实体数组
     * @param count     数组容量（MAX_WOOD_LOGS）
     * @param deltaSec  本帧真实时间（秒，内部自动截断上限）
     * @param outDist   输出本帧最强碰撞扰动（可为 nullptr）
     */
    void update(WoodLog* logs, size_t count, float deltaSec, PileDisturbance* outDist);

    /**
     * @brief 所有活跃木柴是否均已进入稳定静止状态
     */
    bool isSettled(const WoodLog* logs, size_t count) const;

    /**
     * @brief 同步单根木柴的兼容端点 (x0, y0, x1, y1) 与所在热量分区 region
     */
    static void syncLogEndpoints(WoodLog& log);

private:
    void stepFixed(WoodLog* logs, size_t count, float dt, PileDisturbance& dist);
    void resolveLogPair(WoodLog& a, WoodLog& b, bool* supportedA, bool* supportedB, PileDisturbance& dist);
    void resolveBoundaries(WoodLog& log, bool& supported, PileDisturbance& dist);

    static bool isLogCollidable(const WoodLog& log);
    static void closestPointsBetweenSegments(float ax0, float ay0, float ax1, float ay1,
                                             float bx0, float by0, float bx1, float by1,
                                             float& outAx, float& outAy,
                                             float& outBx, float& outBy);

    WoodLifecycleConfig cfg_;
    float               accumulatorSec_;
    uint8_t             entrySideToggle_;
};

} // namespace wood
