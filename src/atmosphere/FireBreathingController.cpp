#include "FireBreathingController.h"
#include "../flame/VelocityField.h"

namespace atmosphere {

namespace {

inline float clampf(float v, float lo, float hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

} // namespace

FireBreathingController::FireBreathingController()
    : profile_(BreathProfile::FIREPLACE),
      out_{},
      slowPhaseQ8_(0),
      medPhaseQ8_(0),
      swayPhaseQ8_(0),
      driftPhaseQ8_(0) {
    out_.breathIntensity  = 0.50f;
    out_.flameEnergy      = 0.90f;
    out_.brightnessFactor = 1.00f;
    out_.heightFactor     = 1.00f;
    out_.heatFactor       = 1.00f;
    out_.glowFactor       = 1.00f;
    out_.tipSwayNorm      = 0.0f;
}

void FireBreathingController::setProfile(BreathProfile profile) {
    profile_ = profile;
    // 不清零相位，保留连续性，通过后续平滑滤波自然过渡到新场景的幅度范围
}

float FireBreathingController::approachSlew(float cur,
                                            float target,
                                            float dtSec,
                                            float tauSec,
                                            float maxRatePerSec) {
    const float alpha = dtSec / (tauSec + dtSec);
    float delta = (target - cur) * alpha;
    const float maxStep = maxRatePerSec * dtSec;
    if (delta >  maxStep) delta =  maxStep;
    if (delta < -maxStep) delta = -maxStep;
    return cur + delta;
}

float FireBreathingController::sourcePhaseOffset(uint8_t sourceIndex) const {
    const int32_t n = flame::VelocityField::sampleSmoothNoise2D(
        medPhaseQ8_ + static_cast<int32_t>(sourceIndex) * 149,
        slowPhaseQ8_ >> 1,
        821u + sourceIndex * 31u
    );
    return (static_cast<float>(n) / 256.0f) * 0.10f;
}

void FireBreathingController::update(uint32_t dtMs,
                                     interaction::FireMode fireMode,
                                     float soundActivity) {
    if (dtMs > 100u) {
        dtMs = 100u;
    }
    soundActivity = clampf(soundActivity, 0.0f, 1.0f);
    const float dtSec = static_cast<float>(dtMs) / 1000.0f;

    // 三个互质非周期速率相位，保证相邻呼吸周期存在细微差异、永不机械循环
    slowPhaseQ8_  += static_cast<int32_t>((34u  * dtMs) / 1000u); // ~7.5s 尺度
    medPhaseQ8_   += static_cast<int32_t>((86u  * dtMs) / 1000u); // ~3.0s 尺度
    swayPhaseQ8_  += static_cast<int32_t>((128u * dtMs) / 1000u); // ~2.0s 尖端轻摆
    driftPhaseQ8_ += static_cast<int32_t>((19u  * dtMs) / 1000u); // ~13s 慢漂移

    constexpr int32_t WRAP = (1 << 20);
    if (slowPhaseQ8_  >= WRAP) slowPhaseQ8_  -= WRAP;
    if (medPhaseQ8_   >= WRAP) medPhaseQ8_   -= WRAP;
    if (swayPhaseQ8_  >= WRAP) swayPhaseQ8_  -= WRAP;
    if (driftPhaseQ8_ >= WRAP) driftPhaseQ8_ -= WRAP;

    // 采样多尺度连续二维平滑噪声（[-1..+1]）
    const float slowN  = static_cast<float>(flame::VelocityField::sampleSmoothNoise2D(slowPhaseQ8_, driftPhaseQ8_, 907u)) / 256.0f;
    const float medN   = static_cast<float>(flame::VelocityField::sampleSmoothNoise2D(medPhaseQ8_,  slowPhaseQ8_ >> 1, 953u)) / 256.0f;
    const float swayN  = static_cast<float>(flame::VelocityField::sampleSmoothNoise2D(swayPhaseQ8_, driftPhaseQ8_ * 2, 991u)) / 256.0f;

    float targetBreath = clampf(0.5f + slowN * 0.34f + medN * 0.18f, 0.0f, 1.0f);
    float targetEnergy = 1.0f;
    float targetBright = 1.0f;
    float targetHeight = 1.0f;
    float targetHeat   = 1.0f;
    float targetGlow   = 1.0f;
    float targetSway   = swayN;

    if (profile_ == BreathProfile::FIREPLACE) {
        if (fireMode == interaction::FireMode::EMBER) {
            // EMBER 状态：抑制明火呼吸，仅保留余烬和微光的极缓慢起伏
            targetEnergy = 0.25f + slowN * 0.06f;
            targetBright = 0.88f + slowN * 0.05f;
            targetHeight = 0.96f;
            targetHeat   = 0.96f;
            targetGlow   = 0.85f + slowN * 0.12f;
            targetSway   = swayN * 0.20f;
        } else if (fireMode == interaction::FireMode::ROARING) {
            // ROARING 状态：允许稍大的呼吸幅度，顶部高度与光晕变化更舒展
            const float acoustic = soundActivity * 0.08f;
            targetEnergy = 1.08f + slowN * 0.11f + medN * 0.07f + acoustic;
            targetBright = 1.02f + slowN * 0.06f + medN * 0.04f;
            targetHeight = 1.04f + slowN * 0.12f + medN * 0.09f; // 高度变化略大于热量，避免等比缩放
            targetHeat   = 1.00f + slowN * 0.06f + medN * 0.04f;
            targetGlow   = 1.05f + slowN * 0.10f + acoustic * 0.6f;
            targetSway   = swayN * 0.85f;
        } else { // GENTLE
            // GENTLE 状态：柔和、克制、安静的生命节律
            const float acoustic = soundActivity * 0.05f;
            targetEnergy = 0.94f + slowN * 0.07f + medN * 0.04f + acoustic;
            targetBright = 0.98f + slowN * 0.04f + medN * 0.03f;
            targetHeight = 0.98f + slowN * 0.08f + medN * 0.05f;
            targetHeat   = 0.98f + slowN * 0.04f + medN * 0.02f;
            targetGlow   = 0.95f + slowN * 0.07f + acoustic * 0.4f;
            targetSway   = swayN * 0.55f;
        }
    } else {
        // MATCHSTICK 场景：比壁炉更敏捷轻盈的单火苗呼吸与摆动，声音仅产生轻微空气扰动
        const float microAcoustic = soundActivity * 0.08f;
        targetEnergy = 0.96f + slowN * 0.09f + medN * 0.08f;
        targetBright = 0.99f + slowN * 0.05f + medN * 0.05f;
        targetHeight = 1.00f + slowN * 0.11f + medN * 0.09f - microAcoustic * 0.25f;
        targetHeat   = 0.99f + slowN * 0.05f + medN * 0.04f;
        targetGlow   = 0.96f + slowN * 0.10f + medN * 0.06f;
        targetSway   = clampf(swayN * (0.68f + soundActivity * 0.42f), -1.0f, 1.0f);
    }

    // 火柴模式使用更敏捷的平滑时间常数，壁炉保持沉稳厚重
    const bool isMatch = (profile_ == BreathProfile::MATCHSTICK);
    out_.breathIntensity  = approachSlew(out_.breathIntensity,  targetBreath, dtSec, isMatch ? 0.55f : 0.90f, isMatch ? 0.55f : 0.35f);
    out_.flameEnergy      = approachSlew(out_.flameEnergy,      targetEnergy, dtSec, isMatch ? 0.42f : 0.75f, isMatch ? 0.65f : 0.40f);
    out_.brightnessFactor = approachSlew(out_.brightnessFactor, targetBright, dtSec, isMatch ? 0.45f : 0.80f, isMatch ? 0.55f : 0.30f);
    out_.heightFactor     = approachSlew(out_.heightFactor,     targetHeight, dtSec, isMatch ? 0.36f : 0.65f, isMatch ? 0.72f : 0.42f);
    out_.heatFactor       = approachSlew(out_.heatFactor,       targetHeat,   dtSec, isMatch ? 0.48f : 0.85f, isMatch ? 0.50f : 0.30f);
    out_.glowFactor       = approachSlew(out_.glowFactor,       targetGlow,   dtSec, isMatch ? 0.65f : 1.15f, isMatch ? 0.48f : 0.28f);
    out_.tipSwayNorm      = approachSlew(out_.tipSwayNorm,      targetSway,   dtSec, isMatch ? 0.26f : 0.45f, isMatch ? 1.85f : 1.20f);
}

} // namespace atmosphere
