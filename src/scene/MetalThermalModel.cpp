#include "MetalThermalModel.h"
#include <math.h>

namespace scene {

namespace {

inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

} // namespace

MetalThermalModel::MetalThermalModel()
    : cfg_(MetalThermalConfig::makeDefault()),
      smoothHeatInput_(0.5f),
      smoothTiltBiasX_(0.0f),
      avgTemp_(0.18f),
      impactFlash_(0.0f),
      impactU_(0.5f),
      simAccumSec_(0.0f) {
    reset(cfg_);
}

void MetalThermalModel::reset(const MetalThermalConfig& cfg) {
    cfg_             = cfg;
    smoothHeatInput_ = 0.50f;
    smoothTiltBiasX_ = 0.0f;
    impactFlash_     = 0.0f;
    impactU_         = 0.5f;
    simAccumSec_     = 0.0f;

    float sum = 0.0f;
    for (size_t i = 0; i < kZoneCount; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kZoneCount - 1u); // 0..1
        const float d = fabsf(u - 0.5f) * 2.0f; // 0=中心, 1=两端

        // 中央区域更接近炉心加热更强，两端散热更快
        zoneHeatWeight_[i] = clampf(1.06f - d * d * 0.42f, 0.55f, 1.08f);
        zoneCoolMul_[i]    = clampf(0.86f + d * d * 0.48f, 0.85f, 1.38f);
        zoneTemp_[i]       = clampf(cfg_.initialTemp * (1.0f - d * 0.25f), cfg_.ambientTemp, 1.0f);
        sum += zoneTemp_[i];
    }
    avgTemp_ = sum / static_cast<float>(kZoneCount);
}

void MetalThermalModel::update(float dtSec, float rawHeatInput, float tiltBiasX) {
    if (!isfinite(dtSec) || dtSec <= 0.0f) {
        return;
    }
    if (dtSec > 0.1f) {
        dtSec = 0.1f;
    }

    // 1. 平滑炉火热输入与倾角偏置（金属具有大热惯性，过滤火焰快速闪烁与 IMU 噪声）
    const float clampedIn   = clampf(rawHeatInput, 0.0f, 1.0f);
    const float clampedTilt = clampf(tiltBiasX, -1.0f, 1.0f);
    smoothHeatInput_ += (clampedIn   - smoothHeatInput_) * (dtSec / (1.35f + dtSec));
    smoothTiltBiasX_ += (clampedTilt - smoothTiltBiasX_) * (dtSec / (0.85f + dtSec));

    // 2. 撞击短时视觉闪烁独立平滑衰减（不影响真实基础温度）
    impactFlash_ = clampf(impactFlash_ - dtSec * 5.8f, 0.0f, 1.0f);

    // 3. 低频固定步长热力学积分（约 15 Hz 更新一次空间传导与温升，极低 CPU 开销）
    simAccumSec_ += dtSec;
    constexpr float kThermalStepSec = 1.0f / 15.0f;
    if (simAccumSec_ < kThermalStepSec) {
        return;
    }

    const float stepDt = (simAccumSec_ > 0.15f) ? 0.15f : simAccumSec_;
    simAccumSec_ = 0.0f;

    float prevT[kZoneCount];
    for (size_t i = 0; i < kZoneCount; ++i) {
        prevT[i] = zoneTemp_[i];
    }

    float sum = 0.0f;
    for (size_t i = 0; i < kZoneCount; ++i) {
        const float tCur = prevT[i];
        const float u    = static_cast<float>(i) / static_cast<float>(kZoneCount - 1u);

        // 轻微的环境倾角对左右两侧加热权重偏置（<= ±10%，平滑无闪烁）
        const float tiltWeight = 1.0f + (u - 0.5f) * 2.0f * smoothTiltBiasX_ * 0.10f;
        const float localHeatIn = clampf(smoothHeatInput_ * zoneHeatWeight_[i] * tiltWeight, 0.0f, 1.15f);

        // dT/dt = heating - cooling + neighbor_conduction
        const float heating = localHeatIn * cfg_.heatingRate * (1.0f - tCur);
        const float cooling = cfg_.coolingRate * zoneCoolMul_[i] * (tCur - cfg_.ambientTemp);

        const float tLeft  = (i > 0u) ? prevT[i - 1u] : tCur;
        const float tRight = (i + 1u < kZoneCount) ? prevT[i + 1u] : tCur;
        const float diffusion = cfg_.conductionRate * (tLeft + tRight - 2.0f * tCur);

        const float nextT = clampf(tCur + (heating - cooling + diffusion) * stepDt,
                                   cfg_.ambientTemp, 1.0f);
        zoneTemp_[i] = nextT;
        sum += nextT;
    }
    avgTemp_ = sum / static_cast<float>(kZoneCount);
}

void MetalThermalModel::triggerImpactFlash(float uHit, float strength) {
    impactU_     = clampf(uHit, 0.0f, 1.0f);
    impactFlash_ = clampf(strength, 0.0f, 1.0f);
}

float MetalThermalModel::sampleTemperature(float u, float v) const {
    const float pos = clampf(u, 0.0f, 1.0f) * static_cast<float>(kZoneCount - 1u);
    const size_t i0 = static_cast<size_t>(pos);
    const size_t i1 = (i0 + 1u < kZoneCount) ? (i0 + 1u) : i0;
    const float  f  = pos - static_cast<float>(i0);

    const float baseT = lerpf(zoneTemp_[i0], zoneTemp_[i1], f);

    // 纵向细节：靠近下方受热区略暖，上方暴露空气面略暗（保留金属轮廓与厚度感）
    const float vClamp = clampf(v, 0.0f, 1.0f);
    const float vertBias = (vClamp - 0.45f) * 0.065f;
    return clampf(baseT + vertBias, 0.0f, 1.0f);
}

float MetalThermalModel::sampleImpactFlashAt(float u) const {
    if (impactFlash_ <= 0.01f) {
        return 0.0f;
    }
    const float dist = fabsf(clampf(u, 0.0f, 1.0f) - impactU_) / 0.24f;
    if (dist >= 1.0f) {
        return 0.0f;
    }
    const float w = 1.0f - dist * dist;
    return impactFlash_ * w;
}

} // namespace scene
