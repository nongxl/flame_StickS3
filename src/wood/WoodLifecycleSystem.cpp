#include "WoodLifecycleSystem.h"
#include "FirewoodRenderer.h"
#include "../flame/VelocityField.h"
#include "../scene/SparkSystem.h"
#include <Arduino.h>
#include <math.h>
#include <string.h>

namespace wood {

namespace {

inline float clampf(float v, float lo, float hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

// 确定性有界伪随机（用于从实体固定 seed 派生几何与纹理，保证同实体永不漂移）
inline uint32_t mixSeed(uint32_t s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

inline float seedFloat(uint32_t& s, float lo, float hi) {
    s = mixSeed(s);
    const float t = static_cast<float>(s & 0xFFFFu) / 65535.0f;
    return lo + (hi - lo) * t;
}

} // namespace

WoodLifecycleSystem::WoodLifecycleSystem()
    : cfg_(WoodLifecycleConfig::makeDefault()),
      nextLogId_(1u),
      rngState_(0x51A7F3B9u),
      flameDisturbWind_(0.0f),
      glowPhaseQ8_(0),
      nextFlakeMs_(1400u),
      nextSmokeMs_(400u),
      emberModeElapsedMs_(0u),
      impactSparkCooldownMs_(0u),
      freshLogSlotToggle_(0u),
      lastAddedShape_(FirewoodShape::ROUND_LOG),
      metrics_{} {
    memset(logs_, 0, sizeof(logs_));
    rimSmooth_[0] = rimSmooth_[1] = rimSmooth_[2] = 110.0f;
    underSmooth_[0] = underSmooth_[1] = underSmooth_[2] = 115.0f;
}

uint32_t WoodLifecycleSystem::nextRand() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return x;
}

float WoodLifecycleSystem::randFloat(float lo, float hi) {
    const float t = static_cast<float>(nextRand() & 0xFFFFu) / 65535.0f;
    return lo + (hi - lo) * t;
}

size_t WoodLifecycleSystem::activeLogCount() const {
    size_t n = 0u;
    for (size_t i = 0; i < MAX_WOOD_LOGS; ++i) {
        if (logs_[i].active) {
            ++n;
        }
    }
    return n;
}

int WoodLifecycleSystem::findAvailableSlot() const {
    for (size_t i = 0; i < MAX_WOOD_LOGS; ++i) {
        if (!logs_[i].active) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool WoodLifecycleSystem::canRecycleLog(const WoodLog& log) {
    // 仅允许回收已完全冷却、燃料耗尽、无活跃余烬且物理静止的非后景冷炭残骸
    return log.active &&
           !log.isBackLayer &&
           log.lifecycleState == LogLifecycleState::COLD_CHARCOAL &&
           log.remainingFuel <= 0.02f &&
           log.emberLevel <= 0.06f &&
           log.stability >= 0.95f;
}

int WoodLifecycleSystem::findRecyclableSlot() const {
    int bestIdx = -1;
    uint32_t oldestId = 0xFFFFFFFFu;
    for (size_t i = 0; i < MAX_WOOD_LOGS; ++i) {
        if (canRecycleLog(logs_[i]) && logs_[i].id < oldestId) {
            oldestId = logs_[i].id;
            bestIdx  = static_cast<int>(i);
        }
    }
    return bestIdx;
}

void WoodLifecycleSystem::onSceneResume() {
    dynamics_.resetAccumulator();
    thermal_.resetAccumulator();
    fuelSupply_.resetAccumulator();
}

const WoodLog* WoodLifecycleSystem::logAt(size_t index) const {
    return (index < MAX_WOOD_LOGS) ? &logs_[index] : nullptr;
}

void WoodLifecycleSystem::generateProceduralProfile(WoodLog& log) {
    // 从固定 profileSeed / grainSeed / knotSeed / defectSeed 一次性预计算全部几何与纹理
    uint32_t ps = log.profileSeed;

    const FirewoodAppearanceConfig& ac = cfg_.appearance;
    // 按木柴形态定制弯曲度、两端锥度与粗糙凹凸特征
    float curvMul  = 1.0f;
    float taperMulCfg = 1.0f;
    float roughMul = 1.0f;
    float minRadPx = 3.0f;
    float maxRadPx = 11.2f;

    if (log.shape == FirewoodShape::SPLIT_HALF) {
        curvMul     = 0.35f; // 劈柴劈裂面相对平直
        taperMulCfg = 1.25f; // 略带楔形粗细变化
        roughMul    = 0.85f;
    } else if (log.shape == FirewoodShape::THICK_CHUNK) {
        curvMul     = 0.25f; // 粗短木墩厚重方正
        taperMulCfg = 1.35f; // 砍劈斜面感
        roughMul    = 1.25f;
        minRadPx    = 5.8f;
        maxRadPx    = 12.2f;
    } else if (log.shape == FirewoodShape::SLIM_KINDLING) {
        curvMul     = 1.55f; // 细枝自然弯曲更灵动
        taperMulCfg = 1.20f;
        roughMul    = 0.75f;
        minRadPx    = 2.6f;
        maxRadPx    = 6.2f;
    }

    log.curvature        = seedFloat(ps, -ac.maxCurvaturePx * curvMul, ac.maxCurvaturePx * curvMul);
    log.taper            = seedFloat(ps, -ac.maxTaperRatio * taperMulCfg, ac.maxTaperRatio * taperMulCfg);
    log.surfaceRoughness = seedFloat(ps, 0.40f, ac.maxRoughnessPx * roughMul);

    // 7 点沿木柴长度分布，生成自然弯曲、两端粗细差异与局部天然凹凸
    for (size_t i = 0; i < LOG_PROFILE_POINTS; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(LOG_PROFILE_POINTS - 1u); // 0..1
        const float arch = 4.0f * u * (1.0f - u);
        log.bendOffset[i] = log.curvature * arch;

        const float taperMul = 1.0f + log.taper * (u - 0.5f) * 2.0f;
        const float baseRad  = clampf(log.radius * taperMul, minRadPx, maxRadPx);
        float bumpTop = seedFloat(ps, -0.55f, 0.75f) * log.surfaceRoughness;
        float bumpBot = seedFloat(ps, -0.55f, 0.75f) * log.surfaceRoughness;

        // 劈柴：劈开的一侧边缘平整削薄，呈现鲜明劈裂平面与树皮弧面对比
        if (log.shape == FirewoodShape::SPLIT_HALF) {
            if (log.splitSide == 0u) {
                bumpTop *= 0.22f;
                log.topRadius[i] = clampf(baseRad * 0.74f + bumpTop, minRadPx, maxRadPx);
                log.botRadius[i] = clampf(baseRad * 1.10f + bumpBot, minRadPx, maxRadPx);
            } else {
                bumpBot *= 0.22f;
                log.topRadius[i] = clampf(baseRad * 1.10f + bumpTop, minRadPx, maxRadPx);
                log.botRadius[i] = clampf(baseRad * 0.74f + bumpBot, minRadPx, maxRadPx);
            }
        } else {
            log.topRadius[i] = clampf(baseRad + bumpTop, minRadPx, maxRadPx);
            log.botRadius[i] = clampf(baseRad + bumpBot, minRadPx, maxRadPx);
        }
    }

    // 3 条适度木纹线（不完全平行）
    uint32_t gs = log.grainSeed;
    log.grainV[0] = seedFloat(gs, -0.58f, -0.22f);
    log.grainV[1] = seedFloat(gs, -0.15f,  0.18f);
    log.grainV[2] = seedFloat(gs,  0.24f,  0.60f);
    for (size_t g = 0; g < LOG_GRAIN_LINES; ++g) {
        log.grainSkew[g] = static_cast<int8_t>(static_cast<int>(seedFloat(gs, -2.0f, 2.9f)));
    }

    // 1~2 个天然木节（不均匀分布）
    uint32_t ks = log.knotSeed;
    log.knotCount = ((ks & 3u) == 0u) ? 1u : 2u;
    for (uint8_t k = 0; k < log.knotCount && k < LOG_MAX_KNOTS; ++k) {
        log.knotU[k]      = seedFloat(ks, (k == 0u) ? 0.18f : 0.54f, (k == 0u) ? 0.48f : 0.84f);
        log.knotV[k]      = seedFloat(ks, -0.45f, 0.45f);
        log.knotRadius[k] = static_cast<uint8_t>(1u + (ks % 2u));
    }

    // 天然树皮剥落缺陷（约 70% 木柴具备 1 处小面积剥落）
    uint32_t ds = log.defectSeed;
    log.hasDefect = ((ds % 10u) < 7u);
    log.defectU   = seedFloat(ds, 0.20f, 0.80f);
    log.defectV   = seedFloat(ds, -0.45f, 0.35f);
    log.defectRx  = static_cast<uint8_t>(3u + (ds % 4u));
}

void WoodLifecycleSystem::syncEntitySummary(WoodLog& log) {
    FirewoodThermalSystem::syncEntitySummary(log);
}

void WoodLifecycleSystem::initLogInstance(WoodLog& log,
                                          bool isBackLayer,
                                          uint8_t region,
                                          float x0, float y0, float r0,
                                          float x1, float y1, float r1,
                                          bool withDropAnim,
                                          FirewoodShape shape) {
    memset(&log, 0, sizeof(log));
    if (nextLogId_ == 0u) {
        nextLogId_ = 1u;
    }
    log.id            = nextLogId_++;
    log.active        = true;
    log.isBackLayer   = isBackLayer;
    log.region        = region;
    log.shape         = shape;
    log.variationSeed = nextRand();
    log.rngSeed       = log.variationSeed;
    log.splitSide     = static_cast<uint8_t>(log.variationSeed & 1u);

    // 派生各独立固定随机种子（保证实体外观在整个生命周期内完全稳定）
    uint32_t s = log.variationSeed;
    log.profileSeed  = (s = mixSeed(s));
    log.endShapeSeed = (s = mixSeed(s));
    log.grainSeed    = (s = mixSeed(s));
    log.knotSeed     = (s = mixSeed(s));
    log.defectSeed   = (s = mixSeed(s));

    // 对基础尺寸施加有上下限的自然随机差异（同一堆木柴长短粗细略有不同）
    const FirewoodAppearanceConfig& ac = cfg_.appearance;
    const float baseDx  = x1 - x0;
    const float baseDy  = y1 - y0;
    const float baseLen = sqrtf(baseDx * baseDx + baseDy * baseDy);
    const float baseRad = (r0 + r1) * 0.5f;
    const float lenMul  = seedFloat(s, 1.0f - ac.lengthJitterRatio, 1.0f + ac.lengthJitterRatio);
    const float radMul  = seedFloat(s, 1.0f - ac.radiusJitterRatio, 1.0f + ac.radiusJitterRatio);

    log.x      = (x0 + x1) * 0.5f;
    log.y      = (y0 + y1) * 0.5f;
    log.length = baseLen * lenMul;
    log.radius = clampf(baseRad * radMul, 3.2f, 10.8f);
    log.angle  = atan2f(baseDy, baseDx);

    // 同步回写兼容端点（供 Phase 2F 断裂与灰屑坐标使用）
    const float ca = cosf(log.angle);
    const float sa = sinf(log.angle);
    log.x0 = log.x - ca * (log.length * 0.5f);
    log.y0 = log.y - sa * (log.length * 0.5f);
    log.x1 = log.x + ca * (log.length * 0.5f);
    log.y1 = log.y + sa * (log.length * 0.5f);
    log.r0 = log.radius;
    log.r1 = log.radius;

    // 根据朝向与位置决定可见端面（左前木柴露左端、右前木柴露右端、后景木柴视倾角露一端）
    if (isBackLayer) {
        log.visibleEnd = (log.angle >= 0.0f) ? -1 : 1;
    } else if (region == 0u) {
        log.visibleEnd = -1;
    } else if (region == 2u) {
        log.visibleEnd = 1;
    } else {
        log.visibleEnd = ((log.endShapeSeed & 1u) != 0u) ? -1 : 1;
    }

    // 独立色调与树皮变化（保持同一自然木材家族）
    log.woodTone      = static_cast<uint8_t>(seedFloat(s, 0.0f, 24.0f));
    log.woodToneShift = log.woodTone;
    log.barkVariation = static_cast<int8_t>(seedFloat(s, -12.0f, 13.0f));

    // 生成预计算 7 点不规则轮廓、木纹、木节与天然缺陷
    generateProceduralProfile(log);

    // 按形态与体积赋予不同质量、摩擦与炭化速度，使不同形状木柴砸落产生截然不同的物理效果
    log.vx              = 0.0f;
    log.vy              = 0.0f;
    log.angularVelocity = 0.0f;
    float massMul = 1.0f;
    float fricVal = 0.72f;
    float charMul = randFloat(0.78f, 1.24f);
    if (shape == FirewoodShape::THICK_CHUNK) {
        massMul = 1.85f; // 粗短重木墩：高密度重击，极易撞散旧柴堆
        fricVal = 0.80f;
        charMul = randFloat(0.65f, 0.92f);
    } else if (shape == FirewoodShape::SPLIT_HALF) {
        massMul = 0.92f; // 劈柴：棱角接触摩擦力略高，不易打滑
        fricVal = 0.82f;
        charMul = randFloat(0.95f, 1.32f);
    } else if (shape == FirewoodShape::SLIM_KINDLING) {
        massMul = 0.55f; // 细枝：轻盈易弹跳滚落，引燃炭化更快
        fricVal = 0.62f;
        charMul = randFloat(1.22f, 1.65f);
    }
    log.mass      = clampf(((log.length * log.radius * log.radius) / 4200.0f) * massMul, 0.35f, 2.8f);
    log.friction  = fricVal;
    log.stability = 1.0f;

    log.settleOffsetY       = 0.0f;
    log.targetSettleY       = 0.0f;
    log.dropProgress        = withDropAnim ? 0.0f : 1.0f;
    log.dropStartY          = withDropAnim ? -40.0f : 0.0f;
    log.dropping            = withDropAnim;
    log.landedEventFired    = !withDropAnim;
    log.charSpeedMul        = charMul;
    log.remainingFuel    = 1.0f;
    log.fuelPotential    = 0.0f;
    log.burningContribution = 0.0f;

    // 初始化 3 个独立生命周期分段
    for (size_t segIdx = 0; segIdx < SEGMENTS_PER_LOG; ++segIdx) {
        WoodSegment& seg = log.segs[segIdx];
        seg.charLevel     = 0.0f;
        seg.preheatLevel  = 0.0f;
        seg.localTemp     = 0.04f;
        seg.heatFlux      = 0.0f;
        seg.exposure      = 1.0f;
        seg.facingBias    = 0.5f;
        seg.crackLevel    = 0.0f;
        seg.coreGlow      = 0.0f;
        seg.burnExposure  = 0.0f;
        seg.ashCoverage   = 0.0f;
        seg.ashThickness  = 0.0f;
        seg.ashAdhesion   = randFloat(0.72f, 1.0f);
        seg.integrity     = 1.0f;
        seg.weakness      = randFloat(0.72f, 1.38f);
        seg.crackTimerSec = 0.0f;
        seg.microDropPx   = 0.0f;
        seg.state         = SegmentState::INTACT;
        seg.seed          = static_cast<uint8_t>(nextRand() & 0xFFu);
        seg.crackOffsetY  = static_cast<int8_t>(static_cast<int>(nextRand() % 5u) - 2);
        seg.knotOffset    = static_cast<int8_t>(static_cast<int>(nextRand() % 5u) - 2);

        float baseW = 0.75f;
        if (isBackLayer) {
            baseW = (segIdx == 1u) ? 1.35f : 0.78f;
        } else if (region == 0u) {
            baseW = (segIdx == 2u) ? 1.38f : ((segIdx == 1u) ? 1.05f : 0.55f);
        } else if (region == 2u) {
            baseW = (segIdx == 0u) ? 1.35f : ((segIdx == 1u) ? 1.02f : 0.55f);
        } else {
            baseW = (segIdx == 1u) ? 1.32f : 0.92f;
        }
        seg.heatWeight = baseW * randFloat(0.88f, 1.15f);
    }

    syncEntitySummary(log);
}

void WoodLifecycleSystem::init(const WoodLifecycleConfig& cfg, uint32_t masterSeed) {
    cfg_                = cfg;
    rngState_           = (masterSeed != 0u) ? masterSeed : 0x51A7F3B9u;
    nextLogId_          = 1u;
    glowPhaseQ8_        = 0;
    nextFlakeMs_        = 1500u;
    nextSmokeMs_        = 400u;
    emberModeElapsedMs_ = 0u;
    freshLogSlotToggle_ = 0u;

    memset(logs_, 0, sizeof(logs_));
    ashSystem_.reset();
    fragmentSystem_.reset();
    emberBed_.reset();
    smokeSystem_.reset();
    dynamics_.initialize(cfg_);
    thermal_.initialize(cfg_);
    fuelSupply_.initialize(cfg_);
    flameDisturbWind_ = 0.0f;

    rimSmooth_[0] = rimSmooth_[1] = rimSmooth_[2] = 115.0f;
    underSmooth_[0] = underSmooth_[1] = underSmooth_[2] = 120.0f;

    // 初始 3 根经典不对称壁炉木柴（保持与 Phase 2B 构图协调，且初始处于稳定静止状态）
    // Log 0：后方横向木柴（火焰之后）
    initLogInstance(logs_[0], true,  1u,  44.0f, 114.0f, 6.0f, 196.0f, 110.0f, 7.0f, false);
    // Log 1：左前斜向木柴（火焰根部之前）
    initLogInstance(logs_[1], false, 0u,  22.0f, 126.0f, 7.0f, 126.0f, 114.0f, 6.0f, false);
    // Log 2：右前斜向木柴（不对称交错压叠）
    initLogInstance(logs_[2], false, 2u, 108.0f, 118.0f, 5.0f, 218.0f, 125.0f, 7.0f, false);

    // 给予初始木柴已引燃的温和基础（各根、各段略有差异），保证开机火焰稳定燃烧；
    // 之后按 BtnA 投入的新柴则完全从冷的 FRESH 状态开始，经升温后才逐步贡献火焰
    for (size_t i = 0; i < 3u; ++i) {
        logs_[i].stability = 1.0f;
        for (size_t s = 0; s < SEGMENTS_PER_LOG; ++s) {
            const float pre = clampf(0.14f * logs_[i].segs[s].heatWeight * randFloat(0.7f, 1.3f), 0.06f, 0.28f);
            logs_[i].segs[s].charLevel    = pre;
            logs_[i].segs[s].preheatLevel = clampf(pre * 1.5f, 0.12f, 0.40f);
            logs_[i].segs[s].localTemp    = clampf(0.32f + pre * 1.2f, 0.28f, 0.58f);
        }
        syncEntitySummary(logs_[i]);
    }
}

bool WoodLifecycleSystem::addFreshLog(int16_t windXQ8) {
    (void)windXQ8;

    // Phase 2G-E 长期容量管理：优先使用空闲槽位；
    // 若池满，仅允许优雅回收最老且已完全冷却耗尽的 COLD_CHARCOAL 槽位（转为低成本残骸存入碎片与余烬床），
    // 绝不覆盖任何仍在燃烧、炭化或保留活跃余烬的木柴。
    int slot = findAvailableSlot();
    if (slot < 0) {
        slot = findRecyclableSlot();
        if (slot < 0) {
            return false;
        }

        // 将冷却残骸平稳转移到 WoodFragmentSystem 与 EmberBed，避免画面中木柴凭空消失
        const WoodLog& oldLog = logs_[slot];
        for (size_t s = 0; s < SEGMENTS_PER_LOG; ++s) {
            const WoodSegment& seg = oldLog.segs[s];
            if (seg.state == SegmentState::FRACTURED) {
                continue;
            }
            const float tm = (static_cast<float>(s) + 0.5f) / static_cast<float>(SEGMENTS_PER_LOG);
            const float cx = oldLog.x0 + (oldLog.x1 - oldLog.x0) * tm;
            const float cy = oldLog.y0 + (oldLog.y1 - oldLog.y0) * tm + oldLog.settleOffsetY;
            emberBed_.addCharMass(cx, 0.25f, 0.04f, cfg_.maxAshHeightPx);
            fragmentSystem_.spawnFromSegment(cx, cy, oldLog.length * 0.14f, oldLog.radius * 0.85f,
                                             oldLog.angle, 1.0f, seg.ashCoverage, 0.05f,
                                             (cx < 120.0f) ? -1.0f : 1.0f);
        }
        logs_[slot].active = false;
    }

    // 每次添柴随机选择不同形态（劈柴 / 粗短重木墩 / 经典圆木 / 细长树枝），并避免连续两次完全同形
    FirewoodShape pickShape = FirewoodShape::ROUND_LOG;
    for (uint8_t tries = 0u; tries < 3u; ++tries) {
        const uint32_t r = nextRand() % 100u;
        if (r < 36u) {
            pickShape = FirewoodShape::SPLIT_HALF;
        } else if (r < 62u) {
            pickShape = FirewoodShape::THICK_CHUNK;
        } else if (r < 82u) {
            pickShape = FirewoodShape::ROUND_LOG;
        } else {
            pickShape = FirewoodShape::SLIM_KINDLING;
        }
        if (pickShape != lastAddedShape_) {
            break;
        }
    }
    lastAddedShape_ = pickShape;

    float len = 96.0f;
    float rad = 6.2f;
    switch (pickShape) {
        case FirewoodShape::SPLIT_HALF:
            len = randFloat(58.0f, 96.0f);
            rad = randFloat(5.4f, 7.6f);
            break;
        case FirewoodShape::THICK_CHUNK:
            len = randFloat(36.0f, 58.0f);
            rad = randFloat(8.0f, 10.2f);
            break;
        case FirewoodShape::SLIM_KINDLING:
            len = randFloat(54.0f, 88.0f);
            rad = randFloat(3.5f, 4.8f);
            break;
        case FirewoodShape::ROUND_LOG:
        default:
            len = randFloat(76.0f, 118.0f);
            rad = randFloat(5.4f, 7.2f);
            break;
    }

    const float half = len * 0.5f;
    const uint8_t regionHint = freshLogSlotToggle_ % 3u;
    ++freshLogSlotToggle_;

    initLogInstance(logs_[slot], false, regionHint,
                    120.0f - half, -16.0f, rad,
                    120.0f + half, -16.0f, rad,
                    false,
                    pickShape);

    return dynamics_.addIncomingFirewood(logs_[slot], nextRand());
}

void WoodLifecycleSystem::update(uint32_t dtMs,
                                 interaction::FireMode mode,
                                 float flameIntensity,
                                 const RegionalHeat& flameHeat,
                                 const ThermalSourceSet* flameSources,
                                 int16_t windXQ8,
                                 scene::SparkSystem* sparks,
                                 float gravX,
                                 float gravY) {
    if (dtMs > 100u) {
        dtMs = 100u;
    }

    const float realDtSec = static_cast<float>(dtMs) / 1000.0f;
    // 倾斜时空气对流扰动略微影响木柴燃烧速率（保持克制自然）
    const float tiltBurnMul = 1.0f + clampf(fabsf(gravX) * 0.22f, 0.0f, 0.25f);
    const float lifeDtSec = realDtSec * cfg_.timeScale * tiltBurnMul;
    const bool  hasFlame  = (mode != interaction::FireMode::EMBER) || (flameIntensity > 0.20f);

    // 0. Phase 2G-B 柴堆动力学更新（独立固定时间步，与渲染和炭化速率解耦）
    const uint32_t tDyn0 = micros();
    PileDisturbance pileDist{};
    dynamics_.update(logs_, MAX_WOOD_LOGS, realDtSec, &pileDist);
    const bool pileMoving = !dynamics_.isSettled(logs_, MAX_WOOD_LOGS);
    metrics_.dynamicsUs = micros() - tDyn0;

    if (impactSparkCooldownMs_ > dtMs) {
        impactSparkCooldownMs_ -= dtMs;
    } else {
        impactSparkCooldownMs_ = 0u;
    }

    // 碰撞引发的强烈视觉反馈：大量火花四溅 + 灰尘扬起 + 余烬床亮起 + 轻烟与火焰气流冲击
    if (pileDist.hasImpact && pileDist.impactStrength > 0.08f) {
        const float pwr        = clampf(pileDist.impactStrength * 1.25f, 0.15f, 1.0f);
        const uint8_t ashCnt   = static_cast<uint8_t>(3.0f + pwr * 5.0f);
        const uint8_t smokeCnt = static_cast<uint8_t>(2.0f + pwr * 2.5f);
        ashSystem_.spawnDisturbance(pileDist.impactX, pileDist.impactY, ashCnt, windXQ8);
        emberBed_.disturbAt(pileDist.impactX, clampf(pwr * 0.52f, 0.18f, 0.65f));
        smokeSystem_.spawnPuff(pileDist.impactX, pileDist.impactY - 2.0f, smokeCnt, windXQ8);
        flameDisturbWind_ = clampf(flameDisturbWind_ + pileDist.lateralPush * pwr * 42.0f,
                                   -46.0f, 46.0f);

        // 砸入柴堆瞬间迸出大量高速金红火星（140ms 冷却避免单次落地连帧刷爆粒子池）
        if (sparks != nullptr && impactSparkCooldownMs_ == 0u) {
            sparks->triggerImpactBurst(static_cast<int16_t>(pileDist.impactX),
                                       static_cast<int16_t>(pileDist.impactY),
                                       pwr,
                                       windXQ8);
            impactSparkCooldownMs_ = 140u;
        }
    }
    // 火焰气流扰动快速指数衰减（~0.35s 归零）
    flameDisturbWind_ *= (1.0f - clampf(realDtSec / 0.35f, 0.0f, 1.0f));
    if (fabsf(flameDisturbWind_) < 0.4f) {
        flameDisturbWind_ = 0.0f;
    }

    // 1. 慢速热惯性更新反光通道与裂缝缓慢呼吸相位
    const float rimAlpha   = realDtSec / (0.38f + realDtSec);
    const float underAlpha = realDtSec / (1.60f + realDtSec);
    const RegionalHeat bedHeat = emberBed_.regionalBedHeat();

    rimSmooth_[0]   += (static_cast<float>(flameHeat.leftQ8)   - rimSmooth_[0])   * rimAlpha;
    rimSmooth_[1]   += (static_cast<float>(flameHeat.centerQ8) - rimSmooth_[1])   * rimAlpha;
    rimSmooth_[2]   += (static_cast<float>(flameHeat.rightQ8)  - rimSmooth_[2])   * rimAlpha;

    underSmooth_[0] += (static_cast<float>(bedHeat.leftQ8)     - underSmooth_[0]) * underAlpha;
    underSmooth_[1] += (static_cast<float>(bedHeat.centerQ8)   - underSmooth_[1]) * underAlpha;
    underSmooth_[2] += (static_cast<float>(bedHeat.rightQ8)    - underSmooth_[2]) * underAlpha;

    glowPhaseQ8_ += static_cast<int32_t>((36u * dtMs) / 1000u);
    if (glowPhaseQ8_ >= (1 << 20)) {
        glowPhaseQ8_ -= (1 << 20);
    }

    // 2. 构建独立于火焰像素的解析空间热源集合（火焰热源 + 底层余烬床 3 区辐射热）
    ThermalSourceSet combinedSources{};
    if (flameSources != nullptr && flameSources->count > 0u) {
        const size_t n = (flameSources->count <= 5u) ? flameSources->count : 5u;
        for (size_t k = 0; k < n; ++k) {
            combinedSources.sources[combinedSources.count++] = flameSources->sources[k];
        }
    } else if (hasFlame) {
        // 兜底：若调用方未提供独立热源，由区域热量合成 3 个解析热源
        const float sL = static_cast<float>(flameHeat.leftQ8)   / 255.0f;
        const float sC = static_cast<float>(flameHeat.centerQ8) / 255.0f;
        const float sR = static_cast<float>(flameHeat.rightQ8)  / 255.0f;
        combinedSources.sources[combinedSources.count++] = {  72.0f, 108.0f, 42.0f, 26.0f, sL * 0.72f };
        combinedSources.sources[combinedSources.count++] = { 120.0f, 104.0f, 48.0f, 28.0f, sC * 0.92f };
        combinedSources.sources[combinedSources.count++] = { 168.0f, 108.0f, 42.0f, 26.0f, sR * 0.72f };
    }

    // 追加余烬床底部 3 区热辐射（使贴近余烬床的木柴在 EMBER 模式下仍保持合理余温，而非瞬间冻结）
    const float bedScale = (mode == interaction::FireMode::EMBER) ? 0.44f : 0.34f;
    if (combinedSources.count + 3u <= MAX_THERMAL_SOURCES) {
        combinedSources.sources[combinedSources.count++] = {
            66.0f, 127.0f, 38.0f, 18.0f, (static_cast<float>(bedHeat.leftQ8)   / 255.0f) * bedScale
        };
        combinedSources.sources[combinedSources.count++] = {
            120.0f, 126.0f, 46.0f, 20.0f, (static_cast<float>(bedHeat.centerQ8) / 255.0f) * bedScale * 1.15f
        };
        combinedSources.sources[combinedSources.count++] = {
            174.0f, 127.0f, 38.0f, 18.0f, (static_cast<float>(bedHeat.rightQ8)  / 255.0f) * bedScale
        };
    }

    // 3. Phase 2G-C 空间受热与 6 态生命周期演化（基于动力学最新位置/角度/遮挡）
    const uint32_t tTherm0 = micros();
    thermal_.update(logs_, MAX_WOOD_LOGS, combinedSources, mode, realDtSec, lifeDtSec, glowPhaseQ8_, pileMoving);
    metrics_.thermalUs = micros() - tTherm0;

    // 3.5 Phase 2G-D 动态燃料供给评估、单调消耗与火焰能力上限平滑
    const uint32_t tFuel0 = micros();
    fuelSupply_.update(logs_, MAX_WOOD_LOGS, mode, realDtSec, lifeDtSec);
    metrics_.fuelUs = micros() - tFuel0;

    const uint32_t tLife0 = micros();

    // 统计已断裂段数，驱动上层木柴因下层支撑减少而渐进轻微下沉（2F-C 结构塌缩）
    uint8_t brokenCount = 0u;

    // 4. 逐根木柴、逐分段推进结构完整度衰减与 CRACKING -> FRACTURED 断裂塌缩（2F-C）
    for (size_t i = 0; i < MAX_WOOD_LOGS; ++i) {
        WoodLog& log = logs_[i];
        if (!log.active) {
            continue;
        }

        // 平滑渐进下沉（不瞬移、不穿透底部）
        if (log.settleOffsetY < log.targetSettleY) {
            log.settleOffsetY += (log.targetSettleY - log.settleOffsetY) * clampf(1.8f * realDtSec, 0.0f, 1.0f);
        }

        uint8_t logBrokenSegs = 0u;

        for (size_t s = 0; s < SEGMENTS_PER_LOG; ++s) {
            WoodSegment& seg = log.segs[s];
            if (seg.state == SegmentState::FRACTURED) {
                ++logBrokenSegs;
                ++brokenCount;
                continue;
            }

            // 2F-C：结构完整度不可逆下降（需先充分炭化、开裂且处于较高局部温度）
            if (seg.charLevel > 0.45f && seg.localTemp > 0.22f) {
                const float modeDecay = (mode == interaction::FireMode::ROARING) ? 1.65f
                                        : ((mode == interaction::FireMode::EMBER) ? 0.48f : 0.75f);
                const float tempFactor = clampf(0.45f + seg.localTemp * 0.85f, 0.45f, 1.30f);
                const float decay = cfg_.integrityDecayRate * seg.weakness *
                                    (0.5f + seg.charLevel * 0.8f + seg.crackLevel * 0.6f) *
                                    tempFactor * modeDecay * lifeDtSec;
                seg.integrity = clampf(seg.integrity - decay, 0.0f, 1.0f);
            }

            // 2F-C：完整度低于阈值 -> 先进入可观察的 CRACKING 脆弱开裂期 -> 再触发 FRACTURED
            if (seg.state == SegmentState::INTACT && seg.integrity <= cfg_.crackWarnThreshold) {
                seg.state         = SegmentState::CRACKING;
                seg.crackTimerSec = 0.0f;
            } else if (seg.state == SegmentState::CRACKING) {
                seg.crackTimerSec += lifeDtSec;
                // 开裂期微小下沉与裂缝炽红闪烁提示
                seg.microDropPx = clampf((seg.crackTimerSec / cfg_.crackingDurationSec) * 2.2f, 0.0f, 2.2f);
                seg.coreGlow    = clampf(seg.coreGlow + 0.16f * realDtSec, 0.0f, 1.0f);

                if (seg.integrity <= cfg_.fractureThreshold && seg.crackTimerSec >= cfg_.crackingDurationSec) {
                    seg.state = SegmentState::FRACTURED;
                    ++logBrokenSegs;
                    ++brokenCount;

                    // 计算当前段中心坐标与倾角，生成独立 WoodFragment 炭块
                    const float t0 = static_cast<float>(s) / static_cast<float>(SEGMENTS_PER_LOG);
                    const float t1 = static_cast<float>(s + 1u) / static_cast<float>(SEGMENTS_PER_LOG);
                    const float tm = (t0 + t1) * 0.5f;
                    const float yOff = log.settleOffsetY + seg.microDropPx;

                    const float sx0 = log.x0 + (log.x1 - log.x0) * t0;
                    const float sy0 = log.y0 + (log.y1 - log.y0) * t0 + yOff;
                    const float sx1 = log.x0 + (log.x1 - log.x0) * t1;
                    const float sy1 = log.y0 + (log.y1 - log.y0) * t1 + yOff;

                    const float cx  = (sx0 + sx1) * 0.5f;
                    const float cy  = (sy0 + sy1) * 0.5f;
                    const float dx  = sx1 - sx0;
                    const float dy  = sy1 - sy0;
                    const float halfLen = sqrtf(dx * dx + dy * dy) * 0.48f;
                    const float rad     = log.r0 + (log.r1 - log.r0) * tm;
                    const float angle   = atan2f(dy, dx);
                    const float rollDir = (cx < 120.0f) ? -1.0f : 1.0f;

                    fragmentSystem_.spawnFromSegment(cx, cy, halfLen, rad, angle,
                                                     seg.charLevel, seg.ashCoverage,
                                                     clampf(0.45f + seg.coreGlow * 0.55f, 0.4f, 1.0f),
                                                     rollDir);

                    // 断裂瞬间带起少量灰烬碎屑、2 缕轻烟、2~3 颗火星，并唤醒邻近木柴自然下沉重排
                    ashSystem_.spawnDisturbance(cx, cy, 4u, windXQ8);
                    smokeSystem_.spawnPuff(cx, cy - 2.0f, 2u, windXQ8);
                    dynamics_.wakeNear(logs_, MAX_WOOD_LOGS, cx, cy, 56.0f);
                    if (sparks != nullptr && hasFlame) {
                        sparks->triggerIgnitionBurst(static_cast<int16_t>(cx), static_cast<int16_t>(cy), windXQ8);
                    }
                }
            }
        }

        // 若该木柴全部 3 段均已彻底断裂化为炭块残骸，释放其对象池槽位供后续添柴自然复用
        if (logBrokenSegs >= SEGMENTS_PER_LOG) {
            log.active = false;
            continue;
        }

        // 若该木柴已有分段断裂，剩余段轻微渐进下沉（限制不穿透底床）
        if (logBrokenSegs > 0u) {
            const float desiredSettle = clampf(static_cast<float>(logBrokenSegs) * 2.4f, 0.0f, 5.5f);
            if (desiredSettle > log.targetSettleY) {
                log.targetSettleY = desiredSettle;
            }
        }

        // 同步更新 Phase 2G-C 实体 6 态汇总属性
        syncEntitySummary(log);
    }

    // 当底部支撑减弱（多段断裂）时，其余前景木柴也产生轻微连锁下沉
    if (brokenCount >= 2u) {
        const float globalDrop = clampf(static_cast<float>(brokenCount - 1u) * 0.9f, 0.0f, 4.0f);
        for (size_t i = 0; i < MAX_WOOD_LOGS; ++i) {
            if (logs_[i].active && !logs_[i].isBackLayer && logs_[i].targetSettleY < globalDrop) {
                logs_[i].targetSettleY = globalDrop;
            }
        }
    }

    // 4. 稀疏因果灰烬脱落（仅当局部灰烬覆盖 >= 0.35 且附着度下降时触发）
    const uint32_t scaledDtMs = static_cast<uint32_t>(static_cast<float>(dtMs) * cfg_.timeScale);
    if (scaledDtMs >= nextFlakeMs_) {
        for (size_t attempt = 0; attempt < 4u; ++attempt) {
            const size_t li = nextRand() % MAX_WOOD_LOGS;
            const size_t si = nextRand() % SEGMENTS_PER_LOG;
            if (!logs_[li].active || logs_[li].dropping) {
                continue;
            }
            WoodSegment& seg = logs_[li].segs[si];
            if (seg.state != SegmentState::FRACTURED &&
                seg.ashCoverage >= 0.32f &&
                seg.ashAdhesion < 0.85f) {
                const float tm = (static_cast<float>(si) + 0.5f) / static_cast<float>(SEGMENTS_PER_LOG);
                const float px = logs_[li].x0 + (logs_[li].x1 - logs_[li].x0) * tm;
                const float py = logs_[li].y0 + (logs_[li].y1 - logs_[li].y0) * tm + logs_[li].settleOffsetY + 2.0f;
                ashSystem_.spawnFlake(px, py, windXQ8, false);
                // 脱落后该处灰烬略微减薄一点
                seg.ashCoverage = clampf(seg.ashCoverage - 0.02f, 0.0f, 1.0f);
                break;
            }
        }
        const uint32_t span = (cfg_.ashFlakeMaxMs > cfg_.ashFlakeMinMs)
                                  ? (cfg_.ashFlakeMaxMs - cfg_.ashFlakeMinMs) : 1u;
        nextFlakeMs_ = cfg_.ashFlakeMinMs + (nextRand() % span);
    } else {
        nextFlakeMs_ -= scaledDtMs;
    }

    // 5. 更新断裂炭块系统
    fragmentSystem_.update(dtMs, hasFlame, cfg_.fragmentCoolRate * cfg_.timeScale,
                           cfg_.maxAshHeightPx, emberBed_, ashSystem_);

    // 6. 更新灰烬飘落与沉积
    ashSystem_.update(dtMs, windXQ8, emberBed_);

    // 7. 更新余烬床独立温度、厚灰保温与差异化冷却
    emberBed_.update(dtMs, flameHeat, hasFlame, cfg_.emberCoolRate * cfg_.timeScale, cfg_.maxAshHeightPx);

    // 8. 轻柔烟缕产生与更新（借鉴火柴熄灭后氛围：EMBER 余温期为主，GENTLE 极稀疏点缀）
    if (mode == interaction::FireMode::EMBER) {
        emberModeElapsedMs_ += dtMs;
    } else {
        emberModeElapsedMs_ = 0u;
    }

    if (dtMs >= nextSmokeMs_) {
        if (mode == interaction::FireMode::EMBER && emberModeElapsedMs_ < 18000u) {
            // 从仍有余温的炭化木柴中段或余烬床升起一缕轻烟，随冷却逐渐稀疏
            float sx = 80.0f + randFloat(0.0f, 80.0f);
            float sy = 114.0f + randFloat(-2.0f, 8.0f);
            for (size_t attempt = 0; attempt < 3u; ++attempt) {
                const size_t li = nextRand() % MAX_WOOD_LOGS;
                const size_t si = nextRand() % SEGMENTS_PER_LOG;
                if (logs_[li].active && logs_[li].segs[si].state != SegmentState::FRACTURED &&
                    logs_[li].segs[si].charLevel > 0.20f) {
                    const float tm = (static_cast<float>(si) + 0.5f) / static_cast<float>(SEGMENTS_PER_LOG);
                    sx = logs_[li].x0 + (logs_[li].x1 - logs_[li].x0) * tm;
                    sy = logs_[li].y0 + (logs_[li].y1 - logs_[li].y0) * tm + logs_[li].settleOffsetY - 3.0f;
                    break;
                }
            }
            const uint8_t alpha = static_cast<uint8_t>(
                clampf(74.0f * (1.0f - static_cast<float>(emberModeElapsedMs_) / 19000.0f), 26.0f, 74.0f)
            );
            smokeSystem_.spawnWisp(sx, sy, windXQ8, alpha);
            const uint32_t stretch = 100u + (emberModeElapsedMs_ * 180u) / 18000u;
            nextSmokeMs_ = ((240u + (nextRand() % 240u)) * stretch) / 100u;
        } else if (mode == interaction::FireMode::GENTLE) {
            // 温柔燃烧时极低频（3.5~6.5s）偶尔从外侧深度炭化焦木边飘出一丝极淡微烟
            for (size_t li = 0; li < MAX_WOOD_LOGS; ++li) {
                if (logs_[li].active && logs_[li].segs[1].charLevel > 0.45f) {
                    const float sx = (logs_[li].x0 + logs_[li].x1) * 0.5f;
                    const float sy = (logs_[li].y0 + logs_[li].y1) * 0.5f - 4.0f;
                    smokeSystem_.spawnWisp(sx, sy, windXQ8, 42u);
                    break;
                }
            }
            nextSmokeMs_ = 3500u + (nextRand() % 3000u);
        } else {
            nextSmokeMs_ = 900u;
        }
    } else {
        nextSmokeMs_ -= dtMs;
    }

    // 烟气沿真实重力反方向 (-gravX, -gravY) 飘升
    const float gLen = sqrtf(gravX * gravX + gravY * gravY);
    const float buoyX = (gLen > 0.20f) ? (-gravX / gLen) : 0.0f;
    const float buoyY = (gLen > 0.20f) ? (-gravY / gLen) : -1.0f;
    smokeSystem_.update(dtMs, windXQ8, buoyX, buoyY);

    // 汇总本帧统一性能与状态指标（供可关闭串口观测，绝不上屏）
    metrics_.lifecycleUs        = micros() - tLife0;
    metrics_.activeLogs         = static_cast<uint8_t>(activeLogCount());
    metrics_.totalPotentialFuel = fuelSupply_.getPotentialFuel();
    metrics_.totalBurningFuel   = fuelSupply_.getAvailableFuel();
    metrics_.burningIntensity   = fuelSupply_.getBurningIntensity();
}

uint8_t WoodLifecycleSystem::smoothedRimForRegion(uint8_t region) const {
    const float v = rimSmooth_[(region < 3u) ? region : 1u];
    return static_cast<uint8_t>(clampf(v, 0.0f, 255.0f));
}

uint8_t WoodLifecycleSystem::smoothedUnderForRegion(uint8_t region) const {
    const float v = underSmooth_[(region < 3u) ? region : 1u];
    return static_cast<uint8_t>(clampf(v, 0.0f, 255.0f));
}

void WoodLifecycleSystem::drawBackLayer(lgfx::LovyanGFX& dst, float surfaceLight) const {
    for (size_t i = 0; i < MAX_WOOD_LOGS; ++i) {
        if (logs_[i].active && logs_[i].isBackLayer) {
            FirewoodRenderer::drawLog(dst,
                                      logs_[i],
                                      smoothedRimForRegion(logs_[i].region),
                                      smoothedUnderForRegion(logs_[i].region),
                                      surfaceLight);
        }
    }
}

void WoodLifecycleSystem::drawEmberBed(lgfx::LovyanGFX& dst) const {
    emberBed_.drawBedBase(dst);
}

void WoodLifecycleSystem::drawFrontLayer(lgfx::LovyanGFX& dst, float surfaceLight) const {
    // 按垂直深度 (y + radius) 升序排列前景木柴（无堆分配），
    // 确保木柴移动、滚动与叠放后前后遮挡关系实时正确更新
    size_t order[MAX_WOOD_LOGS];
    size_t count = 0u;
    for (size_t i = 0; i < MAX_WOOD_LOGS; ++i) {
        if (logs_[i].active && !logs_[i].isBackLayer) {
            order[count++] = i;
        }
    }

    for (size_t i = 1u; i < count; ++i) {
        const size_t keyIdx = order[i];
        const float  keyDepth = logs_[keyIdx].y + logs_[keyIdx].settleOffsetY + logs_[keyIdx].radius;
        size_t j = i;
        while (j > 0u) {
            const size_t prevIdx = order[j - 1u];
            const float  prevDepth = logs_[prevIdx].y + logs_[prevIdx].settleOffsetY + logs_[prevIdx].radius;
            if (prevDepth > keyDepth || (prevDepth == keyDepth && logs_[prevIdx].id > logs_[keyIdx].id)) {
                order[j] = order[j - 1u];
                --j;
            } else {
                break;
            }
        }
        order[j] = keyIdx;
    }

    for (size_t k = 0; k < count; ++k) {
        const WoodLog& log = logs_[order[k]];
        FirewoodRenderer::drawLog(dst,
                                  log,
                                  smoothedRimForRegion(log.region),
                                  smoothedUnderForRegion(log.region),
                                  surfaceLight);
    }
    fragmentSystem_.draw(dst);
}

void WoodLifecycleSystem::drawFrontEmbersAndAsh(lgfx::LovyanGFX& dst) const {
    emberBed_.drawFrontEmbers(dst);
    ashSystem_.draw(dst);
}

void WoodLifecycleSystem::drawSmoke(M5Canvas& canvas, bool byteSwap) const {
    smokeSystem_.draw(canvas, byteSwap);
}

} // namespace wood
