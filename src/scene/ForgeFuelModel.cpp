#include "ForgeFuelModel.h"
#include "../flame/VelocityField.h"
#include <math.h>
#include <string.h>

namespace scene {

namespace {

inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

} // namespace

ForgeFuelModel::ForgeFuelModel()
    : cfg_(ForgeFuelConfig::makeDefault()),
      heatOut_{},
      phase_(ForgeBurnPhase::IGNITING),
      fuelAmount_(0.88f),
      burnIntensity_(0.55f),
      emberIntensity_(0.45f),
      avgCoalTemp_(0.50f),
      smoothTiltX_(0.0f),
      simAccumSec_(0.0f),
      breathPhaseQ8_(0),
      rngState_(0x6D04F02Eu) {
    memset(coals_, 0, sizeof(coals_));
    reset(cfg_);
}

uint32_t ForgeFuelModel::nextRand() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return x;
}

float ForgeFuelModel::randFloat(float lo, float hi) {
    const float t = static_cast<float>(nextRand() & 0xFFFFu) / 65535.0f;
    return lo + (hi - lo) * t;
}

void ForgeFuelModel::reset(const ForgeFuelConfig& cfg) {
    cfg_            = cfg;
    fuelAmount_     = clampf(cfg_.initialFuel, 0.0f, 1.0f);
    phase_          = ForgeBurnPhase::IGNITING;
    burnIntensity_  = 0.58f;
    emberIntensity_ = 0.48f;
    smoothTiltX_    = 0.0f;
    simAccumSec_    = 0.0f;
    breathPhaseQ8_  = 0;

    float tempSum = 0.0f;
    for (size_t i = 0; i < kCoalCount; ++i) {
        ForgeCoalState& c = coals_[i];
        const float u     = static_cast<float>(i) / static_cast<float>(kCoalCount - 1u);
        const float arch  = 1.0f - 4.0f * (u - 0.5f) * (u - 0.5f); // 中央 1.0，边缘 0.0
        const bool upperRow = (i % 3u == 1u);

        c.x           = 30.0f + u * 180.0f + randFloat(-4.0f, 4.0f);
        c.y           = (upperRow ? 122.0f : 128.0f) - arch * 3.5f + randFloat(-2.0f, 2.0f);
        c.rx          = randFloat(7.0f, 11.5f);
        c.ry          = randFloat(3.8f, 5.8f);
        c.angle       = randFloat(-0.4f, 0.4f);
        c.spatialBias = clampf(0.42f + arch * 0.58f + randFloat(-0.06f, 0.06f), 0.36f, 1.0f);
        c.burnRateMul = randFloat(0.74f, 1.32f);
        c.fuel        = clampf(cfg_.initialFuel * (0.78f + arch * 0.32f + randFloat(-0.10f, 0.10f)), 0.35f, 1.0f);
        // 初始进入时炉膛已开始引燃，呈现明显红热缝隙与初期炭火，避免黑屏等待
        c.temperature  = clampf(0.32f + c.spatialBias * 0.34f + randFloat(-0.05f, 0.05f), 0.24f, 0.72f);
        c.charProgress = randFloat(0.28f, 0.52f);
        c.emberLevel   = clampf(c.temperature * 0.65f, 0.15f, 0.60f);
        c.ashProgress  = 0.04f;
        c.seed         = nextRand();
        tempSum += c.temperature;
    }
    avgCoalTemp_ = tempSum / static_cast<float>(kCoalCount);

    heatOut_.flameHeat   = 0.55f;
    heatOut_.emberHeat   = 0.24f;
    heatOut_.totalHeat   = 0.79f;
    heatOut_.ambientGlow = 0.62f;
    heatOut_.flameScale  = 0.72f;
    heatOut_.phase       = phase_;
}

void ForgeFuelModel::updatePhase() {
    // 由连续燃料与温度状态自然驱动阶段迁移，不使用固定计时器生硬切换
    switch (phase_) {
        case ForgeBurnPhase::IGNITING:
            if (avgCoalTemp_ >= 0.58f && fuelAmount_ > 0.40f) {
                phase_ = ForgeBurnPhase::ACTIVE_BURNING;
            } else if (fuelAmount_ <= 0.18f) {
                phase_ = ForgeBurnPhase::DECLINING;
            }
            break;

        case ForgeBurnPhase::ACTIVE_BURNING:
            if (fuelAmount_ <= 0.38f) {
                phase_ = ForgeBurnPhase::DECLINING;
            }
            break;

        case ForgeBurnPhase::DECLINING:
            if (fuelAmount_ <= 0.11f || burnIntensity_ <= 0.12f) {
                phase_ = ForgeBurnPhase::EMBER_ONLY;
            }
            break;

        case ForgeBurnPhase::EMBER_ONLY:
            if (emberIntensity_ <= 0.05f && avgCoalTemp_ <= 0.11f) {
                phase_ = ForgeBurnPhase::EXHAUSTED;
            }
            break;

        case ForgeBurnPhase::EXHAUSTED:
            // 终态保持暗灰冷却，除非外部重置炉膛
            break;
    }
}

void ForgeFuelModel::update(float dtSec, uint32_t dtMs, float tiltBiasX) {
    if (!isfinite(dtSec) || dtSec <= 0.0f) {
        return;
    }
    if (dtSec > 0.1f) {
        dtSec = 0.1f;
    }

    // 1. 慢速呼吸相位（驱动余烬热惯性呼吸，不跟随火焰每帧闪烁）
    breathPhaseQ8_ += static_cast<int32_t>((34u * dtMs) / 1000u);
    if (breathPhaseQ8_ >= (1 << 20)) {
        breathPhaseQ8_ -= (1 << 20);
    }
    smoothTiltX_ += (clampf(tiltBiasX, -1.0f, 1.0f) - smoothTiltX_) * (dtSec / (0.90f + dtSec));

    // 2. 低频（15 Hz）推进炭块独立热力学与燃料消耗，极低开销
    simAccumSec_ += dtSec;
    constexpr float kFuelStepSec = 1.0f / 15.0f;
    if (simAccumSec_ < kFuelStepSec) {
        return;
    }
    const float stepDt = (simAccumSec_ > 0.15f) ? 0.15f : simAccumSec_;
    simAccumSec_ = 0.0f;

    float fuelSum  = 0.0f;
    float tempSum  = 0.0f;
    float emberSum = 0.0f;

    for (size_t i = 0; i < kCoalCount; ++i) {
        ForgeCoalState& c = coals_[i];
        const float u = static_cast<float>(i) / static_cast<float>(kCoalCount - 1u);

        // 平滑余烬呼吸噪声（每块炭相位独立）
        const int32_t n = flame::VelocityField::sampleSmoothNoise2D(
            breathPhaseQ8_ + static_cast<int32_t>(i * 43u),
            static_cast<int32_t>(c.seed & 0xFFu),
            1907u + i * 29u
        );
        const float wave = (static_cast<float>(n) / 256.0f) * 0.09f;

        // 轻微倾角影响炭床左右空气对流权重（克制平滑，不导致阶段突变）
        const float airBias = 1.0f + (u - 0.5f) * 2.0f * smoothTiltX_ * 0.14f;

        // 2a. 独立燃料消耗：中央旺火区消耗略快，个体差异导致不同步
        if (c.fuel > 0.001f) {
            const float localBurnRate = cfg_.fuelBurnRate * c.burnRateMul * (0.65f + 0.55f * c.spatialBias) * airBias;
            c.fuel = clampf(c.fuel - localBurnRate * stepDt, 0.0f, 1.0f);
        }

        // 2b. 炭块温度演化：有燃料时升温至红热，燃料枯竭后转入自然冷却
        const float fuelDrive = clampf(c.fuel / 0.35f, 0.0f, 1.0f);
        const float targetTemp = (c.fuel > 0.02f)
                                     ? clampf((0.28f + 0.66f * c.spatialBias) * fuelDrive + wave, 0.08f, 0.96f)
                                     : 0.04f;
        const float rate = (targetTemp > c.temperature)
                               ? cfg_.coalHeatRate * (0.75f + 0.45f * c.spatialBias)
                               : cfg_.coalCoolRate * (1.15f - 0.30f * c.spatialBias);
        c.temperature += (targetTemp - c.temperature) * clampf(rate * stepDt, 0.0f, 1.0f);
        c.temperature  = clampf(c.temperature, 0.03f, 0.98f);

        // 2c. 表面不可逆炭化与后期灰烬质感推进
        if (c.temperature > 0.25f) {
            c.charProgress = clampf(c.charProgress + (c.temperature * 0.045f * c.burnRateMul) * stepDt,
                                    c.charProgress, 1.0f);
        }
        if (c.fuel < 0.42f && c.charProgress > 0.55f) {
            const float ashTarget = clampf(1.0f - (c.fuel / 0.42f), 0.0f, 0.92f);
            if (ashTarget > c.ashProgress) {
                c.ashProgress = clampf(c.ashProgress + cfg_.ashGrowRate * stepDt, c.ashProgress, ashTarget);
            }
        }

        // 2d. 内部余烬强度（具有显著热惯性，衰退期依然保留红热裂纹发光）
        const float targetEmber = clampf((c.temperature - 0.10f) / 0.72f + wave * 0.5f, 0.0f, 1.0f) *
                                  clampf(1.0f - c.ashProgress * 0.45f, 0.25f, 1.0f);
        if (targetEmber > c.emberLevel) {
            c.emberLevel += (targetEmber - c.emberLevel) * clampf(0.45f * stepDt, 0.0f, 1.0f);
        } else {
            c.emberLevel = clampf(c.emberLevel - cfg_.emberDecayRate * stepDt, targetEmber, 1.0f);
        }

        fuelSum  += c.fuel;
        tempSum  += c.temperature;
        emberSum += c.emberLevel;
    }

    fuelAmount_     = fuelSum / static_cast<float>(kCoalCount);
    avgCoalTemp_    = tempSum / static_cast<float>(kCoalCount);
    emberIntensity_ = clampf(emberSum / static_cast<float>(kCoalCount), 0.0f, 1.0f);

    // 3. 活跃燃烧强度与阶段迁移
    const float rawBurn = clampf((fuelAmount_ - 0.08f) / 0.52f, 0.0f, 1.0f) *
                          clampf((avgCoalTemp_ - 0.16f) / 0.48f, 0.0f, 1.0f);
    burnIntensity_ += (rawBurn - burnIntensity_) * clampf(0.95f * stepDt, 0.0f, 1.0f);
    updatePhase();

    // 4. 计算平滑只读输出 ForgeHeatOutput（绝不突然跳零）
    float targetFlameHeat = 0.0f;
    float targetFlameScale = 0.0f;
    if (phase_ == ForgeBurnPhase::IGNITING) {
        targetFlameHeat  = clampf(0.42f + avgCoalTemp_ * 0.45f, 0.35f, 0.78f);
        targetFlameScale = clampf(0.55f + avgCoalTemp_ * 0.55f, 0.45f, 0.92f);
    } else if (phase_ == ForgeBurnPhase::ACTIVE_BURNING) {
        targetFlameHeat  = clampf(0.58f + burnIntensity_ * 0.32f, 0.50f, 0.90f);
        targetFlameScale = clampf(0.78f + burnIntensity_ * 0.22f, 0.68f, 1.0f);
    } else if (phase_ == ForgeBurnPhase::DECLINING) {
        targetFlameHeat  = clampf(burnIntensity_ * 0.65f, 0.0f, 0.65f);
        targetFlameScale = clampf(burnIntensity_ * 0.85f, 0.08f, 0.78f);
    } else if (phase_ == ForgeBurnPhase::EMBER_ONLY) {
        targetFlameHeat  = 0.0f;
        targetFlameScale = 0.0f;
    } else {
        targetFlameHeat  = 0.0f;
        targetFlameScale = 0.0f;
    }

    const float targetEmberHeat = (phase_ == ForgeBurnPhase::EXHAUSTED)
                                      ? clampf(emberIntensity_ * 0.22f, 0.0f, 0.10f)
                                      : clampf(emberIntensity_ * 0.44f, 0.0f, 0.44f);
    const float targetTotalHeat = clampf(targetFlameHeat * 0.74f + targetEmberHeat * 0.85f, 0.0f, 1.0f);
    const float targetGlow      = clampf(targetFlameScale * 0.64f + emberIntensity_ * 0.42f, 0.02f, 0.95f);

    const float outAlpha = clampf(1.25f * stepDt, 0.0f, 1.0f);
    heatOut_.flameHeat   += (targetFlameHeat  - heatOut_.flameHeat)   * outAlpha;
    heatOut_.emberHeat   += (targetEmberHeat  - heatOut_.emberHeat)   * outAlpha;
    heatOut_.totalHeat   += (targetTotalHeat  - heatOut_.totalHeat)   * outAlpha;
    heatOut_.ambientGlow += (targetGlow       - heatOut_.ambientGlow) * outAlpha;
    heatOut_.flameScale  += (targetFlameScale - heatOut_.flameScale)  * outAlpha;
    heatOut_.phase        = phase_;
}

} // namespace scene
