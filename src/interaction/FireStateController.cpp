#include "FireStateController.h"

namespace interaction {

FireStateController::FireStateController()
    : cfg_(FireControllerConfig::makeDefault()),
      fuel_(cfg_.fuel),
      mode_(FireMode::GENTLE),
      params_{},
      roaringEnterAccMs_(0u),
      roaringExitAccMs_(0u),
      refueling_(false),
      refuelElapsedMs_(0u),
      ignitionSparkFired_(false) {
    init(cfg_);
}

void FireStateController::init(const FireControllerConfig& cfg) {
    cfg_ = cfg;
    fuel_.setConfig(cfg_.fuel);
    fuel_.refill();

    mode_               = FireMode::GENTLE;
    roaringEnterAccMs_  = 0u;
    roaringExitAccMs_   = 0u;
    refueling_          = false;
    refuelElapsedMs_    = 0u;
    ignitionSparkFired_ = false;

    // 初始直接位于温柔燃烧稳态
    params_.flameIntensity     = 0.86f;
    params_.flameHeight        = 0.88f;
    params_.turbulence         = 0.78f;
    params_.sparkRate          = 0.55f;
    params_.emberBrightness    = 0.88f;
    params_.ambientGlowScale   = 0.82f;
    params_.injectHeat         = true;
    params_.refueling          = false;
    params_.refuelProgress     = 0.0f;
    params_.ignitionSparkEvent = false;
}

float FireStateController::smoothExp(float cur, float target, float dtSec, float tauSec) {
    if (tauSec <= 0.001f) {
        return target;
    }
    const float alpha = dtSec / (tauSec + dtSec);
    return cur + (target - cur) * alpha;
}

bool FireStateController::requestRefuel() {
    // 严格规则：仅在 EMBER 锁定状态下按 BtnA 才可添柴恢复；
    // GENTLE 或 ROARING 状态下按 BtnA 不增加燃料。
    if (mode_ != FireMode::EMBER || refueling_) {
        return false;
    }
    refueling_          = true;
    refuelElapsedMs_    = 0u;
    ignitionSparkFired_ = false;
    return true;
}

void FireStateController::debugDrainFuelTo(float fuelValue) {
    if (refueling_) {
        return;
    }
    fuel_.setFuel(fuelValue);
}

void FireStateController::update(uint32_t dtMs, float soundActivity) {
    if (dtMs > 200u) {
        dtMs = 200u;
    }
    if (soundActivity < 0.0f) soundActivity = 0.0f;
    if (soundActivity > 1.0f) soundActivity = 1.0f;

    const float dtSec = static_cast<float>(dtMs) / 1000.0f;
    params_.ignitionSparkEvent = false;

    // ─────────────────────────────────────────────────────────────
    // 1. 状态转换与燃料消耗逻辑
    // ─────────────────────────────────────────────────────────────
    if (refueling_) {
        // 正在播放 BtnA 添柴重燃连续过渡动画
        fuel_.consume(dtMs, 0.0f);
        refuelElapsedMs_ += dtMs;
        float p = static_cast<float>(refuelElapsedMs_) / static_cast<float>(cfg_.refuelAnimMs);
        if (p > 1.0f) p = 1.0f;

        params_.refueling      = true;
        params_.refuelProgress = p;

        // 动画阶段：
        // 0.00~0.35 新木柴落入壁炉底部
        // 0.25~0.65 余烬逐渐增强
        // 0.45~1.00 新火焰重新点燃并柔和升起
        if (p >= 0.48f && !ignitionSparkFired_) {
            ignitionSparkFired_        = true;
            params_.ignitionSparkEvent = true;
        }

        if (refuelElapsedMs_ >= cfg_.refuelAnimMs) {
            refueling_             = false;
            refuelElapsedMs_       = 0u;
            params_.refueling      = false;
            params_.refuelProgress = 0.0f;
            fuel_.refill();
            mode_                  = FireMode::GENTLE;
            roaringEnterAccMs_     = 0u;
            roaringExitAccMs_      = 0u;
        }
    } else if (mode_ == FireMode::EMBER) {
        // EMBER 锁定状态：停止消耗、完全忽略声音，等待 BtnA 添柴
        fuel_.consume(dtMs, 0.0f);
        roaringEnterAccMs_     = 0u;
        roaringExitAccMs_      = 0u;
        params_.refueling      = false;
        params_.refuelProgress = 0.0f;
    } else {
        // GENTLE / ROARING：按当前模式消耗燃料，状态切换不重置燃料
        const float drainRate = (mode_ == FireMode::ROARING)
                                    ? cfg_.fuel.roaringDrainPerMin
                                    : cfg_.fuel.gentleDrainPerMin;
        fuel_.consume(dtMs, drainRate);

        if (fuel_.isEmpty()) {
            // 燃料归零 -> 进入 EMBER 锁定状态
            mode_              = FireMode::EMBER;
            roaringEnterAccMs_ = 0u;
            roaringExitAccMs_  = 0u;
        } else if (mode_ == FireMode::GENTLE) {
            // 滞回进入判断：需持续高于进入阈值超过 enterRoaringHoldMs
            if (soundActivity >= cfg_.enterRoaringActivity) {
                roaringEnterAccMs_ += dtMs;
                if (roaringEnterAccMs_ >= cfg_.enterRoaringHoldMs) {
                    mode_              = FireMode::ROARING;
                    roaringEnterAccMs_ = 0u;
                    roaringExitAccMs_  = 0u;
                }
            } else {
                // 缓慢衰减累积计时，防止瞬时拍手累加
                roaringEnterAccMs_ = (roaringEnterAccMs_ > dtMs * 2u) ? (roaringEnterAccMs_ - dtMs * 2u) : 0u;
            }
        } else { // FireMode::ROARING
            // 滞回退出判断：需持续低于退出阈值超过 exitRoaringHoldMs
            if (soundActivity <= cfg_.exitRoaringActivity) {
                roaringExitAccMs_ += dtMs;
                if (roaringExitAccMs_ >= cfg_.exitRoaringHoldMs) {
                    mode_              = FireMode::GENTLE;
                    roaringEnterAccMs_ = 0u;
                    roaringExitAccMs_  = 0u;
                }
            } else {
                roaringExitAccMs_ = (roaringExitAccMs_ > dtMs * 2u) ? (roaringExitAccMs_ - dtMs * 2u) : 0u;
            }
        }
    }

    // ─────────────────────────────────────────────────────────────
    // 2. 计算目标视觉参数并按独立时间常数平滑过渡
    // ─────────────────────────────────────────────────────────────
    float targetIntensity = 0.86f;
    float targetHeight    = 0.88f;
    float targetTurb      = 0.78f;
    float targetSpark     = 0.55f;
    float targetEmber     = 0.88f;
    float targetGlow      = 0.82f;
    bool  wantInject      = true;

    if (refueling_) {
        const float p = params_.refuelProgress;
        // 0.00~0.42: 新木柴落下，余烬先增强，火焰尚未升起
        // 0.42~1.00: 火焰从木柴间渐次重新燃起
        const float emberRamp = (p < 0.20f) ? 0.0f : ((p > 0.70f) ? 1.0f : (p - 0.20f) / 0.50f);
        const float flameRamp = (p < 0.42f) ? 0.0f : ((p - 0.42f) / 0.58f);

        wantInject      = (p >= 0.42f);
        targetIntensity = 0.25f + 0.65f * flameRamp;
        targetHeight    = 0.55f + 0.35f * flameRamp;
        targetTurb      = 0.55f + 0.28f * flameRamp;
        targetSpark     = (p >= 0.45f) ? 1.15f : 0.15f;
        targetEmber     = 0.62f + 0.46f * emberRamp;
        targetGlow      = 0.30f + 0.55f * emberRamp;
    } else if (mode_ == FireMode::EMBER) {
        // 燃料耗尽：火焰逐步熄灭，保留温热红色余烬与微弱环境光
        wantInject      = (params_.flameIntensity > 0.18f);
        targetIntensity = 0.0f;
        targetHeight    = 0.42f;
        targetTurb      = 0.45f;
        targetSpark     = 0.08f; // 极偶发 1 颗微弱余烬火星
        targetEmber     = 0.64f; // 保持明显的红色余烬生命感
        targetGlow      = 0.28f; // 保留柔和微弱的暗橙环境光
    } else if (mode_ == FireMode::ROARING) {
        // 旺盛燃烧：随声音活跃度在旺盛区间内细腻呼吸
        const float boost = (soundActivity > 0.4f) ? ((soundActivity - 0.4f) / 0.6f) : 0.0f;
        wantInject      = true;
        targetIntensity = 1.08f + 0.12f * boost;
        targetHeight    = 1.10f + 0.12f * boost;
        targetTurb      = 1.32f + 0.24f * boost;
        targetSpark     = 1.55f + 0.55f * boost;
        targetEmber     = 1.16f;
        targetGlow      = 1.10f;
    } else { // FireMode::GENTLE
        // 温柔燃烧：安静时柔和稳定，有轻柔声音时微幅呼吸但不跳入 ROARING
        const float subtle = soundActivity * 0.14f;
        // 燃料极低（< 8%）时火焰轻微收矮，提前给出自然“快烧完了”的视觉暗示
        const float lowFuelScale = (fuel_.fuel() < 8.0f) ? (0.72f + 0.28f * (fuel_.fuel() / 8.0f)) : 1.0f;

        wantInject      = true;
        targetIntensity = (0.85f + subtle) * lowFuelScale;
        targetHeight    = (0.86f + subtle) * lowFuelScale;
        targetTurb      = 0.76f + subtle * 1.1f;
        targetSpark     = 0.52f + subtle * 1.5f;
        targetEmber     = 0.88f;
        targetGlow      = 0.80f * lowFuelScale;
    }

    // 独立平滑速度：火焰响应较快，余烬与环境光更缓慢
    params_.flameIntensity   = smoothExp(params_.flameIntensity,   targetIntensity, dtSec, (mode_ == FireMode::EMBER) ? 0.85f : 0.48f);
    params_.flameHeight      = smoothExp(params_.flameHeight,      targetHeight,    dtSec, 0.58f);
    params_.turbulence       = smoothExp(params_.turbulence,       targetTurb,      dtSec, 0.68f);
    params_.sparkRate        = smoothExp(params_.sparkRate,        targetSpark,     dtSec, 0.75f);
    params_.emberBrightness  = smoothExp(params_.emberBrightness,  targetEmber,     dtSec, 1.80f);
    params_.ambientGlowScale = smoothExp(params_.ambientGlowScale, targetGlow,      dtSec, 1.40f);
    params_.injectHeat       = wantInject;
}

} // namespace interaction
