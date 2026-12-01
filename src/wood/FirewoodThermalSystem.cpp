#include "FirewoodThermalSystem.h"
#include "../flame/VelocityField.h"
#include <math.h>

#if FIREWOOD_THERMAL_DEBUG_SERIAL
#include <Arduino.h>
#endif

namespace wood {

namespace {

inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline bool isLogAlive(const WoodLog& log) {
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

} // namespace

FirewoodThermalSystem::FirewoodThermalSystem()
    : cfg_(WoodLifecycleConfig::makeDefault()),
      sampleAccumSec_(0.0f) {}

void FirewoodThermalSystem::initialize(const WoodLifecycleConfig& cfg) {
    cfg_            = cfg;
    sampleAccumSec_ = 1.0f; // 首次更新立即执行一次空间受热评估
}

float FirewoodThermalSystem::pointToSegmentDistSq(float px, float py,
                                                  float ax, float ay,
                                                  float bx, float by) {
    const float abx = bx - ax;
    const float aby = by - ay;
    const float apx = px - ax;
    const float apy = py - ay;
    const float abLenSq = abx * abx + aby * aby;
    float t = 0.0f;
    if (abLenSq > 1e-4f) {
        t = clampf((apx * abx + apy * aby) / abLenSq, 0.0f, 1.0f);
    }
    const float cx = ax + abx * t;
    const float cy = ay + aby * t;
    const float dx = px - cx;
    const float dy = py - cy;
    return dx * dx + dy * dy;
}

float FirewoodThermalSystem::computeOcclusionFactor(const WoodLog* logs,
                                                    size_t count,
                                                    size_t selfIdx,
                                                    float px, float py,
                                                    float srcX, float srcY) const {
    // 简化遮挡检测：检查从采样点 (px, py) 指向主热源 (srcX, srcY) 的中点是否被其他木柴覆盖，
    // 以及采样点自身是否紧贴在其他木柴下方/后方被遮蔽。无需昂贵光线追踪。
    const float midX = px + (srcX - px) * 0.42f;
    const float midY = py + (srcY - py) * 0.42f;

    float exposure = 1.0f;
    for (size_t j = 0; j < count; ++j) {
        if (j == selfIdx || !isLogAlive(logs[j])) {
            continue;
        }
        const WoodLog& other = logs[j];
        // 快速粗筛
        const float reach = other.length * 0.52f + other.radius + 8.0f;
        if (fabsf(midX - other.x) > reach || fabsf(midY - other.y) > reach) {
            continue;
        }

        const float distSq = pointToSegmentDistSq(midX, midY, other.x0, other.y0, other.x1, other.y1);
        const float blockR = other.radius * 1.15f + 2.5f;
        if (distSq < blockR * blockR) {
            exposure *= cfg_.occlusionFactor;
            if (exposure < 0.24f) {
                return 0.24f;
            }
        }
    }
    return clampf(exposure, 0.24f, 1.0f);
}

void FirewoodThermalSystem::evaluateSpatialHeat(WoodLog* logs,
                                                size_t count,
                                                const ThermalSourceSet& sources) {
    for (size_t i = 0; i < count; ++i) {
        WoodLog& log = logs[i];
        if (!isLogAlive(log)) {
            continue;
        }

        const float ca      = cosf(log.angle);
        const float sa      = sinf(log.angle);
        // 木柴“上方”单位法线（屏幕 Y 向下，故上法线为 (sinA, -cosA)）
        const float upNx    =  sa;
        const float upNy    = -ca;
        const float halfLen = log.length * 0.5f;

        float segFluxAcc[SEGMENTS_PER_LOG]   = {0.0f, 0.0f, 0.0f};
        float segExpAcc[SEGMENTS_PER_LOG]    = {0.0f, 0.0f, 0.0f};
        float segFacingAcc[SEGMENTS_PER_LOG] = {0.0f, 0.0f, 0.0f};
        uint8_t segCnt[SEGMENTS_PER_LOG]     = {0u, 0u, 0u};

        // 沿木柴轴向计算 LOG_THERMAL_SAMPLES (9) 个受热采样点
        for (size_t sp = 0; sp < LOG_THERMAL_SAMPLES; ++sp) {
            const float u  = (static_cast<float>(sp) + 0.5f) / static_cast<float>(LOG_THERMAL_SAMPLES);
            const float lx = -halfLen + u * log.length;
            const float px = log.x + lx * ca;
            const float py = log.y + log.settleOffsetY + lx * sa;

            float totalH   = 0.0f;
            float domStr   = -1.0f;
            float domSrcX  = 120.0f;
            float domSrcY  = 112.0f;
            float dirWeightUp = 0.0f;

            // H(x, y) = sum_k S_k * D_k(x, y)
            for (size_t k = 0; k < sources.count && k < MAX_THERMAL_SOURCES; ++k) {
                const ThermalHeatSource& src = sources.sources[k];
                if (src.strength <= 0.005f) {
                    continue;
                }
                const float dx = (px - src.x) / (src.radiusX > 1.0f ? src.radiusX : 1.0f);
                const float dy = (py - src.y) / (src.radiusY > 1.0f ? src.radiusY : 1.0f);
                const float d2 = dx * dx + dy * dy;
                // 平滑有界距离衰减函数 D_k(x, y) = 1 / (1 + d^2)
                const float contrib = src.strength / (1.0f + d2);
                totalH += contrib;

                // 记录主导热源方向与迎火侧朝向权重
                if (contrib > domStr) {
                    domStr  = contrib;
                    domSrcX = src.x;
                    domSrcY = src.y;
                }
                const float vx = src.x - px;
                const float vy = src.y - py;
                const float invLen = 1.0f / (sqrtf(vx * vx + vy * vy) + 1.0f);
                const float dotUp  = (vx * upNx + vy * upNy) * invLen;
                dirWeightUp += dotUp * contrib;
            }

            // 结合其他木柴的几何遮挡计算暴露系数 E_i
            const float exposure = computeOcclusionFactor(logs, count, i, px, py, domSrcX, domSrcY);
            // 朝向微调：平卧或微倾迎火面受热更充分，陡立斜置端面略弱
            const float angleFactor = 0.85f + 0.15f * fabsf(ca);
            const float effH = clampf(totalH * exposure * angleFactor, 0.0f, 1.45f);

            // 采样点低通平滑保存，避免单帧跳变
            log.sampleHeat[sp] += (clampf(effH, 0.0f, 1.0f) - log.sampleHeat[sp]) * 0.35f;

            const size_t segIdx = (sp * SEGMENTS_PER_LOG) / LOG_THERMAL_SAMPLES;
            segFluxAcc[segIdx]   += effH;
            segExpAcc[segIdx]    += exposure;
            segFacingAcc[segIdx] += (totalH > 0.02f) ? clampf(dirWeightUp / totalH, -1.0f, 1.0f) : 0.0f;
            ++segCnt[segIdx];
        }

        // 将 9 个采样点聚合回 3 个生命周期分段
        for (size_t s = 0; s < SEGMENTS_PER_LOG; ++s) {
            if (segCnt[s] == 0u) {
                continue;
            }
            const float inv = 1.0f / static_cast<float>(segCnt[s]);
            WoodSegment& seg = log.segs[s];
            seg.heatFlux   = segFluxAcc[s] * inv * seg.heatWeight;
            seg.exposure   = segExpAcc[s] * inv;
            seg.facingBias = segFacingAcc[s] * inv;
        }
    }
}

void FirewoodThermalSystem::syncEntitySummary(WoodLog& log) {
    float sumTemp    = 0.0f;
    float sumPreheat = 0.0f;
    float sumChar    = 0.0f;
    float sumGlow    = 0.0f;
    float sumCrack   = 0.0f;
    float sumAsh     = 0.0f;
    float sumInteg   = 0.0f;
    float maxGlow    = 0.0f;
    float maxChar    = 0.0f;
    uint8_t intactCount = 0u;

    for (size_t s = 0; s < SEGMENTS_PER_LOG; ++s) {
        const WoodSegment& seg = log.segs[s];
        sumTemp    += seg.localTemp;
        sumPreheat += seg.preheatLevel;
        sumChar    += seg.charLevel;
        sumGlow    += seg.coreGlow;
        sumCrack   += seg.crackLevel;
        sumAsh     += seg.ashCoverage;
        sumInteg   += seg.integrity;
        if (seg.state != SegmentState::FRACTURED) {
            ++intactCount;
            if (seg.coreGlow  > maxGlow) maxGlow = seg.coreGlow;
            if (seg.charLevel > maxChar) maxChar = seg.charLevel;
        }
    }

    const float invN = 1.0f / static_cast<float>(SEGMENTS_PER_LOG);
    log.temperature     = sumTemp    * invN;
    log.preheatProgress = sumPreheat * invN;
    log.charProgress    = sumChar    * invN;
    log.emberLevel      = sumGlow    * invN;
    log.crackLevel      = sumCrack   * invN;
    log.ashCoverage     = sumAsh     * invN;
    // remainingFuel 由 FuelSupplyModel 严格单调消耗，此处绝不覆写（仅全断裂时归零）
    if (intactCount == 0u) {
        log.remainingFuel = 0.0f;
    }

    // 确定性 6 态分类（纯由既有字段推导，不保存重复状态）
    const float avgIntegrity = sumInteg * invN;
    if (intactCount == 0u || avgIntegrity < 0.08f || (log.remainingFuel <= 0.02f && maxGlow < 0.09f)) {
        log.lifecycleState = LogLifecycleState::COLD_CHARCOAL;
    } else if (maxChar < 0.10f && log.preheatProgress < 0.22f && log.temperature < 0.26f) {
        log.lifecycleState = LogLifecycleState::FRESH;
    } else if (maxChar < 0.20f) {
        log.lifecycleState = LogLifecycleState::HEATING;
    } else if (maxGlow >= 0.28f) {
        log.lifecycleState = LogLifecycleState::ACTIVE_EMBER;
    } else if (maxGlow >= 0.09f && (log.charProgress >= 0.30f || log.temperature < 0.34f)) {
        log.lifecycleState = LogLifecycleState::FADING_EMBER;
    } else if (log.charProgress >= 0.45f && log.temperature < 0.24f && maxGlow < 0.09f) {
        log.lifecycleState = LogLifecycleState::COLD_CHARCOAL;
    } else {
        log.lifecycleState = LogLifecycleState::CHARRING;
    }
}

void FirewoodThermalSystem::update(WoodLog* logs,
                                   size_t count,
                                   const ThermalSourceSet& sources,
                                   interaction::FireMode mode,
                                   float realDtSec,
                                   float lifeDtSec,
                                   int32_t glowPhaseQ8,
                                   bool pileMoving) {
    if (logs == nullptr || count == 0u) {
        return;
    }

    // 1. 以受控频率（默认 15 Hz）或在木柴移动时立即刷新空间受热采样
    const float intervalSec = (cfg_.thermalUpdateHz > 1.0f) ? (1.0f / cfg_.thermalUpdateHz) : (1.0f / 15.0f);
    sampleAccumSec_ += realDtSec;
    if (pileMoving || sampleAccumSec_ >= intervalSec) {
#if FIREWOOD_THERMAL_DEBUG_SERIAL
        const uint32_t t0 = micros();
#endif
        evaluateSpatialHeat(logs, count, sources);
        sampleAccumSec_ = 0.0f;
#if FIREWOOD_THERMAL_DEBUG_SERIAL
        Serial.printf("[2G-C] thermal_eval us=%lu\n", static_cast<unsigned long>(micros() - t0));
#endif
    }

    // 2. Phase 2E 模式仅作为环境条件速率因子（绝不让所有木柴同时变红或瞬间熄灭）
    float baseCharRate = cfg_.charRateGentle;
    float modeTempGain = 1.0f;
    if (mode == interaction::FireMode::ROARING) {
        baseCharRate = cfg_.charRateRoaring;
        modeTempGain = 1.22f;
    } else if (mode == interaction::FireMode::EMBER) {
        baseCharRate = cfg_.charRateEmber;
        modeTempGain = 0.68f;
    }

    // 3. 逐根木柴、逐段推进局部温度、不可逆预热/炭化、裂纹、余烬与灰烬
    for (size_t i = 0; i < count; ++i) {
        WoodLog& log = logs[i];
        if (!isLogAlive(log)) {
            continue;
        }

        for (size_t s = 0; s < SEGMENTS_PER_LOG; ++s) {
            WoodSegment& seg = log.segs[s];
            if (seg.state == SegmentState::FRACTURED) {
                continue;
            }

            // (a) 局部温度低通平滑：升温慢于瞬间，降温更慢（保留热惯性）
            const float targetTemp = clampf(seg.heatFlux * modeTempGain, 0.0f, 1.0f);
            const float tau = (targetTemp >= seg.localTemp) ? cfg_.tempHeatTauSec : cfg_.tempCoolTauSec;
            const float alpha = realDtSec / (tau + realDtSec);
            seg.localTemp = clampf(seg.localTemp + (targetTemp - seg.localTemp) * alpha, 0.0f, 1.0f);

            // (b) 不可逆预热干燥变暗（Heating 阶段：新柴落入后先升温干燥，不瞬间炭化）
            if (seg.localTemp > 0.20f) {
                const float preDelta = (seg.localTemp - 0.18f) * 0.045f * log.charSpeedMul * lifeDtSec;
                seg.preheatLevel = clampf(seg.preheatLevel + preDelta, seg.preheatLevel, 1.0f);
            }

            // (c) 不可逆渐进炭化（严格单调递增：charLevel_{t+1} >= charLevel_t）
            float charDelta = 0.0f;
            if (seg.localTemp > cfg_.charTempThreshold) {
                const float excess = (seg.localTemp - cfg_.charTempThreshold) / (1.0f - cfg_.charTempThreshold + 0.01f);
                charDelta = baseCharRate * (0.45f + excess * 1.35f) * seg.exposure * log.charSpeedMul * lifeDtSec;
                seg.burnExposure += excess * seg.exposure * lifeDtSec;
                seg.charLevel = clampf(seg.charLevel + charDelta, seg.charLevel, 1.0f);
                if (seg.preheatLevel < seg.charLevel) {
                    seg.preheatLevel = seg.charLevel;
                }
            }

            // (d) 不可逆裂纹生长（仅在充分炭化且局部高温区缓慢扩展）
            if (seg.charLevel > 0.20f && charDelta > 0.0f) {
                const float crackGrow = charDelta * 1.18f * (0.72f + seg.weakness * 0.35f);
                seg.crackLevel = clampf(seg.crackLevel + crackGrow, seg.crackLevel, 1.0f);
            }

            // (e) 表面余烬发光演化（独立于火星与灰烬，随局部温度与遮挡平滑增强或衰减）
            const int32_t noiseWave = flame::VelocityField::sampleSmoothNoise2D(
                glowPhaseQ8 + static_cast<int32_t>(seg.seed) * 19,
                static_cast<int32_t>(log.id & 0xFFu) * 37,
                613u + seg.seed
            );
            const float waveMul = 1.0f + (static_cast<float>(noiseWave) / 256.0f) * 0.18f;

            float targetGlow = 0.0f;
            if (seg.charLevel > 0.24f && seg.crackLevel > 0.05f && seg.localTemp > 0.18f) {
                const float tempNorm = clampf((seg.localTemp - 0.18f) / 0.72f, 0.0f, 1.0f);
                // 厚灰覆盖略微遮蔽表面余烬光；已燃尽燃料的冷炭仅允许微弱暗红受热反光，绝不跳回活跃余烬
                const float ashMask  = 1.0f - seg.ashCoverage * 0.32f;
                const float fuelCap  = (log.remainingFuel > 0.02f) ? 1.0f : 0.22f;
                targetGlow = clampf(seg.crackLevel * (0.28f + tempNorm * 0.78f) * ashMask * waveMul, 0.0f, fuelCap);
            }
            // 余烬亮起较稳，熄灭更缓慢（Fading Ember -> Cold Charcoal 柔和过渡）
            const float glowTau = (targetGlow >= seg.coreGlow) ? 1.4f : 4.2f;
            seg.coreGlow = clampf(seg.coreGlow + (targetGlow - seg.coreGlow) * (realDtSec / (glowTau + realDtSec)),
                                  0.0f, 1.0f);

            // (f) 灰烬覆盖演化（深度炭化区持续生灰；冷却中的深炭也会略增表层薄灰）
            if (seg.charLevel > 0.35f) {
                const float coolAshBoost = (seg.localTemp < 0.35f && seg.charLevel > 0.55f) ? 0.45f : 0.0f;
                const float ashMul = (mode == interaction::FireMode::ROARING) ? 1.35f
                                     : ((mode == interaction::FireMode::EMBER) ? 0.75f : 0.90f);
                const float ashDrive = clampf(seg.localTemp * 0.85f + coolAshBoost, 0.12f, 1.15f);
                const float ashDelta = cfg_.ashFormRate * (seg.charLevel - 0.30f) * ashDrive * ashMul * lifeDtSec;
                seg.ashCoverage  = clampf(seg.ashCoverage + ashDelta, seg.ashCoverage, 0.92f);
                seg.ashThickness = clampf(seg.ashThickness + ashDelta * 0.72f, seg.ashThickness, 1.0f);
                seg.ashAdhesion  = clampf(seg.ashAdhesion - ashDelta * 0.55f, 0.15f, 1.0f);
            }
        }

        // 4. Fireplace Polish B：推进 16 个精细局部燃烧分区（精细不规则烘烤/炭化前沿 + 独立局部红热余烬）
        float prevZChar[LOG_CHAR_ZONES];
        float maxZChar = 0.0f;
        for (size_t z = 0; z < LOG_CHAR_ZONES; ++z) {
            prevZChar[z] = log.zoneChar[z];
            if (prevZChar[z] > maxZChar) {
                maxZChar = prevZChar[z];
            }
        }
        // 兼容初始预烤底柴：若精细分区尚未初始化但 3 段已有初始炭化，按固定种子一次性同步；新添 FRESH 柴从 0 起步
        if (maxZChar < 0.005f) {
            for (size_t z = 0; z < LOG_CHAR_ZONES; ++z) {
                const size_t s = (z * SEGMENTS_PER_LOG) / LOG_CHAR_ZONES;
                if (log.segs[s].charLevel > 0.04f || log.segs[s].preheatLevel > 0.04f) {
                    const uint32_t zh = ((log.variationSeed ^ (static_cast<uint32_t>(z) * 2654435761u)) >> 8) & 0x1Fu;
                    const float jitter = 0.82f + (static_cast<float>(zh) / 31.0f) * 0.36f;
                    log.zonePreheat[z] = clampf(log.segs[s].preheatLevel * jitter, 0.0f, 1.0f);
                    log.zoneChar[z]    = clampf(log.segs[s].charLevel * jitter, 0.0f, 1.0f);
                    log.zoneEmber[z]   = clampf(log.segs[s].coreGlow * jitter, 0.0f, 1.0f);
                    prevZChar[z]       = log.zoneChar[z];
                }
            }
        }

        for (size_t z = 0; z < LOG_CHAR_ZONES; ++z) {
            const size_t s = (z * SEGMENTS_PER_LOG) / LOG_CHAR_ZONES;
            const WoodSegment& seg = log.segs[s];
            if (seg.state == SegmentState::FRACTURED) {
                log.zoneEmber[z] = 0.0f;
                continue;
            }

            // 从 9 个轴向空间采样点线性插值当前精细分区的局部受热
            const float spPos = (static_cast<float>(z) / static_cast<float>(LOG_CHAR_ZONES - 1u)) *
                                static_cast<float>(LOG_THERMAL_SAMPLES - 1u);
            const size_t sp0  = static_cast<size_t>(spPos);
            const size_t sp1  = (sp0 + 1u < LOG_THERMAL_SAMPLES) ? (sp0 + 1u) : sp0;
            const float spF   = spPos - static_cast<float>(sp0);
            const float sampleH = log.sampleHeat[sp0] + (log.sampleHeat[sp1] - log.sampleHeat[sp0]) * spF;

            // 相邻分区沿木柴轴向的热蔓延影响（形成连续但不规则的前沿推进）
            const float cL = (z > 0u) ? prevZChar[z - 1u] : prevZChar[0];
            const float cR = (z + 1u < LOG_CHAR_ZONES) ? prevZChar[z + 1u] : prevZChar[LOG_CHAR_ZONES - 1u];
            const float neighborConduct = (cL + cR) * 0.5f * 0.14f;

            // 每分区固定种子个体差异（不同位置烘烤与炭化速度各异，形成自然突出与凹陷）
            const uint32_t zHash = ((log.variationSeed ^ (static_cast<uint32_t>(z + 1u) * 747796405u)) >> 12) & 0x3Fu;
            const float zSpeed   = 0.72f + (static_cast<float>(zHash) / 63.0f) * 0.58f; // 0.72..1.30

            const float localHeat = clampf((sampleH * 0.68f + seg.localTemp * 0.32f) * modeTempGain + neighborConduct, 0.0f, 1.15f);

            // (1) 不可逆局部烘烤（先深棕烘烤，保留木纹）
            if (localHeat > 0.18f) {
                const float preAdd = (localHeat - 0.16f) * 0.055f * zSpeed * log.charSpeedMul * lifeDtSec;
                log.zonePreheat[z] = clampf(log.zonePreheat[z] + preAdd, log.zonePreheat[z], 1.0f);
            }

            // (2) 不可逆局部炭化前沿（严格单调递增，不倒退）
            if (localHeat > cfg_.charTempThreshold) {
                const float excess = (localHeat - cfg_.charTempThreshold) / (1.0f - cfg_.charTempThreshold + 0.01f);
                const float cAdd   = baseCharRate * (0.42f + excess * 1.45f) * seg.exposure * zSpeed * log.charSpeedMul * lifeDtSec;
                log.zoneChar[z]    = clampf(log.zoneChar[z] + cAdd, log.zoneChar[z], 1.0f);
                if (log.zonePreheat[z] < log.zoneChar[z]) {
                    log.zonePreheat[z] = log.zoneChar[z];
                }
            }

            // (3) 独立局部红热余烬（受热量与炭化驱动，独立非同步慢呼吸；可衰减、再受热可重新增强）
            const int32_t zWave = flame::VelocityField::sampleSmoothNoise2D(
                glowPhaseQ8 + static_cast<int32_t>(z * 31u + (log.id & 15u) * 53u),
                static_cast<int32_t>(zHash) * 17,
                911u + static_cast<uint32_t>(z)
            );
            const float zBreath = 0.86f + (static_cast<float>(zWave) / 256.0f) * 0.22f;

            float targetZEmber = 0.0f;
            if (log.zoneChar[z] > 0.22f && localHeat > 0.17f) {
                const float charGate = clampf((log.zoneChar[z] - 0.20f) / 0.50f, 0.0f, 1.0f);
                const float heatGate = clampf((localHeat - 0.17f) / 0.72f, 0.0f, 1.0f);
                const float ashMask  = 1.0f - seg.ashCoverage * 0.34f;
                const float fuelCap  = (log.remainingFuel > 0.02f) ? 1.0f : 0.20f;
                // 局部离散热点调制：避免整根木柴均匀发红
                const float spotBias = 0.55f + (static_cast<float>(zHash & 15u) / 15.0f) * 0.55f;
                targetZEmber = clampf(charGate * (0.20f + heatGate * 0.80f) * ashMask * spotBias * zBreath, 0.0f, fuelCap);
            }
            const float zEmberTau = (targetZEmber >= log.zoneEmber[z]) ? 1.55f : 4.5f;
            log.zoneEmber[z] = clampf(log.zoneEmber[z] + (targetZEmber - log.zoneEmber[z]) * (realDtSec / (zEmberTau + realDtSec)),
                                      0.0f, 1.0f);
        }

        syncEntitySummary(log);
    }
}

} // namespace wood
