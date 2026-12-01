#include "FirewoodDynamicsSystem.h"
#include <math.h>

#if FIREWOOD_DYNAMICS_DEBUG_SERIAL
#include <Arduino.h>
#endif

namespace wood {

namespace {

inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline float unitRand(uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return static_cast<float>(s & 0xFFFFu) / 65535.0f;
}

inline float randRange(uint32_t& s, float lo, float hi) {
    return lo + (hi - lo) * unitRand(s);
}

// 静止休眠判定阈值
constexpr float kSleepLinearSpeed  = 6.0f;   // px/s
constexpr float kSleepAngularSpeed = 0.16f;  // rad/s
constexpr float kWakeImpulseSpeed  = 12.0f;  // 触发唤醒的最小法向冲击速度
constexpr float kMaxTiltAngleRad   = 0.78f;  // 约 ±45°，防止侧视壁炉中木柴异常倒扣
constexpr float kCapsuleHalfScale  = 0.44f;  // 胶囊线段半长比例
constexpr float kCapsuleRadScale   = 0.82f;  // 胶囊碰撞半径比例（使堆叠木柴紧密贴合，绝不留悬空缝隙）

} // namespace

FirewoodDynamicsSystem::FirewoodDynamicsSystem()
    : cfg_(WoodLifecycleConfig::makeDefault()),
      accumulatorSec_(0.0f),
      entrySideToggle_(0u) {}

void FirewoodDynamicsSystem::initialize(const WoodLifecycleConfig& cfg) {
    cfg_             = cfg;
    accumulatorSec_  = 0.0f;
    entrySideToggle_ = 0u;
}

bool FirewoodDynamicsSystem::isLogCollidable(const WoodLog& log) {
    if (!log.active) {
        return false;
    }
    for (size_t s = 0; s < SEGMENTS_PER_LOG; ++s) {
        if (log.segs[s].state != SegmentState::FRACTURED) {
            return true;
        }
    }
    return false;
}

void FirewoodDynamicsSystem::syncLogEndpoints(WoodLog& log) {
    const float ca      = cosf(log.angle);
    const float sa      = sinf(log.angle);
    const float halfLen = log.length * 0.5f;

    log.x0 = log.x - ca * halfLen;
    log.y0 = log.y - sa * halfLen;
    log.x1 = log.x + ca * halfLen;
    log.y1 = log.y + sa * halfLen;
    log.r0 = log.radius;
    log.r1 = log.radius;

    // 随实际水平位置更新受热分区（不改动任何外观 Seed 或炭化进度）
    if (log.x < 88.0f) {
        log.region = 0u;
    } else if (log.x > 152.0f) {
        log.region = 2u;
    } else {
        log.region = 1u;
    }
}

bool FirewoodDynamicsSystem::addIncomingFirewood(WoodLog& log, uint32_t randVal) {
    uint32_t s = (randVal != 0u) ? randVal : 0x9E3779B9u;

    // 交替从左上方、正上方、右上方自然投入壁炉，避免每次落点完全重合
    const uint8_t lane = entrySideToggle_ % 3u;
    ++entrySideToggle_;

    float spawnX = 120.0f;
    float initVx = 0.0f;
    if (lane == 0u) {
        spawnX = randRange(s, 72.0f, 108.0f);
        initVx = randRange(s, 10.0f, 28.0f);
    } else if (lane == 1u) {
        spawnX = randRange(s, 132.0f, 168.0f);
        initVx = randRange(s, -28.0f, -10.0f);
    } else {
        spawnX = randRange(s, 96.0f, 144.0f);
        initVx = randRange(s, -16.0f, 16.0f);
    }

    // 从画面顶外进入，赋予干脆有重量感的向下初速度（绝不慢悠悠飘落）
    log.x               = spawnX;
    log.y               = -10.0f - log.radius;
    log.angle           = randRange(s, -0.30f, 0.30f);
    log.vx              = initVx;
    log.vy              = randRange(s, 58.0f, 86.0f);
    log.angularVelocity = randRange(s, -0.95f, 0.95f);
    log.stability       = 0.0f;

    // 物理系统接管下落位置，关闭旧的预设 dropProgress 缓出偏移
    log.dropping         = false;
    log.dropProgress     = 1.0f;
    log.dropStartY       = 0.0f;
    log.settleOffsetY    = 0.0f;
    log.targetSettleY    = 0.0f;
    log.landedEventFired = true;

    syncLogEndpoints(log);
    return true;
}

void FirewoodDynamicsSystem::wakeNear(WoodLog* logs, size_t count, float cx, float cy, float radiusPx) {
    if (logs == nullptr) {
        return;
    }
    const float r2 = radiusPx * radiusPx;
    for (size_t i = 0; i < count; ++i) {
        if (!isLogCollidable(logs[i])) {
            continue;
        }
        const float dx = logs[i].x - cx;
        const float dy = logs[i].y - cy;
        if (dx * dx + dy * dy <= r2) {
            logs[i].stability = 0.0f;
        }
    }
}

bool FirewoodDynamicsSystem::isSettled(const WoodLog* logs, size_t count) const {
    if (logs == nullptr) {
        return true;
    }
    for (size_t i = 0; i < count; ++i) {
        if (isLogCollidable(logs[i]) && logs[i].stability < 0.92f) {
            return false;
        }
    }
    return true;
}

// 经典 2D 线段最近点算法（Ericson Real-Time Collision Detection，零堆分配，安全处理平行线段）
void FirewoodDynamicsSystem::closestPointsBetweenSegments(float ax0, float ay0, float ax1, float ay1,
                                                          float bx0, float by0, float bx1, float by1,
                                                          float& outAx, float& outAy,
                                                          float& outBx, float& outBy) {
    const float d1x = ax1 - ax0;
    const float d1y = ay1 - ay0;
    const float d2x = bx1 - bx0;
    const float d2y = by1 - by0;
    const float rx  = ax0 - bx0;
    const float ry  = ay0 - by0;

    const float a = d1x * d1x + d1y * d1y;
    const float e = d2x * d2x + d2y * d2y;
    const float f = d2x * rx  + d2y * ry;

    constexpr float kEps = 1e-5f;
    float s = 0.0f;
    float t = 0.0f;

    if (a <= kEps && e <= kEps) {
        s = 0.0f;
        t = 0.0f;
    } else if (a <= kEps) {
        s = 0.0f;
        t = clampf(f / e, 0.0f, 1.0f);
    } else {
        const float c = d1x * rx + d1y * ry;
        if (e <= kEps) {
            t = 0.0f;
            s = clampf(-c / a, 0.0f, 1.0f);
        } else {
            const float b     = d1x * d2x + d1y * d2y;
            const float denom = a * e - b * b;

            if (denom > kEps) {
                s = clampf((b * f - c * e) / denom, 0.0f, 1.0f);
            } else {
                // 近平行线段：取中点附近投影，避免端跳
                s = 0.5f;
            }

            t = (b * s + f) / e;
            if (t < 0.0f) {
                t = 0.0f;
                s = clampf(-c / a, 0.0f, 1.0f);
            } else if (t > 1.0f) {
                t = 1.0f;
                s = clampf((b - c) / a, 0.0f, 1.0f);
            }
        }
    }

    outAx = ax0 + d1x * s;
    outAy = ay0 + d1y * s;
    outBx = bx0 + d2x * t;
    outBy = by0 + d2y * t;
}

void FirewoodDynamicsSystem::resolveLogPair(WoodLog& a,
                                            WoodLog& b,
                                            bool* supportedA,
                                            bool* supportedB,
                                            PileDisturbance& dist) {
    // 1. 快速 AABB 粗筛，降低无效碰撞计算量
    const float reachA = a.length * 0.5f + a.radius;
    const float reachB = b.length * 0.5f + b.radius;
    if (fabsf(a.x - b.x) > (reachA + reachB) || fabsf(a.y - b.y) > (reachA + reachB)) {
        return;
    }

    // 2. 计算两根木柴胶囊线段端点
    const float ca = cosf(a.angle), sa = sinf(a.angle);
    const float cb = cosf(b.angle), sb = sinf(b.angle);
    const float ha = a.length * kCapsuleHalfScale;
    const float hb = b.length * kCapsuleHalfScale;

    float pax = 0.0f, pay = 0.0f, pbx = 0.0f, pby = 0.0f;
    closestPointsBetweenSegments(
        a.x - ca * ha, a.y - sa * ha, a.x + ca * ha, a.y + sa * ha,
        b.x - cb * hb, b.y - sb * hb, b.x + cb * hb, b.y + sb * hb,
        pax, pay, pbx, pby
    );

    const float dx      = pbx - pax;
    const float dy      = pby - pay;
    const float distSq  = dx * dx + dy * dy;
    const float minDist = (a.radius + b.radius) * kCapsuleRadScale;
    if (distSq >= minDist * minDist) {
        return;
    }

    // 3. 计算法线（由 A 指向 B）与穿透深度
    float nx = 0.0f;
    float ny = 1.0f;
    float d  = sqrtf(distSq);
    if (d > 1e-4f) {
        nx = dx / d;
        ny = dy / d;
    } else {
        ny = (b.y >= a.y) ? 1.0f : -1.0f;
        nx = 0.0f;
    }
    const float pen = minDist - d;

    // 标记上下支撑关系（用于稳定休眠判定）
    if (ny > 0.35f && supportedA != nullptr) {
        *supportedA = true; // B 在 A 下方支撑 A
    } else if (ny < -0.35f && supportedB != nullptr) {
        *supportedB = true; // A 在 B 下方支撑 B
    }

    // 后景基底木柴赋予更高等效质量与阻尼，作为稳重后方支撑同时仍能被重击轻微推动
    const float massA = a.isBackLayer ? (a.mass * 2.2f) : a.mass;
    const float massB = b.isBackLayer ? (b.mass * 2.2f) : b.mass;
    const float invMA = (massA > 0.1f) ? (1.0f / massA) : 1.0f;
    const float invMB = (massB > 0.1f) ? (1.0f / massB) : 1.0f;
    const float invMSum = invMA + invMB;

    // 4. 位置修正（带 slop 与阻尼比例，避免迭代抖动与明显穿透）
    constexpr float kSlop    = 0.12f;
    constexpr float kPercent = 0.62f;
    if (pen > kSlop) {
        const float corr = ((pen - kSlop) / invMSum) * kPercent;
        a.x -= nx * corr * invMA;
        a.y -= ny * corr * invMA;
        b.x += nx * corr * invMB;
        b.y += ny * corr * invMB;
    }

    // 5. 接触点相对速度、法向冲量、旋转扭矩与切向摩擦
    const float cx = (pax + pbx) * 0.5f;
    const float cy = (pay + pby) * 0.5f;
    const float rAx = cx - a.x;
    const float rAy = cy - a.y;
    const float rBx = cx - b.x;
    const float rBy = cy - b.y;

    // 放大转动惯量分母使木柴旋转沉稳有重量感（避免像风车乱转）
    const float invIA = invMA / (a.length * a.length * 0.22f + 16.0f);
    const float invIB = invMB / (b.length * b.length * 0.22f + 16.0f);

    // 2D 刚体接触点速度：v + w × r = (vx - w*ry, vy + w*rx)
    const float vAx = a.vx - a.angularVelocity * rAy;
    const float vAy = a.vy + a.angularVelocity * rAx;
    const float vBx = b.vx - b.angularVelocity * rBy;
    const float vBy = b.vy + b.angularVelocity * rBx;

    const float rvX = vBx - vAx;
    const float rvY = vBy - vAy;
    const float velAlongNormal = rvX * nx + rvY * ny;

    if (velAlongNormal < 0.0f) {
        const float impactSpeed = -velAlongNormal;

        // 达到足够撞击强度时唤醒静止木柴，形成因果连锁位移与局部塌缩
        if (impactSpeed > kWakeImpulseSpeed || pen > 1.3f) {
            a.stability = 0.0f;
            b.stability = 0.0f;
        }

        const float rACrossN = rAx * ny - rAy * nx;
        const float rBCrossN = rBx * ny - rBy * nx;
        const float denom    = invMSum + (rACrossN * rACrossN) * invIA + (rBCrossN * rBCrossN) * invIB;

        // 极低速度接触取消弹性，避免堆叠微小弹跳
        const float e  = (impactSpeed > 18.0f) ? cfg_.restitution : 0.0f;
        const float jN = -(1.0f + e) * velAlongNormal / denom;

        const float impX = jN * nx;
        const float impY = jN * ny;

        a.vx -= impX * invMA;
        a.vy -= impY * invMA;
        a.angularVelocity -= (rAx * impY - rAy * impX) * invIA;

        b.vx += impX * invMB;
        b.vy += impY * invMB;
        b.angularVelocity += (rBx * impY - rBy * impX) * invIB;

        // 切向库仑摩擦冲量（促使接触木柴减速并自然滚落）
        const float tx = -ny;
        const float ty =  nx;
        const float velTangent = rvX * tx + rvY * ty;
        const float rACrossT   = rAx * ty - rAy * tx;
        const float rBCrossT   = rBx * ty - rBy * tx;
        const float denomT     = invMSum + (rACrossT * rACrossT) * invIA + (rBCrossT * rBCrossT) * invIB;
        const float mu         = 0.5f * (a.friction + b.friction);

        float jT = -velTangent / denomT;
        const float maxJT = jN * mu;
        jT = clampf(jT, -maxJT, maxJT);

        const float fImpX = jT * tx;
        const float fImpY = jT * ty;

        a.vx -= fImpX * invMA;
        a.vy -= fImpY * invMA;
        a.angularVelocity -= (rAx * fImpY - rAy * fImpX) * invIA;

        b.vx += fImpX * invMB;
        b.vy += fImpY * invMB;
        b.angularVelocity += (rBx * fImpY - rBy * fImpX) * invIB;

        // 记录本帧最强撞击供灰烬/余烬/火焰轻微扰动
        if (impactSpeed > 24.0f) {
            const float strength = clampf((impactSpeed - 24.0f) / 90.0f, 0.0f, 1.0f);
            if (strength > dist.impactStrength) {
                dist.hasImpact      = true;
                dist.impactStrength = strength;
                dist.impactX        = cx;
                dist.impactY        = cy;
                dist.lateralPush    = clampf((a.vx + b.vx) / 80.0f, -1.0f, 1.0f);
            }
        }
    }
}

void FirewoodDynamicsSystem::resolveBoundaries(WoodLog& log, bool& supported, PileDisturbance& dist) {
    const float ca   = cosf(log.angle);
    const float sa   = sinf(log.angle);
    const float half = log.length * kCapsuleHalfScale;
    const float rad  = log.radius * kCapsuleRadScale;
    const float invI = (1.0f / (log.mass > 0.1f ? log.mass : 1.0f)) / (log.length * log.length * 0.22f + 16.0f);

    // 分别检查木柴两端点与底部/左右壁炉边界的接触
    const float endX[2] = { log.x - ca * half, log.x + ca * half };
    const float endY[2] = { log.y - sa * half, log.y + sa * half };

    for (int k = 0; k < 2; ++k) {
        const float ex = endX[k];
        const float ey = endY[k];

        // 1. 壁炉底部约束（木柴不能穿透底部或无限下沉）
        const float bottomPen = (ey + rad) - cfg_.floorY;
        if (bottomPen > 0.0f) {
            supported = true;
            log.y -= bottomPen * 0.75f;

            // 接触点相对中心力臂产生自然放平力矩
            const float rx = ex - log.x;
            const float vEndY = log.vy + log.angularVelocity * rx;
            if (vEndY > 0.0f) {
                const float bounce = (vEndY > 26.0f) ? cfg_.restitution : 0.0f;
                const float impY   = -(1.0f + bounce) * vEndY * 0.55f;
                log.vy += impY;
                log.angularVelocity += rx * impY * invI * log.mass;

                // 地面摩擦减速
                log.vx *= (1.0f - clampf(log.friction * 0.28f, 0.05f, 0.45f));

                if (vEndY > 28.0f) {
                    const float strength = clampf((vEndY - 28.0f) / 95.0f, 0.0f, 1.0f);
                    if (strength > dist.impactStrength) {
                        dist.hasImpact      = true;
                        dist.impactStrength = strength;
                        dist.impactX        = ex;
                        dist.impactY        = cfg_.floorY - 2.0f;
                        dist.lateralPush    = clampf(log.vx / 70.0f, -1.0f, 1.0f);
                    }
                }
            }
            if (log.vy > 0.0f && bottomPen > 0.4f) {
                log.vy *= 0.25f;
            }
        }

        // 2. 壁炉左边界约束
        const float leftPen = cfg_.leftWallX - (ex - rad);
        if (leftPen > 0.0f) {
            log.x += leftPen * 0.85f;
            if (log.vx < 0.0f) {
                log.vx = -log.vx * cfg_.restitution;
                log.angularVelocity *= 0.7f;
            }
        }

        // 3. 壁炉右边界约束
        const float rightPen = (ex + rad) - cfg_.rightWallX;
        if (rightPen > 0.0f) {
            log.x -= rightPen * 0.85f;
            if (log.vx > 0.0f) {
                log.vx = -log.vx * cfg_.restitution;
                log.angularVelocity *= 0.7f;
            }
        }
    }

    // 角度自然约束：防止木柴异常翻滚或倒立
    if (log.angle > kMaxTiltAngleRad) {
        log.angle = kMaxTiltAngleRad;
        if (log.angularVelocity > 0.0f) log.angularVelocity *= -0.25f;
    } else if (log.angle < -kMaxTiltAngleRad) {
        log.angle = -kMaxTiltAngleRad;
        if (log.angularVelocity < 0.0f) log.angularVelocity *= -0.25f;
    }

    // 防止任何极端情况把已入炉木柴弹飞出画面上方
    if (log.y < -28.0f && log.vy < 0.0f) {
        log.vy = 0.0f;
    }
}

void FirewoodDynamicsSystem::stepFixed(WoodLog* logs, size_t count, float dt, PileDisturbance& dist) {
    bool supported[MAX_WOOD_LOGS];
    for (size_t i = 0; i < MAX_WOOD_LOGS; ++i) {
        supported[i] = false;
    }

    // 1. 对未休眠的活跃木柴施加重力与速度积分
    for (size_t i = 0; i < count; ++i) {
        WoodLog& log = logs[i];
        if (!isLogCollidable(log)) {
            continue;
        }
        if (log.stability >= 0.96f) {
            continue;
        }

        log.vy += cfg_.gravityPxPerSec2 * dt;
        log.vx *= cfg_.linearDamping;
        log.vy *= cfg_.linearDamping;
        log.angularVelocity *= cfg_.angularDamping;

        // 限制最大线速度与角速度，防止卡顿或碰撞尖峰导致飞出屏幕
        log.vx = clampf(log.vx, -cfg_.maxLinearSpeed, cfg_.maxLinearSpeed);
        log.vy = clampf(log.vy, -cfg_.maxLinearSpeed, cfg_.maxLinearSpeed);
        log.angularVelocity = clampf(log.angularVelocity, -cfg_.maxAngularSpeed, cfg_.maxAngularSpeed);

        log.x     += log.vx * dt;
        log.y     += log.vy * dt;
        log.angle += log.angularVelocity * dt;
    }

    // 2. 有限迭代碰撞求解（胶囊体两两碰撞 + 边界约束）
    const uint8_t iters = (cfg_.solverIterations < 1u) ? 1u
                          : ((cfg_.solverIterations > 6u) ? 6u : cfg_.solverIterations);
    for (uint8_t iter = 0; iter < iters; ++iter) {
        for (size_t i = 0; i < count; ++i) {
            if (!isLogCollidable(logs[i])) {
                continue;
            }
            for (size_t j = i + 1u; j < count; ++j) {
                if (!isLogCollidable(logs[j])) {
                    continue;
                }
                // 不同景深层（后景火焰后木柴 vs 前景柴堆）互不物理架空，
                // 避免前景新柴被火焰遮挡住的后景木柴顶起而产生“悬空”错觉
                if (logs[i].isBackLayer != logs[j].isBackLayer) {
                    continue;
                }
                // 两根均已完全休眠时跳过重复求解
                if (logs[i].stability >= 0.96f && logs[j].stability >= 0.96f) {
                    continue;
                }
                resolveLogPair(logs[i], logs[j], &supported[i], &supported[j], dist);
            }
        }

        for (size_t i = 0; i < count; ++i) {
            if (!isLogCollidable(logs[i])) {
                continue;
            }
            if (logs[i].stability >= 0.96f) {
                supported[i] = true;
                continue;
            }
            resolveBoundaries(logs[i], supported[i], dist);
        }
    }

    // 3. 稳定休眠判定（静止后彻底消除微幅抖动）与端点同步
    for (size_t i = 0; i < count; ++i) {
        WoodLog& log = logs[i];
        if (!isLogCollidable(log)) {
            continue;
        }

        // 处于接触支撑态时施加额外接触阻尼，落地沉稳不打滑（空中几乎无空气阻力，下落有重量感）
        if (supported[i]) {
            log.vx *= 0.88f;
            log.angularVelocity *= 0.84f;
        }

        const float speedSq = log.vx * log.vx + log.vy * log.vy;
        const float angSpd  = fabsf(log.angularVelocity);

        if (supported[i] &&
            speedSq < (kSleepLinearSpeed * kSleepLinearSpeed) &&
            angSpd < kSleepAngularSpeed) {
            log.stability = clampf(log.stability + dt * 2.8f, 0.0f, 1.0f);
            if (log.stability >= 0.96f) {
                log.vx              = 0.0f;
                log.vy              = 0.0f;
                log.angularVelocity = 0.0f;
            }
        } else if (!supported[i] && log.stability >= 0.96f) {
            // 下方支撑消失时自动唤醒
            log.stability = 0.0f;
        } else {
            log.stability = clampf(log.stability - dt * 1.5f, 0.0f, 1.0f);
        }

        // 数值稳定兜底：防 NaN/Inf 与异常漂移
        if (!isfinite(log.x) || !isfinite(log.y) || !isfinite(log.angle)) {
            log.x = 120.0f;
            log.y = cfg_.floorY - log.radius - 2.0f;
            log.angle = 0.0f;
            log.vx = log.vy = log.angularVelocity = 0.0f;
        }
        log.x = clampf(log.x, cfg_.leftWallX, cfg_.rightWallX);
        log.y = clampf(log.y, -32.0f, cfg_.floorY);
        log.angle = clampf(log.angle, -kMaxTiltAngleRad, kMaxTiltAngleRad);

        syncLogEndpoints(log);
    }
}

void FirewoodDynamicsSystem::update(WoodLog* logs, size_t count, float deltaSec, PileDisturbance* outDist) {
    PileDisturbance dist{};
    if (logs == nullptr || count == 0u) {
        if (outDist != nullptr) *outDist = dist;
        return;
    }

    // 截断单帧最大 dt，防止切屏/卡顿后产生过大积分步长
    if (deltaSec < 0.0f) {
        deltaSec = 0.0f;
    } else if (deltaSec > cfg_.maxFrameDtSec) {
        deltaSec = cfg_.maxFrameDtSec;
    }

    accumulatorSec_ += deltaSec;

    const float fixedDt = (cfg_.fixedStepSec > 0.002f) ? cfg_.fixedStepSec : (1.0f / 60.0f);
    uint8_t steps = 0u;

#if FIREWOOD_DYNAMICS_DEBUG_SERIAL
    const uint32_t tStartUs = micros();
#endif

    while (accumulatorSec_ >= fixedDt && steps < cfg_.maxSubSteps) {
        stepFixed(logs, count, fixedDt, dist);
        accumulatorSec_ -= fixedDt;
        ++steps;
    }

    // 避免极端低帧率下累积器无限增长
    if (accumulatorSec_ > fixedDt * 2.0f) {
        accumulatorSec_ = 0.0f;
    }

#if FIREWOOD_DYNAMICS_DEBUG_SERIAL
    if (steps > 0u && !isSettled(logs, count)) {
        const uint32_t elapsedUs = micros() - tStartUs;
        Serial.printf("[2G-B] steps=%u us=%lu impact=%.2f\n",
                      static_cast<unsigned>(steps),
                      static_cast<unsigned long>(elapsedUs),
                      dist.impactStrength);
    }
#endif

    if (outDist != nullptr) {
        *outDist = dist;
    }
}

} // namespace wood
