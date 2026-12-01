#include "FuelSupplyModel.h"
#include <math.h>

#if FUEL_SUPPLY_DEBUG_SERIAL
#include <Arduino.h>
#endif

namespace wood {

namespace {

inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline bool isLogBurnable(const WoodLog& log) {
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

FuelSupplyModel::FuelSupplyModel()
    : cfg_(WoodLifecycleConfig::makeDefault()),
      updateAccumSec_(0.0f),
      totalPotentialFuel_(0.0f),
      totalBurningFuel_(0.0f),
      potentialCapacityRatio_(0.5f),
      targetBurningIntensity_(0.72f),
      smoothedBurningIntensity_(0.72f),
      smoothedHeightSupply_(0.75f),
      smoothedActivitySupply_(0.72f),
      smoothedLightingSupply_(0.76f),
      output_{0.95f, 0.95f, 1.05f, 0.95f, false} {}

void FuelSupplyModel::initialize(const WoodLifecycleConfig& cfg) {
    cfg_                      = cfg;
    updateAccumSec_           = 1.0f; // 首次立即评估
    totalPotentialFuel_       = 2.6f;
    totalBurningFuel_         = 1.2f;
    potentialCapacityRatio_   = 0.50f;
    targetBurningIntensity_   = 0.72f;
    smoothedBurningIntensity_ = 0.72f;
    smoothedHeightSupply_     = 0.75f;
    smoothedActivitySupply_   = 0.72f;
    smoothedLightingSupply_   = 0.76f;
    output_.intensityLimit    = 0.95f;
    output_.heightLimit       = 0.95f;
    output_.activityLimit     = 1.05f;
    output_.lightingLimit     = 0.95f;
    output_.fuelExhausted     = false;
}

float FuelSupplyModel::computeVolumeFactor(const WoodLog& log) {
    // 圆柱体近似体积贡献（length * r^2），使粗长木柴拥有更高燃料储备
    const float rawVol = log.length * log.radius * log.radius;
    return clampf(rawVol / 4000.0f, 0.35f, 1.85f);
}

float FuelSupplyModel::computeCombustionFactor(const WoodLog& log) {
    // 严禁把 charProgress 简单等同于燃烧贡献：
    // 新柴尚未引燃贡献极低；炭化活跃期与热余烬期贡献高；冷却中的炭块贡献衰减至 0
    switch (log.lifecycleState) {
        case LogLifecycleState::FRESH:
            return 0.06f;
        case LogLifecycleState::HEATING:
            return 0.22f + 0.38f * clampf(log.preheatProgress, 0.0f, 1.0f);
        case LogLifecycleState::CHARRING:
            return 0.82f + 0.18f * clampf(log.temperature, 0.0f, 1.0f);
        case LogLifecycleState::ACTIVE_EMBER:
            return 0.52f + 0.48f * clampf(log.emberLevel, 0.0f, 1.0f);
        case LogLifecycleState::FADING_EMBER:
            return 0.10f + 0.28f * clampf(log.emberLevel, 0.0f, 1.0f);
        case LogLifecycleState::COLD_CHARCOAL:
        default:
            return 0.0f;
    }
}

void FuelSupplyModel::evaluateAndConsume(WoodLog* logs,
                                         size_t count,
                                         interaction::FireMode mode,
                                         float lifeDtSec) {
    float sumPotential = 0.0f;
    float sumBurning   = 0.0f;

    // 环境燃烧倍率（Roaring 加速消耗，Ember 仅微弱消耗残余活跃燃料）
    float envBurnMul = 1.0f;
    if (mode == interaction::FireMode::ROARING) {
        envBurnMul = 2.05f;
    } else if (mode == interaction::FireMode::EMBER) {
        envBurnMul = 0.22f;
    }

    for (size_t i = 0; i < count; ++i) {
        WoodLog& log = logs[i];
        if (!isLogBurnable(log)) {
            log.fuelPotential       = 0.0f;
            log.burningContribution = 0.0f;
            continue;
        }

        // 计算未断裂分段的平均暴露系数与局部温度
        float sumExp   = 0.0f;
        float sumTemp  = 0.0f;
        uint8_t intact = 0u;
        for (size_t s = 0; s < SEGMENTS_PER_LOG; ++s) {
            if (log.segs[s].state != SegmentState::FRACTURED) {
                sumExp  += log.segs[s].exposure;
                sumTemp += log.segs[s].localTemp;
                ++intact;
            }
        }
        const float exposureFactor = (intact > 0u) ? clampf(sumExp / static_cast<float>(intact), 0.20f, 1.0f) : 0.0f;
        const float avgTemp        = (intact > 0u) ? clampf(sumTemp / static_cast<float>(intact), 0.0f, 1.0f) : 0.0f;

        // 1. 点燃/温度门槛：冷的新鲜木柴（avgTemp < 0.18）几乎不提供燃烧贡献，必须先升温
        const float ignitionFactor = clampf((avgTemp - 0.16f) / 0.50f, 0.0f, 1.0f);

        // 2. 生命周期活跃度因子
        const float combustionFactor = computeCombustionFactor(log);

        // 3. 单根木柴潜在储备与当前燃烧贡献
        const float volFactor   = computeVolumeFactor(log);
        const float intactScale = static_cast<float>(intact) / static_cast<float>(SEGMENTS_PER_LOG);
        log.fuelPotential       = volFactor * log.remainingFuel * intactScale;
        log.burningContribution = log.fuelPotential * ignitionFactor * exposureFactor * combustionFactor;

        // 4. 真实燃料消耗（严格单调递减，绝不为负，绝不因移动恢复）
        const float combustionActivity = clampf(ignitionFactor * exposureFactor * combustionFactor, 0.0f, 1.2f);
        if (combustionActivity > 0.01f && log.remainingFuel > 0.0f && lifeDtSec > 0.0f) {
            const float consumption = cfg_.baseFuelBurnRate * combustionActivity * envBurnMul * lifeDtSec;
            log.remainingFuel = clampf(log.remainingFuel - consumption, 0.0f, log.remainingFuel);
        }

        sumPotential += log.fuelPotential;
        sumBurning   += log.burningContribution;
    }

    totalPotentialFuel_     = sumPotential;
    totalBurningFuel_       = sumBurning;
    potentialCapacityRatio_ = clampf(sumPotential / (cfg_.fuelRefPotential > 0.5f ? cfg_.fuelRefPotential : 5.2f),
                                     0.0f, 1.0f);

    // 非线性软饱和归一化：少量木柴维持温暖小火，多根木柴提供更充足燃烧上限且不无限线性增长
    const float halfSat = (cfg_.fuelHalfSatBurn > 0.1f) ? cfg_.fuelHalfSatBurn : 0.65f;
    if (sumBurning <= 0.001f) {
        targetBurningIntensity_ = 0.0f;
    } else {
        targetBurningIntensity_ = clampf((sumBurning / (sumBurning + halfSat)) * 1.18f, 0.0f, 1.0f);
    }
}

void FuelSupplyModel::update(WoodLog* logs,
                             size_t count,
                             interaction::FireMode mode,
                             float realDtSec,
                             float lifeDtSec) {
    if (logs == nullptr || count == 0u) {
        return;
    }
    if (realDtSec < 0.0f) realDtSec = 0.0f;
    if (realDtSec > 0.1f) realDtSec = 0.1f;
    if (lifeDtSec < 0.0f) lifeDtSec = 0.0f;

    // 1. 按受控频率（默认 15 Hz）汇总所有木柴储备与消耗，降低 CPU 开销
    const float intervalSec = (cfg_.fuelUpdateHz > 1.0f) ? (1.0f / cfg_.fuelUpdateHz) : (1.0f / 15.0f);
    updateAccumSec_ += realDtSec;
    if (updateAccumSec_ >= intervalSec) {
#if FUEL_SUPPLY_DEBUG_SERIAL
        const uint32_t t0 = micros();
#endif
        // 使用累计时间推进消耗，确保频率节流不改变真实消耗速度
        const float batchLifeDt = (realDtSec > 1e-5f) ? (lifeDtSec * (updateAccumSec_ / realDtSec)) : lifeDtSec;
        evaluateAndConsume(logs, count, mode, batchLifeDt);
        updateAccumSec_ = 0.0f;
#if FUEL_SUPPLY_DEBUG_SERIAL
        Serial.printf("[2G-D] pot=%.2f burn=%.2f int=%.2f us=%lu\n",
                      totalPotentialFuel_, totalBurningFuel_, smoothedBurningIntensity_,
                      static_cast<unsigned long>(micros() - t0));
#endif
    }

    // 2. 分层时间平滑：新柴升温增强平滑柔和，燃料不足时先降高度、再降活跃度、最后缓降环境光
    const float tau = (targetBurningIntensity_ >= smoothedBurningIntensity_)
                          ? cfg_.fuelRiseTauSec
                          : cfg_.fuelFallTauSec;
    const float alpha = realDtSec / (tau + realDtSec);
    smoothedBurningIntensity_ = clampf(
        smoothedBurningIntensity_ + (targetBurningIntensity_ - smoothedBurningIntensity_) * alpha,
        0.0f, 1.0f
    );

    // 高度响应略快（燃料衰减时先看到火焰收矮），活跃度居中，环境光最慢（保留余温暖光）
    const float hAlpha = realDtSec / (2.0f + realDtSec);
    const float aAlpha = realDtSec / (2.8f + realDtSec);
    const float lAlpha = realDtSec / (3.8f + realDtSec);

    smoothedHeightSupply_   = clampf(smoothedHeightSupply_   + (smoothedBurningIntensity_ - smoothedHeightSupply_)   * hAlpha, 0.0f, 1.0f);
    smoothedActivitySupply_ = clampf(smoothedActivitySupply_ + (smoothedBurningIntensity_ - smoothedActivitySupply_) * aAlpha, 0.0f, 1.0f);
    smoothedLightingSupply_ = clampf(smoothedLightingSupply_ + (smoothedBurningIntensity_ - smoothedLightingSupply_) * lAlpha, 0.0f, 1.0f);

    // 3. 转换为 FireEngine 与 FireLightingSystem 的能力上限（绝不出现 NaN / 突变）
    const float b = smoothedBurningIntensity_;
    output_.intensityLimit = (b < 0.04f) ? (b * 2.5f) : clampf(0.12f + 1.12f * b, 0.0f, 1.25f);
    output_.heightLimit    = clampf(0.34f + 0.90f * smoothedHeightSupply_,   0.30f, 1.22f);
    output_.activityLimit  = clampf(0.38f + 1.18f * smoothedActivitySupply_, 0.35f, 1.55f);
    output_.lightingLimit  = clampf(0.26f + 0.92f * smoothedLightingSupply_, 0.24f, 1.18f);
    output_.fuelExhausted  = (totalPotentialFuel_ < 0.06f && smoothedBurningIntensity_ < 0.04f);
}

} // namespace wood
