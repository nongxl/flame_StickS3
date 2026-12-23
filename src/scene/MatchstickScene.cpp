#include "MatchstickScene.h"
#include "../config.h"
#include "../flame/FlameEngine.h"
#include "../flame/FlamePalette.h"
#include "../flame/VelocityField.h"
#include "../interaction/AmbientSoundAnalyzer.h"
#include "../atmosphere/FireBreathingController.h"
#include "../atmosphere/FireLightingSystem.h"
#include "../audio/SoundEffectPlayer.h"
#include "../render/PixelRenderTarget.h"
#include "../render/PixelPalette.h"
#include "../render/PixelColorMapper.h"
#include "../render/PixelGeometry.h"
#include <math.h>
#include <string.h>

namespace scene {

namespace {

inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return lgfx::color565(r, g, b);
}

inline uint16_t addBlend565(uint16_t bg, uint8_t r, uint8_t g, uint8_t b, bool swapped) {
    if (swapped) {
        bg = flame::FlamePalette::swap16(bg);
    }
    uint32_t nr = ((bg >> 11) & 0x1Fu) + (r >> 3);
    uint32_t ng = ((bg >>  5) & 0x3Fu) + (g >> 2);
    uint32_t nb = ( bg        & 0x1Fu) + (b >> 3);
    if (nr > 31u) nr = 31u;
    if (ng > 63u) ng = 63u;
    if (nb > 31u) nb = 31u;
    uint16_t out = static_cast<uint16_t>((nr << 11) | (ng << 5) | nb);
    return swapped ? flame::FlamePalette::swap16(out) : out;
}

inline uint16_t alphaBlend565(uint16_t bg, uint8_t r, uint8_t g, uint8_t b, uint8_t alphaQ8, bool swapped) {
    if (alphaQ8 == 0u) {
        return bg;
    }
    if (swapped) {
        bg = flame::FlamePalette::swap16(bg);
    }
    const uint32_t bgR = ((bg >> 11) & 0x1Fu) << 3;
    const uint32_t bgG = ((bg >>  5) & 0x3Fu) << 2;
    const uint32_t bgB = ( bg        & 0x1Fu) << 3;
    const uint32_t inv = 256u - alphaQ8;

    const uint8_t outR = static_cast<uint8_t>((bgR * inv + static_cast<uint32_t>(r) * alphaQ8) >> 8);
    const uint8_t outG = static_cast<uint8_t>((bgG * inv + static_cast<uint32_t>(g) * alphaQ8) >> 8);
    const uint8_t outB = static_cast<uint8_t>((bgB * inv + static_cast<uint32_t>(b) * alphaQ8) >> 8);

    uint16_t out = flame::FlamePalette::rgb565(outR, outG, outB);
    return swapped ? flame::FlamePalette::swap16(out) : out;
}

} // namespace

MatchstickScene::MatchstickScene()
    : cfg_(MatchstickConfig::makeDefault()),
      baseFlameCfg_(flame::FlameConfig::makeMatchstick()),
      state_(MatchstickState::UNLIT),
      matchId_(0u),
      matchSeed_(0x4D415443u),
      stateElapsedMs_(0u),
      burnProgress_(0.0f),
      headCharLevel_(0.0f),
      headSwellPx_(0.0f),
      headShrinkPx_(0.0f),
      headHotspotLevel_(0.0f),
      headHeatSpread_(0.22f),
      headHotspotU_(-0.22f),
      headHotspotV_(-0.20f),
      ignitionSparkFired_(false),
      flameScale_(0.0f),
      ignitionFlash_(0.0f),
      emberHeat_(0.0f),
      glowScale_(0.0f),
      emberBreathPhaseQ8_(0),
      flameDynPhaseQ8_(0),
      reigniting_(false),
      reigniteSwapped_(false),
      reigniteElapsedMs_(0u),
      matchVisAlpha_(1.0f),
      matchShiftY_(0.0f),
      topX_(72.0f),
      topY_(114.0f),
      botX_(58.0f),
      botY_(239.0f),
      stickHalfW_(5.0f),
      bendDirSign_(1.0f),
      bendStrength_(1.0f),
      bendScurveBias_(0.0f),
      nextIgnSmokeMs_(0u),
      nextEmberSparkMs_(1800u),
      nextSmokeSpawnMs_(160u),
      smokeTimePhaseQ8_(0),
      rngState_(0x7F4A7C15u),
      hasInitializedMatch_(false),
      gravX_(0.0f),
      gravY_(1.0f),
      gravZ_(0.0f),
      buoyX_(0.0f),
      buoyY_(-1.0f),
      prevBuoyX_(0.0f),
      tiltWindX_(0.0f),
      burnGravityMul_(1.0f),
      blowOutAccumMs_(0u),
      strikeCooldownMs_(0u) {
    memset(zones_, 0, sizeof(zones_));
    memset(sparks_, 0, sizeof(sparks_));
    memset(smoke_, 0, sizeof(smoke_));

    // 适度提升火柴火苗活跃度，使倾斜与空气流动更灵动
    baseFlameCfg_.velocity.upwardSpeed   = static_cast<int16_t>((static_cast<int32_t>(baseFlameCfg_.velocity.upwardSpeed) * 112) / 100);
    baseFlameCfg_.velocity.swayAmpX      = static_cast<int16_t>((static_cast<int32_t>(baseFlameCfg_.velocity.swayAmpX) * 125) / 100);
    baseFlameCfg_.velocity.lowFreqSpeed  = static_cast<uint16_t>((static_cast<uint32_t>(baseFlameCfg_.velocity.lowFreqSpeed) * 120u) / 100u);
    baseFlameCfg_.velocity.highFreqSpeed = static_cast<uint16_t>((static_cast<uint32_t>(baseFlameCfg_.velocity.highFreqSpeed) * 120u) / 100u);
}

uint32_t MatchstickScene::nextRand() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return x;
}

float MatchstickScene::randFloat(float lo, float hi) {
    const float t = static_cast<float>(nextRand() & 0xFFFFu) / 65535.0f;
    return lo + (hi - lo) * t;
}

void MatchstickScene::initShaftZones() {
    memset(zones_, 0, sizeof(zones_));

    for (size_t i = 0; i < kShaftZones; ++i) {
        MatchZone& z = zones_[i];
        z.charProgress  = 0.0f;
        z.preheatLevel  = 0.0f;
        z.heatLevel     = 0.0f;
        z.emberLevel    = 0.0f;
        z.crackLevel    = 0.0f;
        z.variationSeed = nextRand();

        z.sideBiasL    = randFloat(-0.036f, 0.038f);
        z.sideBiasR    = randFloat(-0.036f, 0.038f);
        z.emberCoolMul = randFloat(0.74f, 1.36f);

        // Phase 3：沿木杆方向为主的细长纵向裂纹（允许稀疏短分支，绝不形成规则网格）
        z.hasCrack      = ((z.variationSeed % 100u) < 48u) ? 1u : 0u;
        z.crackStartW   = static_cast<int8_t>(static_cast<int>((z.variationSeed >> 8) % 5u) - 2);
        z.crackAlongLen = static_cast<int8_t>(3 + static_cast<int>((z.variationSeed >> 12) % 4u)); // 3..6px 纵向
        z.crackCrossOff = static_cast<int8_t>(static_cast<int>((z.variationSeed >> 16) % 3u) - 1); // -1..+1px 微偏
        z.crackBranch   = (((z.variationSeed >> 18) % 5u) == 0u)
                              ? (((z.variationSeed & 1u) != 0u) ? 1 : -1)
                              : 0;
        z.emberSpotW    = static_cast<int8_t>(static_cast<int>((z.variationSeed >> 20) % 5u) - 2);
    }
}

void MatchstickScene::createFreshMatch(bool startIgnition, bool preserveSmoke) {
    ++matchId_;
    matchSeed_          = nextRand();
    stateElapsedMs_     = 0u;
    burnProgress_       = 0.0f;
    headCharLevel_      = 0.0f;
    headSwellPx_        = 0.0f;
    headShrinkPx_       = 0.0f;
    headHotspotLevel_   = 0.0f;
    headHeatSpread_     = 0.22f;
    headHotspotU_       = randFloat(-0.36f, 0.24f);
    headHotspotV_       = randFloat(-0.38f, 0.06f);
    ignitionSparkFired_ = false;
    flameScale_         = 0.0f;
    ignitionFlash_      = 0.0f;
    emberHeat_          = 0.0f;
    glowScale_          = 0.0f;
    emberBreathPhaseQ8_ = 0;
    memset(sparks_, 0, sizeof(sparks_));
    if (!preserveSmoke) {
        memset(smoke_, 0, sizeof(smoke_));
    }
    nextEmberSparkMs_   = 1800u;
    nextSmokeSpawnMs_   = 160u;

    topX_           = 72.0f + randFloat(-3.0f, 3.0f);
    topY_           = 112.0f + randFloat(-3.0f, 3.0f);
    botX_           = 57.0f + randFloat(-3.0f, 3.0f);
    botY_           = 239.0f;
    stickHalfW_     = 5.0f;
    bendDirSign_    = ((nextRand() & 1u) != 0u) ? 1.0f : -1.0f;
    bendStrength_   = randFloat(0.55f, 1.35f);
    bendScurveBias_ = randFloat(-0.22f, 0.22f);

    initShaftZones();

    state_ = startIgnition ? MatchstickState::IGNITION : MatchstickState::UNLIT;
    ignitionSmoke_.reset();
    nextIgnSmokeMs_ = 0u;

    if (startIgnition) {
        flameEstablish_.begin(cfg_.ignitionDurationMs, 950u);
    } else {
        flameEstablish_.reset();
    }
}

void MatchstickScene::enter(SceneContext& ctx) {
    if (ctx.engine != nullptr) {
        ctx.engine->init(FLAME_SIM_W_P, FLAME_SIM_H_P, baseFlameCfg_);
        ctx.engine->palette().loadFireplace();
        ctx.engine->clear();
    }

    if (ctx.breathing != nullptr) {
        ctx.breathing->setProfile(atmosphere::BreathProfile::MATCHSTICK);
    }

    if (ctx.lighting != nullptr) {
        ctx.lighting->configure(atmosphere::LightingProfile::MATCHSTICK,
                                atmosphere::AtmosphereParams::makeMatchstick());
        ctx.lighting->setExternalScaleQ8(0u);
    }

    if (!hasInitializedMatch_) {
        createFreshMatch(/*startIgnition=*/false, /*preserveSmoke=*/false);
        hasInitializedMatch_ = true;
    }
}

void MatchstickScene::exit(SceneContext& ctx) {
    (void)ctx;
}

void MatchstickScene::onOrientationChanged(SceneContext& ctx, uint16_t width, uint16_t height) {
    (void)width;
    (void)height;
    enter(ctx);
}

void MatchstickScene::onBtnAClick(SceneContext& ctx) {
    if (reigniting_) {
        return;
    }

    if (state_ == MatchstickState::UNLIT) {
        state_              = MatchstickState::IGNITION;
        stateElapsedMs_     = 0u;
        headHotspotLevel_   = 0.0f;
        headHeatSpread_     = 0.22f;
        ignitionSparkFired_ = false;
        ignitionSmoke_.reset();
        nextIgnSmokeMs_     = 0u;
        flameEstablish_.begin(cfg_.ignitionDurationMs, 950u);
        if (ctx.engine != nullptr) {
            ctx.engine->clear();
        }
        if (ctx.sfx != nullptr) {
            ctx.sfx->play(audio::SoundEffect::MATCH_STRIKE, 1.0f);
        }
    } else if (state_ == MatchstickState::SPENT) {
        // 启动平滑退场/新火柴浮现过渡（不瞬间清屏、不闪屏、保留残余烟缕飘散）
        reigniting_        = true;
        reigniteSwapped_   = false;
        reigniteElapsedMs_ = 0u;
    }
}

void MatchstickScene::updateReigniteTransition(SceneContext& ctx, uint32_t dtMs) {
    if (!reigniting_) {
        matchVisAlpha_ = 1.0f;
        matchShiftY_   = 0.0f;
        return;
    }

    reigniteElapsedMs_ += dtMs;
    const float dur = (cfg_.reigniteTransMs > 0u) ? static_cast<float>(cfg_.reigniteTransMs) : 560.0f;
    const float p   = clampf(static_cast<float>(reigniteElapsedMs_) / dur, 0.0f, 1.0f);

    if (p < 0.45f) {
        // 阶段 1：旧残骸柔顺淡出并轻微下沉退场
        const float t = p / 0.45f;
        matchVisAlpha_ = 1.0f - t;
        matchShiftY_   = t * t * 18.0f;
    } else {
        // 切换瞬间：创建全新完整火柴，同时保留空中尚未散尽的余烟
        if (!reigniteSwapped_) {
            reigniteSwapped_ = true;
            if (ctx.engine != nullptr) {
                ctx.engine->clear();
            }
            createFreshMatch(/*startIgnition=*/false, /*preserveSmoke=*/true);
        }
        // 阶段 2：新火柴从黑暗中平稳浮现
        const float t = (p - 0.45f) / 0.55f;
        const float easeOut = 1.0f - (1.0f - t) * (1.0f - t);
        matchVisAlpha_ = easeOut;
        matchShiftY_   = (1.0f - easeOut) * 14.0f;
    }

    if (reigniteElapsedMs_ >= cfg_.reigniteTransMs) {
        reigniting_     = false;
        matchVisAlpha_  = 1.0f;
        matchShiftY_    = 0.0f;
        // 换上全新未点燃火柴后停留在 UNLIT，等待用户再次按 BtnA 点燃
        state_          = MatchstickState::UNLIT;
        stateElapsedMs_ = 0u;
    }
}

float MatchstickScene::sampleBendOffsetX(float u) const {
    // 沿木杆 [0=顶端, 1=底端] 计算不可逆热卷曲横向偏移：
    // 仅已炭化区段随燃烧前沿向上平滑弯曲，未燃区保持笔直，每根弯曲方向与幅度独立随机
    const float uc = clampf(u, 0.0f, 1.0f);
    const float frontU = clampf(burnProgress_, 0.0f, 1.0f) * 0.76f;
    if (uc >= frontU + 0.04f || frontU <= 0.01f) {
        return 0.0f;
    }

    // 采样该处炭化程度（charProgress 不可逆，熄灭后依然保持卷曲残骸）
    float zPre = 0.0f, zChar = 0.0f, zHeat = 0.0f, zEmb = 0.0f, bL = 0.0f, bR = 0.0f;
    sampleZoneState(uc, zPre, zChar, zHeat, zEmb, bL, bR);
    const float charFactor = clampf((zChar - 0.12f) / 0.75f, 0.0f, 1.0f);
    if (charFactor <= 0.001f) {
        return 0.0f;
    }

    const float span = clampf((frontU + 0.04f - uc) / 0.50f, 0.0f, 1.0f);
    const float curve = powf(span, 1.32f) * 18.0f;
    const float sWave = sinf(span * 4.2f) * bendScurveBias_ * 4.5f;
    return bendDirSign_ * bendStrength_ * charFactor * (curve + sWave);
}

void MatchstickScene::computeBurnFrontPos(float& outX, float& outY) const {
    const float u = clampf(burnProgress_, 0.0f, 1.0f) * 0.76f;
    outX = topX_ + (botX_ - topX_) * u + sampleBendOffsetX(u);
    outY = topY_ + (botY_ - topY_) * u;
}

void MatchstickScene::spawnMicroSpark(float cx, float cy, bool ignitionBurst) {
    for (size_t i = 0; i < kMaxMicroSparks; ++i) {
        if (!sparks_[i].active) {
            MicroSpark& s = sparks_[i];
            s.x         = cx + randFloat(-2.5f, 2.5f);
            s.y         = cy + randFloat(-2.0f, 1.5f);
            s.vx        = randFloat(ignitionBurst ? -20.0f : -7.5f, ignitionBurst ? 20.0f : 7.5f);
            s.vy        = randFloat(ignitionBurst ? -46.0f : -26.0f, ignitionBurst ? -16.0f : -12.0f);
            s.lifeMs    = 0u;
            s.maxLifeMs = static_cast<uint16_t>(ignitionBurst ? (240u + nextRand() % 240u) : (320u + nextRand() % 360u));
            s.bright    = static_cast<uint8_t>(ignitionBurst ? 242u : (155u + (nextRand() % 75u)));
            s.active    = true;
            return;
        }
    }
}

void MatchstickScene::updateMicroSparks(uint32_t dtMs) {
    const float dtSec = static_cast<float>(dtMs) / 1000.0f;

    // 仅在 BURNING 状态极稀疏地偶发 1 颗微火星；EXTINGUISHING 与 SPENT 停止产生新火星
    if (state_ == MatchstickState::BURNING && !reigniting_) {
        if (dtMs >= nextEmberSparkMs_) {
            float fx = 0.0f, fy = 0.0f;
            computeBurnFrontPos(fx, fy);
            spawnMicroSpark(fx, fy - 2.0f, false);
            nextEmberSparkMs_ = 2600u + (nextRand() % 4200u);
        } else {
            nextEmberSparkMs_ -= dtMs;
        }
    }

    for (size_t i = 0; i < kMaxMicroSparks; ++i) {
        MicroSpark& s = sparks_[i];
        if (!s.active) {
            continue;
        }
        s.lifeMs = static_cast<uint16_t>(s.lifeMs + dtMs);
        if (s.lifeMs >= s.maxLifeMs) {
            s.active = false;
            continue;
        }
        s.vx += gravX_ * 42.0f * dtSec;
        s.vy += gravY_ * 42.0f * dtSec;
        s.x  += s.vx * dtSec;
        s.y  += s.vy * dtSec;
    }
}

void MatchstickScene::spawnSmokeWisp(float cx, float cy) {
    for (size_t i = 0; i < kMaxSmokeWisps; ++i) {
        if (!smoke_[i].active) {
            SmokeWisp& w = smoke_[i];
            w.x         = cx + randFloat(-2.0f, 2.0f);
            w.y         = cy + randFloat(-1.5f, 1.0f);
            const float initSpd = randFloat(13.0f, 21.0f);
            w.vx        = buoyX_ * initSpd + randFloat(-3.5f, 3.5f);
            w.vy        = buoyY_ * initSpd + randFloat(-2.5f, 2.5f); // 沿真实重力反方向缓慢飘升
            w.width     = randFloat(1.4f, 2.2f);
            w.lifeMs    = 0u;
            w.maxLifeMs = static_cast<uint16_t>(1600u + (nextRand() % 1400u));
            w.baseAlpha = static_cast<uint8_t>(56u + (nextRand() % 42u)); // 低透明度克制灰烟
            w.driftSeed = static_cast<uint8_t>(nextRand() & 0xFFu);
            w.active    = true;
            return;
        }
    }
}

void MatchstickScene::updateSmokeWisps(uint32_t dtMs) {
    const float dtSec = static_cast<float>(dtMs) / 1000.0f;
    smokeTimePhaseQ8_ += static_cast<int32_t>((85u * dtMs) / 1000u);
    if (smokeTimePhaseQ8_ >= (1 << 20)) {
        smokeTimePhaseQ8_ -= (1 << 20);
    }

    // 烟雾触发时机：Extinguishing 后半段（火焰将灭）与 Spent 初期（smokeAfterburnMs 内）
    const bool allowSmokeSpawn = !reigniting_ && (
        (state_ == MatchstickState::EXTINGUISHING && stateElapsedMs_ > (cfg_.extinguishDurationMs / 3u)) ||
        (state_ == MatchstickState::SPENT && stateElapsedMs_ < cfg_.smokeAfterburnMs)
    );

    if (allowSmokeSpawn) {
        if (dtMs >= nextSmokeSpawnMs_) {
            float fx = 0.0f, fy = 0.0f;
            computeBurnFrontPos(fx, fy);
            spawnSmokeWisp(fx, fy - 3.0f);
            const uint32_t span = (cfg_.smokeSpawnMaxMs > cfg_.smokeSpawnMinMs)
                                      ? (cfg_.smokeSpawnMaxMs - cfg_.smokeSpawnMinMs) : 1u;
            // 随着 Spent 推移逐渐稀疏
            const uint32_t spentStretch = (state_ == MatchstickState::SPENT)
                                              ? (100u + (stateElapsedMs_ * 120u) / (cfg_.smokeAfterburnMs + 1u))
                                              : 100u;
            nextSmokeSpawnMs_ = ((cfg_.smokeSpawnMinMs + (nextRand() % span)) * spentStretch) / 100u;
        } else {
            nextSmokeSpawnMs_ -= dtMs;
        }
    }

    for (size_t i = 0; i < kMaxSmokeWisps; ++i) {
        SmokeWisp& w = smoke_[i];
        if (!w.active) {
            continue;
        }
        w.lifeMs = static_cast<uint16_t>(w.lifeMs + dtMs);
        if (w.lifeMs >= w.maxLifeMs) {
            w.active = false;
            continue;
        }

        // 连续柔和扭曲漂移（沿真实重力反方向飘升，垂直方向轻柔扭曲）
        const int32_t n = flame::VelocityField::sampleSmoothNoise2D(
            static_cast<int32_t>(w.y * 5.0f) + smokeTimePhaseQ8_,
            static_cast<int32_t>(w.driftSeed) << 4,
            857u + w.driftSeed
        );
        const float curl = (static_cast<float>(n) / 256.0f) * 11.5f;
        const float targetVx = buoyX_ * 17.0f - buoyY_ * curl;
        const float targetVy = buoyY_ * 17.0f + buoyX_ * curl * 0.45f;
        w.vx += (targetVx - w.vx) * (2.4f * dtSec);
        w.vy += (targetVy - w.vy) * (2.0f * dtSec);

        // 缓慢扩散变宽
        w.x  += w.vx * dtSec;
        w.y  += w.vy * dtSec;
        w.width = clampf(w.width + 1.55f * dtSec, 1.4f, 6.2f);

        if (w.y < -10.0f || w.y > 250.0f || w.x < -10.0f || w.x > 145.0f) {
            w.active = false;
        }
    }
}

void MatchstickScene::updateStateMachine(uint32_t dtMs) {
    if (reigniting_) {
        return;
    }

    stateElapsedMs_ += dtMs;
    const float dtSec = static_cast<float>(dtMs) / 1000.0f;

    switch (state_) {
        case MatchstickState::UNLIT: {
            flameScale_       = 0.0f;
            ignitionFlash_    = 0.0f;
            emberHeat_        = 0.0f;
            glowScale_        = 0.0f;
            headSwellPx_      = 0.0f;
            headShrinkPx_     = 0.0f;
            headHotspotLevel_ = 0.0f;
            headHeatSpread_   = 0.22f;
            break;
        }

        case MatchstickState::IGNITION: {
            // Polish A：将 Ignition 拆为 4 个连续子阶段（不新增顶层状态机）
            // 6.1 Initial Friction  (0.00..0.20, ~0..190ms)：局部摩擦点亮起 + 2~3 颗克制微火星，药头主体仍暗红，无火焰
            // 6.2 Local Heating     (0.20..0.48, ~190..455ms)：局部高温向药头扩散，边缘泛微橙红，34% 处萌芽极小火苗
            // 6.3 Flame Establish   (0.48..0.88, ~455..835ms)：小火苗连续生长至稳态，局部暖光同步增强
            // 6.4 Ignition Complete (0.88..1.00, ~835..950ms)：平滑衔接进入 Burning，保留药头局部高温区
            const float dur = (cfg_.ignitionDurationMs > 0u) ? static_cast<float>(cfg_.ignitionDurationMs) : 950.0f;
            const float t   = clampf(static_cast<float>(stateElapsedMs_) / dur, 0.0f, 1.0f);

            // 6.1 摩擦初期（约 40ms）触发 2~3 颗短促微火星 + 喷薄起烟
            if (!ignitionSparkFired_ && stateElapsedMs_ >= 40u) {
                ignitionSparkFired_ = true;
                const uint8_t burstN = static_cast<uint8_t>(2u + (nextRand() % 2u));
                for (uint8_t i = 0u; i < burstN; ++i) {
                    spawnMicroSpark(topX_ + headHotspotU_ * 5.0f, topY_ - 5.0f + headHotspotV_ * 5.0f, true);
                }
                // 刚划着瞬间的喷薄白烟团
                for (uint8_t i = 0u; i < 3u; ++i) {
                    ignitionSmoke_.emit(topX_ + randFloat(-2.5f, 2.5f), topY_ - 5.0f,
                                        atmosphere::IgnitionSmokePreset::MATCHSTICK, buoyX_, buoyY_, 1.15f);
                }
            }

            if (t < 0.16f) {
                // 6.1 Initial Friction (0..150ms)：局部摩擦点迅速亮起 + 微火星，尚未爆燃
                const float st = t / 0.16f;
                const float sm = st * st * (3.0f - 2.0f * st);
                headHotspotLevel_ = sm * 0.68f;
                headHeatSpread_   = 0.22f + sm * 0.18f;
                ignitionFlash_    = sm * 0.28f;
                headSwellPx_      = sm * 0.35f;
                flameScale_       = 0.0f;
                emberHeat_        = sm * 0.28f;
                glowScale_        = sm * 0.20f;
            } else if (t < 0.48f) {
                // 6.2 Local Heating & Surge (150..455ms)：药头硫磷骤然喷薄，火焰急剧冲高爆发
                const float st = (t - 0.16f) / 0.32f;
                const float sm = st * st * (3.0f - 2.0f * st);
                headHotspotLevel_ = 0.68f + sm * 0.32f;
                headHeatSpread_   = 0.40f + sm * 0.62f;
                ignitionFlash_    = 0.28f + sm * 0.72f;
                headSwellPx_      = 0.35f + sm * 1.10f;
                // 约 20% 处火苗瞬间起势并迅速喷薄冲高至 1.38x（真实火柴“呼”一下喷薄感）
                const float surge = clampf((t - 0.18f) / 0.30f, 0.0f, 1.0f);
                const float surgeEase = 1.0f - (1.0f - surge) * (1.0f - surge);
                flameScale_       = surgeEase * 1.38f;
                headCharLevel_    = clampf(headCharLevel_ + dtSec * 0.28f, headCharLevel_, 0.22f);
                emberHeat_        = 0.28f + sm * 0.66f;
                glowScale_        = 0.20f + surgeEase * 0.98f;
            } else if (t < 0.88f) {
                // 6.3 Flame Establishment (455..835ms)：药头持续剧烈喷燃，饱满大焰与闪光柔和衔接
                const float st = (t - 0.48f) / 0.40f;
                const float sm = st * st * (3.0f - 2.0f * st);
                headHotspotLevel_ = 1.0f - sm * 0.10f;
                headHeatSpread_   = 1.02f + sm * 0.28f;
                ignitionFlash_    = 1.0f * (1.0f - sm * 0.78f);
                headSwellPx_      = 1.45f * (1.0f - sm * 0.65f);
                flameScale_       = 1.38f - sm * 0.14f;
                headCharLevel_    = clampf(headCharLevel_ + dtSec * 0.44f, headCharLevel_, 0.44f);
                emberHeat_        = 0.94f;
                glowScale_        = 1.18f - sm * 0.12f;
            } else {
                // 6.4 Ignition Completion (835..950ms)：平滑接入 Burning（药头未烧完仍保持旺盛燃烧）
                const float st = (t - 0.88f) / 0.12f;
                const float sm = st * st * (3.0f - 2.0f * st);
                headHotspotLevel_ = 0.90f - sm * 0.16f;
                headHeatSpread_   = 1.30f;
                ignitionFlash_    = 0.22f * (1.0f - sm);
                headSwellPx_      = 0.50f * (1.0f - sm);
                flameScale_       = 1.24f - sm * 0.04f;
                headCharLevel_    = clampf(headCharLevel_ + dtSec * 0.30f, headCharLevel_, 0.48f);
                emberHeat_        = 0.94f;
                glowScale_        = 1.06f - sm * 0.04f;
            }

            if (stateElapsedMs_ >= cfg_.ignitionDurationMs) {
                state_          = MatchstickState::BURNING;
                stateElapsedMs_ = 0u;
                ignitionFlash_  = 0.0f;
                headSwellPx_    = 0.0f;
            }
            break;
        }

        case MatchstickState::BURNING: {
            const float burnDurSec = (cfg_.burnDurationMs > 0u) ? (static_cast<float>(cfg_.burnDurationMs) / 1000.0f) : 20.0f;
            // 倒持/斜持火柴时火焰沿未燃木杆舔舐，燃烧明显加快且火焰更旺（与现实一致）
            burnProgress_  = clampf(burnProgress_ + (dtSec * burnGravityMul_) / burnDurSec, 0.0f, 1.0f);
            headCharLevel_ = clampf(headCharLevel_ + dtSec * 0.14f * burnGravityMul_, headCharLevel_, 1.0f);
            // 火柴头随燃烧逐渐缩形失去原始光滑椭圆轮廓
            headShrinkPx_  = clampf(headCharLevel_ * 1.65f, headShrinkPx_, 1.65f);

            // 药头还没烧完时（headCharLevel_ < 0.88）持续剧烈放热，随后平滑回落到安静木杆稳态燃烧
            const float headFuelLeft = clampf(1.0f - (headCharLevel_ - 0.44f) / 0.44f, 0.0f, 1.0f);
            const float tailFactor   = (burnProgress_ > 0.82f) ? (1.0f - (burnProgress_ - 0.82f) * 1.1f) : 1.0f;
            const float invBoost     = 1.0f + clampf(-gravY_, 0.0f, 1.0f) * 0.24f;
            flameScale_    = clampf((0.95f + headFuelLeft * 0.28f) * tailFactor * invBoost, 0.65f, 1.38f);
            ignitionFlash_ = 0.0f;
            emberHeat_     = 0.92f;
            glowScale_     = clampf((0.90f + headFuelLeft * 0.22f) * tailFactor * invBoost, 0.62f, 1.28f);

            if (burnProgress_ >= 1.0f) {
                state_          = MatchstickState::EXTINGUISHING;
                stateElapsedMs_ = 0u;
            }
            break;
        }

        case MatchstickState::EXTINGUISHING: {
            const float dur = (cfg_.extinguishDurationMs > 0u) ? static_cast<float>(cfg_.extinguishDurationMs) : 1.0f;
            const float t   = clampf(static_cast<float>(stateElapsedMs_) / dur, 0.0f, 1.0f);
            const float rem = 1.0f - t;

            flameScale_    = rem * rem * 0.72f;
            ignitionFlash_ = 0.0f;
            emberHeat_     = 0.82f - t * 0.24f;
            glowScale_     = 0.15f + rem * rem * 0.54f;

            if (stateElapsedMs_ >= cfg_.extinguishDurationMs) {
                state_          = MatchstickState::SPENT;
                stateElapsedMs_ = 0u;
                flameScale_     = 0.0f;
            }
            break;
        }

        case MatchstickState::SPENT: {
            const float dur = (cfg_.spentCoolDurationMs > 0u) ? static_cast<float>(cfg_.spentCoolDurationMs) : 1.0f;
            const float t   = clampf(static_cast<float>(stateElapsedMs_) / dur, 0.0f, 1.0f);
            const float rem = 1.0f - t;

            flameScale_    = 0.0f;
            ignitionFlash_ = 0.0f;
            emberHeat_     = rem * rem * 0.58f;
            glowScale_     = rem * rem * 0.12f;
            break;
        }
    }
}

void MatchstickScene::updateShaftZones(uint32_t dtMs) {
    if (state_ == MatchstickState::UNLIT || reigniting_) {
        return;
    }

    const float dtSec = static_cast<float>(dtMs) / 1000.0f;

    emberBreathPhaseQ8_ += static_cast<int32_t>((42u * dtMs) / 1000u);
    if (emberBreathPhaseQ8_ >= (1 << 20)) {
        emberBreathPhaseQ8_ -= (1 << 20);
    }

    const float frontU = clampf(burnProgress_, 0.0f, 1.0f) * 0.76f;
    const bool  activelyBurning = (state_ == MatchstickState::IGNITION || state_ == MatchstickState::BURNING);

    // Phase 2：先快照各段当前热量，用于相邻区段间的平滑热传导（无机械直线边界）
    float prevHeat[kShaftZones];
    for (size_t i = 0; i < kShaftZones; ++i) {
        prevHeat[i] = zones_[i].heatLevel;
    }

    for (size_t i = 0; i < kShaftZones; ++i) {
        MatchZone& z = zones_[i];
        const float zu   = (static_cast<float>(i) + 0.5f) / static_cast<float>(kShaftZones);
        const float dist = zu - frontU;

        float targetHeat = 0.0f;
        if (activelyBurning) {
            // 1) 火柴头连接处（顶部 3 段）直接承接药头高温传导，率先升温烘烤
            if (i < 3u) {
                const float headCoupling = (1.0f - static_cast<float>(i) * 0.30f) *
                                           clampf(headHotspotLevel_ * 0.75f + (1.0f - burnProgress_ * 2.5f) * 0.45f, 0.0f, 1.0f);
                if (headCoupling > targetHeat) {
                    targetHeat = headCoupling;
                }
            }
            // 2) 燃烧前沿热影响区（向下形成更宽柔和的预热烘烤带）
            if (dist >= -0.10f && dist <= 0.18f) {
                const float norm = (dist >= 0.0f) ? (dist / 0.18f) : (-dist / 0.10f);
                const float frontHeat = clampf((1.0f - norm * norm) * clampf(flameScale_, 0.0f, 1.18f), 0.0f, 1.0f);
                if (frontHeat > targetHeat) {
                    targetHeat = frontHeat;
                }
            } else if (dist < -0.10f && dist > -0.28f) {
                const float wakeHeat = clampf((1.0f - (-dist - 0.10f) / 0.18f) * 0.38f * clampf(flameScale_, 0.0f, 1.1f), 0.0f, 0.48f);
                if (wakeHeat > targetHeat) {
                    targetHeat = wakeHeat;
                }
            }
        }
        // 3) 相邻区段热传导混合（木杆热量沿杆身连续向下渗透）
        const float hUp   = (i > 0u) ? prevHeat[i - 1u] : prevHeat[0];
        const float hDown = (i + 1u < kShaftZones) ? prevHeat[i + 1u] : prevHeat[kShaftZones - 1u];
        const float conductHeat = (hUp * 0.62f + hDown * 0.38f) * 0.86f;
        if (conductHeat > targetHeat) {
            targetHeat = targetHeat * 0.55f + conductHeat * 0.45f;
        }

        const float heatTau = (targetHeat > z.heatLevel) ? 0.38f : 1.40f;
        z.heatLevel += (targetHeat - z.heatLevel) * (dtSec / (heatTau + dtSec));

        // 烘烤预热不可逆推进（木材先变深棕再炭化，绝不突然出现黑分界线）
        if (activelyBurning && dist >= -0.02f && dist <= 0.20f && z.heatLevel > 0.10f) {
            const float zonePreMul = 0.86f + static_cast<float>((z.variationSeed >> 5) & 0x1Fu) * 0.009f;
            z.preheatLevel = clampf(z.preheatLevel + z.heatLevel * cfg_.preheatRate * zonePreMul * dtSec, z.preheatLevel, 1.0f);
        }

        // 不可逆炭化前沿推进（各段按 variationSeed 具有轻微速度差异，形成自然突出与凹陷）
        if (activelyBurning && dist <= 0.045f) {
            const float zoneSpeed = 0.80f + static_cast<float>(z.variationSeed & 0x1Fu) * 0.013f;
            const float proximity = (dist <= 0.0f) ? 1.15f : (1.0f - dist / 0.05f);
            const float charAdd = clampf(z.heatLevel * 0.85f + 0.22f, 0.18f, 1.15f) *
                                  proximity * zoneSpeed * cfg_.charRate * dtSec;
            if (charAdd > 0.0f) {
                const float nextChar = clampf(z.charProgress + charAdd, 0.0f, 1.0f);
                if (nextChar > z.charProgress) {
                    z.charProgress = nextChar;
                }
            }
            if (z.charProgress > z.preheatLevel) {
                z.preheatLevel = z.charProgress;
            }
        } else if (state_ == MatchstickState::EXTINGUISHING && z.heatLevel > 0.35f && dist <= 0.02f) {
            const float nextChar = clampf(z.charProgress + z.heatLevel * cfg_.charRate * 0.25f * dtSec, 0.0f, 1.0f);
            if (nextChar > z.charProgress) {
                z.charProgress = nextChar;
            }
        }

        if (z.hasCrack && z.charProgress > 0.28f) {
            const float targetCrack = clampf((z.charProgress - 0.25f) / 0.72f, 0.0f, 1.0f);
            if (targetCrack > z.crackLevel) {
                const float nextCrack = z.crackLevel + (targetCrack - z.crackLevel) * clampf(cfg_.crackGrowRate * dtSec * 3.0f, 0.0f, 1.0f);
                if (nextCrack > z.crackLevel) {
                    z.crackLevel = clampf(nextCrack, 0.0f, 1.0f);
                }
            }
        }

        if (activelyBurning && z.charProgress >= 0.32f && dist >= -0.14f && dist <= 0.03f) {
            const float activeTarget = clampf((0.45f + z.heatLevel * 0.60f) * cfg_.emberGlowStrength, 0.0f, 1.0f);
            if (activeTarget > z.emberLevel) {
                z.emberLevel += (activeTarget - z.emberLevel) * (dtSec / (0.28f + dtSec));
            } else {
                z.emberLevel -= cfg_.emberCoolRate * 0.5f * z.emberCoolMul * dtSec;
            }
        } else if (z.emberLevel > 0.0f) {
            const float coolBoost = (state_ == MatchstickState::SPENT) ? 1.15f : 1.0f;
            z.emberLevel -= cfg_.emberCoolRate * coolBoost * z.emberCoolMul * dtSec;
            if (z.emberLevel < 0.0f) {
                z.emberLevel = 0.0f;
            }
        }
    }
}

void MatchstickScene::updateFlameSimulation(SceneContext& ctx, uint32_t dtMs, float soundAct) {
    if (ctx.engine == nullptr) {
        return;
    }

    atmosphere::FireBreathParams bp{};
    if (ctx.breathing != nullptr) {
        ctx.breathing->update(dtMs, interaction::FireMode::GENTLE, soundAct);
        bp = ctx.breathing->params();
    } else {
        bp.flameEnergy      = 1.0f;
        bp.brightnessFactor = 1.0f;
        bp.heightFactor     = 1.0f;
        bp.heatFactor       = 1.0f;
        bp.glowFactor       = 1.0f;
        bp.tipSwayNorm      = 0.0f;
    }

    // 非周期火焰拉长、收缩与轻微分叉动态（杜绝机械同步正弦）
    flameDynPhaseQ8_ += static_cast<int32_t>((135u * dtMs) / 1000u);
    if (flameDynPhaseQ8_ >= (1 << 20)) {
        flameDynPhaseQ8_ -= (1 << 20);
    }
    const float stretchNoise = static_cast<float>(
        flame::VelocityField::sampleSmoothNoise2D(flameDynPhaseQ8_, 83, 1087u)
    ) / 256.0f; // [-1..+1]

    float frontX = 0.0f, frontY = 0.0f;
    computeBurnFrontPos(frontX, frontY);

    flame::FlameConfig engCfg = baseFlameCfg_;
    // 火焰浮力严格指向现实世界正上方 (-gravX, -gravY)
    engCfg.velocity.buoyancyDirXQ8 = static_cast<int16_t>(buoyX_ * 256.0f);
    engCfg.velocity.buoyancyDirYQ8 = static_cast<int16_t>(buoyY_ * 256.0f);

    const atmosphere::FlameEstablishParams& ep = flameEstablish_.params();
    const bool estActive = flameEstablish_.isEstablishing();
    // 药头剧烈喷薄期（Ignition 喷薄段 & Burning 药头未烧完前段）释放更旺的火焰高度、宽度与湍流，不被温和建立曲线压扁
    const float headBurst = (state_ == MatchstickState::IGNITION)
                                ? clampf(flameScale_ / 1.10f, 0.0f, 1.28f)
                                : ((state_ == MatchstickState::BURNING)
                                       ? clampf(1.0f - (headCharLevel_ - 0.44f) / 0.44f, 0.0f, 1.0f)
                                       : 0.0f);
    const float estH     = estActive ? clampf(ep.flameHeight    + headBurst * 0.62f, 0.20f, 1.32f) : (1.0f + headBurst * 0.22f);
    const float estW     = estActive ? clampf(ep.flameWidth     + headBurst * 0.52f, 0.25f, 1.30f) : (1.0f + headBurst * 0.18f);
    const float estInt   = estActive ? clampf(ep.flameIntensity + headBurst * 0.55f, 0.25f, 1.28f) : (1.0f + headBurst * 0.15f);
    const float estTurb  = (estActive ? ep.turbulence : 1.0f) + headBurst * 0.38f;
    const float estLum   = estActive ? clampf(ep.luminosity     + headBurst * 0.18f, 0.80f, 1.22f) : (1.0f + headBurst * 0.10f);

    // 随木杆自然倾斜带有一点轻微偏斜 + 尖端更灵活的摆动 + 设备倾斜瞬态切向气流
    const float naturalLean = (topX_ - botX_) * 0.8f;
    engCfg.velocity.windX        = static_cast<int16_t>(naturalLean + bp.tipSwayNorm * (52.0f * estTurb) + tiltWindX_);
    engCfg.velocity.lowFreqAmpX  = static_cast<int16_t>(static_cast<float>(baseFlameCfg_.velocity.lowFreqAmpX) * estTurb);
    engCfg.velocity.highFreqAmpX = static_cast<int16_t>(static_cast<float>(baseFlameCfg_.velocity.highFreqAmpX) * estTurb);

    // 火焰偶尔自然拉长或局部收缩（药头喷薄期明显冲高，拒绝温吞线性放大）
    const float stretchMul = 1.0f + stretchNoise * (0.16f + (estActive ? ep.flameTipVariation * 0.4f : 0.0f) + headBurst * 0.12f);
    const float hScale = clampf(bp.heightFactor * stretchMul * (0.64f + flameScale_ * 0.42f) * estH, 0.28f, 1.56f);
    engCfg.velocity.upwardSpeed = static_cast<int16_t>(static_cast<float>(baseFlameCfg_.velocity.upwardSpeed) * hScale);

    // 拉长瞬间适度提高冷却分裂调制，允许尖端短暂轻微分叉后融合
    if (stretchNoise > 0.35f) {
        engCfg.field.edgeCoolModAmp = static_cast<uint16_t>(baseFlameCfg_.field.edgeCoolModAmp + 140u);
    }

    if (state_ == MatchstickState::EXTINGUISHING || state_ == MatchstickState::SPENT) {
        engCfg.field.coolingLinear = static_cast<uint16_t>(baseFlameCfg_.field.coolingLinear + 340u);
    }
    ctx.engine->setConfig(engCfg);

    if (flameScale_ > 0.06f && !reigniting_) {
        const float gridX = frontX / 3.0f;
        const float gridY = (frontY - 4.0f) / 3.0f;

        flame::HeatSource src{};
        src.centerX   = static_cast<int16_t>(gridX * static_cast<float>(flame::FP_ONE));
        src.centerY   = static_cast<int16_t>(gridY * static_cast<float>(flame::FP_ONE));
        src.radiusX   = static_cast<int16_t>(cfg_.flameRadiusXCells * (0.58f + flameScale_ * 0.42f) * estW * (1.0f - stretchNoise * 0.08f) * static_cast<float>(flame::FP_ONE));
        src.radiusY   = static_cast<int16_t>(cfg_.flameRadiusYCells * (0.52f + flameScale_ * 0.48f) * estH * static_cast<float>(flame::FP_ONE));
        uint32_t inten = static_cast<uint32_t>(
            static_cast<float>(cfg_.flamePeakIntensity) * flameScale_ * estInt * estLum * bp.heatFactor * bp.brightnessFactor
        );
        src.intensity = static_cast<uint16_t>((inten > flame::TEMP_MAX) ? flame::TEMP_MAX : inten);
        src.flicker   = 92u;
        src.noiseSeed = 401u + (matchId_ * 29u);

        ctx.engine->injectHeat(src);
    }

    if (state_ != MatchstickState::UNLIT) {
        ctx.engine->step(dtMs);
    }

    if (ctx.lighting != nullptr) {
        // 光晕中心沿火焰真实浮力方向偏移（正立在火柴头上方，斜持向两侧跟随，倒持沿木杆向下跟随）
        ctx.lighting->setBuoyancyTilt(buoyX_, buoyY_);
        ctx.lighting->setDynamicOffsetPx((frontX + buoyX_ * 20.0f) - 70.0f,
                                         (frontY + buoyY_ * 20.0f) - 102.0f);
        const float activeGlow = reigniting_ ? (glowScale_ * matchVisAlpha_) : glowScale_;
        const uint16_t extQ8 = static_cast<uint16_t>(clampf(activeGlow, 0.0f, 1.30f) * 256.0f);
        ctx.lighting->setExternalScaleQ8(extQ8);

        const uint8_t flameQ8 = static_cast<uint8_t>(clampf((flameScale_ + ignitionFlash_ * 0.6f) * 225.0f, 0.0f, 255.0f));
        const uint8_t emberQ8 = static_cast<uint8_t>(clampf(emberHeat_ * cfg_.emberGlowStrength * 180.0f, 0.0f, 255.0f));
        ctx.lighting->update(dtMs, bp, flameQ8, flameQ8, flameQ8, emberQ8);
    }
}

void MatchstickScene::extinguishByShake(SceneContext& ctx) {
    if (reigniting_) {
        return;
    }
    if (state_ != MatchstickState::IGNITION && state_ != MatchstickState::BURNING) {
        return;
    }

    // 随时甩动干脆熄灭：切入熄灭后段，在 ~450ms 内迅速收熄并释放轻烟
    state_ = MatchstickState::EXTINGUISHING;
    stateElapsedMs_ = (cfg_.extinguishDurationMs > 450u) ? (cfg_.extinguishDurationMs - 450u) : 0u;
    flameScale_ = clampf(flameScale_ * 0.42f, 0.05f, 0.45f);
    ignitionFlash_ = 0.0f;

    float fx = topX_, fy = topY_;
    computeBurnFrontPos(fx, fy);
    for (int i = 0; i < 3; ++i) {
        spawnSmokeWisp(fx + randFloat(-2.5f, 2.5f), fy - 3.0f);
    }
    nextSmokeSpawnMs_ = 90u;

    if (ctx.sfx != nullptr) {
        ctx.sfx->play(audio::SoundEffect::MATCH_WHOOSH_OUT, 1.0f);
    }
}

void MatchstickScene::update(SceneContext& ctx, uint32_t dtMs) {
    if (dtMs > 100u) {
        dtMs = 100u;
    }
    const float dtSec = static_cast<float>(dtMs) / 1000.0f;

    // 同步 IMU 屏幕重力向量并计算真实世界浮力方向与燃烧加速倍率
    if (ctx.imuReady) {
        gravX_ = ctx.gravityX;
        gravY_ = ctx.gravityY;
        gravZ_ = ctx.gravityZ;
    } else {
        gravX_ = 0.0f;
        gravY_ = 1.0f;
        gravZ_ = 0.0f;
    }
    const float gPlanar = sqrtf(gravX_ * gravX_ + gravY_ * gravY_);
    if (gPlanar > 0.22f) {
        buoyX_ = -gravX_ / gPlanar;
        buoyY_ = -gravY_ / gPlanar;
    } else {
        // 平放桌面时保持柔和向上浮力
        buoyX_ = 0.0f;
        buoyY_ = -0.76f;
    }
    const float dBuoyX = clampf((buoyX_ - prevBuoyX_) / (dtSec > 0.005f ? dtSec : 0.033f), -5.0f, 5.0f);
    prevBuoyX_ = buoyX_;
    tiltWindX_ = clampf(dBuoyX * 15.0f, -78.0f, 78.0f);

    // 检测甩动设备动作：点燃或燃烧中随时甩灭
    if (ctx.shakeTriggered) {
        extinguishByShake(ctx);
    }

    // 倒置划火柴交互（仅靠 IMU）：未点燃状态下将火柴倒置一定角度并滑动，按滑动速度随机迸发火花或点燃
    if (strikeCooldownMs_ > dtMs) {
        strikeCooldownMs_ -= dtMs;
    } else {
        strikeCooldownMs_ = 0u;
    }
    if (state_ == MatchstickState::UNLIT && !reigniting_ && ctx.imuReady &&
        gravY_ < -0.35f && ctx.linearAccelG > 0.38f && strikeCooldownMs_ == 0u) {
        const float speedNorm = clampf((ctx.linearAccelG - 0.38f) / 0.85f, 0.0f, 1.0f);
        const uint8_t sparkCount = static_cast<uint8_t>(1u + (nextRand() % 2u) + (speedNorm > 0.45f ? 1u : 0u));
        for (uint8_t i = 0u; i < sparkCount; ++i) {
            spawnMicroSpark(topX_ + randFloat(-1.5f, 1.5f), topY_ + randFloat(-1.5f, 1.5f), true);
        }

        // 滑动越快，擦燃概率越高：低速仅出火花，中高速随机点燃
        const float igniteProb = (speedNorm < 0.25f) ? 0.0f : (0.15f + speedNorm * 0.80f);
        if (randFloat(0.0f, 1.0f) < igniteProb) {
            onBtnAClick(ctx);
        } else if (ctx.sfx != nullptr && speedNorm > 0.15f) {
            ctx.sfx->play(audio::SoundEffect::MATCH_STRIKE, 0.25f + speedNorm * 0.28f);
        }
        strikeCooldownMs_ = 220u + static_cast<uint32_t>((1.0f - speedNorm) * 140.0f);
    }

    // 真实火柴燃烧规律：正立(gravY≈+1) 1.0x，横握(gravY≈0) ~1.45x，倒持(gravY≈-1) ~3.60x（火焰顺木杆上窜明显加快）
    if (gravY_ >= 0.70f) {
        burnGravityMul_ = 1.0f;
    } else if (gravY_ >= 0.0f) {
        burnGravityMul_ = 1.0f + (0.70f - gravY_) * 0.64f;
    } else {
        burnGravityMul_ = 1.45f + clampf(-gravY_, 0.0f, 1.0f) * 2.15f;
    }

    const float soundAct = (ctx.sound != nullptr) ? ctx.sound->activity() : 0.0f;

    // 麦克风交互深化：持续吹气直接吹灭火柴（轻吹仅摇曳）
    if ((state_ == MatchstickState::BURNING || state_ == MatchstickState::IGNITION) && soundAct > 0.38f) {
        blowOutAccumMs_ += dtMs;
        if (blowOutAccumMs_ >= 180u) {
            blowOutAccumMs_ = 0u;
            extinguishByShake(ctx);
        }
    } else {
        blowOutAccumMs_ = 0u;
    }

    // 火柴燃烧轻柔白噪音（代码保持打开）
    if (ctx.sfx != nullptr &&
        (state_ == MatchstickState::BURNING || state_ == MatchstickState::IGNITION)) {
        const float ambVol = (state_ == MatchstickState::IGNITION) ? 0.22f : 0.16f;
        ctx.sfx->play(audio::SoundEffect::FIRE_AMBIENT, ambVol);
    }

    updateReigniteTransition(ctx, dtMs);
    updateStateMachine(dtMs);
    flameEstablish_.update(dtMs);
    updateShaftZones(dtMs);
    updateFlameSimulation(ctx, dtMs, soundAct);
    updateMicroSparks(dtMs);
    updateSmokeWisps(dtMs);

    // Polish A1：刚点燃喷薄淡白烟 + 药头未烧完期间的持续白烟（药头烧完后自然停止产生，不与熄灭烟混淆）
    const bool headStillSmoking = (state_ == MatchstickState::IGNITION) ||
                                  (state_ == MatchstickState::BURNING && headCharLevel_ < 0.74f);
    if (!reigniting_ && headStillSmoking) {
        if (dtMs >= nextIgnSmokeMs_) {
            const float smokeInt = (state_ == MatchstickState::IGNITION)
                                       ? 1.18f
                                       : clampf((0.74f - headCharLevel_) / 0.32f, 0.20f, 0.95f);
            ignitionSmoke_.emit(topX_, topY_ - 5.0f, atmosphere::IgnitionSmokePreset::MATCHSTICK,
                                buoyX_, buoyY_, smokeInt);
            if (state_ == MatchstickState::IGNITION && flameScale_ > 0.55f) {
                ignitionSmoke_.emit(topX_ + randFloat(-2.5f, 2.5f), topY_ - 6.0f,
                                    atmosphere::IgnitionSmokePreset::MATCHSTICK, buoyX_, buoyY_, 1.0f);
            }
            nextIgnSmokeMs_ = (state_ == MatchstickState::IGNITION)
                                  ? (52u + (nextRand() % 38u))
                                  : (95u + (nextRand() % 75u));
        } else {
            nextIgnSmokeMs_ -= dtMs;
        }
    }
    ignitionSmoke_.update(dtMs, buoyX_, buoyY_, soundAct * 0.4f);
}

void MatchstickScene::sampleZoneState(float u,
                                      float& outPreheat,
                                      float& outChar,
                                      float& outHeat,
                                      float& outEmber,
                                      float& outBiasL,
                                      float& outBiasR) const {
    const float pos = clampf(u, 0.0f, 1.0f) * static_cast<float>(kShaftZones - 1u);
    const size_t i0 = static_cast<size_t>(pos);
    const size_t i1 = (i0 + 1u < kShaftZones) ? (i0 + 1u) : i0;
    const float f   = pos - static_cast<float>(i0);

    const MatchZone& a = zones_[i0];
    const MatchZone& b = zones_[i1];

    outPreheat = a.preheatLevel + (b.preheatLevel - a.preheatLevel) * f;
    outChar    = a.charProgress + (b.charProgress - a.charProgress) * f;
    outHeat    = a.heatLevel    + (b.heatLevel    - a.heatLevel)    * f;
    outEmber   = a.emberLevel   + (b.emberLevel   - a.emberLevel)   * f;
    outBiasL   = a.sideBiasL    + (b.sideBiasL    - a.sideBiasL)    * f;
    outBiasR   = a.sideBiasR    + (b.sideBiasR    - a.sideBiasR)    * f;
}

void MatchstickScene::drawMatchstickBody(M5Canvas& canvas,
                                         float surfaceLight,
                                         float visAlpha,
                                         float yShiftPx,
                                         bool byteSwap) const {
    if (visAlpha <= 0.02f) {
        return;
    }

    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t scrW = canvas.width();
    const int32_t scrH = canvas.height();
    if (frameBuf == nullptr || scrW <= 0 || scrH <= 0) {
        return;
    }

    const float dx  = botX_ - topX_;
    const float dy  = botY_ - topY_;
    const float len = sqrtf(dx * dx + dy * dy);
    if (len < 1.0f) {
        return;
    }

    // 沿木杆方向的单位切向量 (tx, ty) 与垂直法向量 (nx, ny)
    const float invLen = 1.0f / len;
    const float tx = dx * invLen;
    const float ty = dy * invLen;
    const float nx = -ty;
    const float ny =  tx;

    const float frontU = clampf(burnProgress_, 0.0f, 1.0f) * 0.76f;
    const float ambientBase = (state_ == MatchstickState::UNLIT) ? 0.34f
                              : ((state_ == MatchstickState::SPENT) ? (0.13f + emberHeat_ * 0.28f)
                                                                    : (0.26f + surfaceLight * 0.85f));

    // 屏幕空间逐行逆向投影 + 1px 亚像素抗锯齿混合：彻底消除倾斜木杆锯齿与漏点
    const float originY = topY_ + yShiftPx;
    int32_t yStart = static_cast<int32_t>(floorf(originY - 3.0f));
    int32_t yEnd   = static_cast<int32_t>(ceilf(botY_ + yShiftPx));
    if (yStart < 0) yStart = 0;
    if (yEnd >= scrH) yEnd = scrH - 1;

    for (int32_t py = yStart; py <= yEnd; ++py) {
        const float relY = static_cast<float>(py) - originY;
        const float uApprox = clampf(relY / (dy + 0.001f), 0.0f, 1.0f);
        const float bendX = sampleBendOffsetX(uApprox);
        const float rowCenterX = topX_ + dx * uApprox + bendX;

        int32_t xStart = static_cast<int32_t>(floorf(rowCenterX - stickHalfW_ - 3.0f));
        int32_t xEnd   = static_cast<int32_t>(ceilf(rowCenterX + stickHalfW_ + 3.0f));
        if (xStart < 0) xStart = 0;
        if (xEnd >= scrW) xEnd = scrW - 1;

        uint16_t* row = frameBuf + static_cast<uint32_t>(py) * static_cast<uint32_t>(scrW);

        for (int32_t px = xStart; px <= xEnd; ++px) {
            const float relX = static_cast<float>(px) - topX_;
            // 精确逆投影到火柴局部坐标系：sAlong（纵向像素）、fw（横向有符号距离）
            const float sAlong = relX * tx + relY * ty;
            if (sAlong < -1.0f || sAlong > len + 1.0f) {
                continue;
            }
            const float u  = clampf(sAlong * invLen, 0.0f, 1.0f);
            const float fw = (relX * nx + relY * ny) - sampleBendOffsetX(u);

            float basePreheat = 0.0f, baseChar = 0.0f, baseHeat = 0.0f, baseEmber = 0.0f;
            float biasL = 0.0f, biasR = 0.0f;
            sampleZoneState(u, basePreheat, baseChar, baseHeat, baseEmber, biasL, biasR);

            // Phase 3：炭化区边缘自然不规则微缩与局部微缺损/翘起，未燃段保持方正笔直长方体棱边
            const int32_t edgeNoise = flame::VelocityField::sampleSmoothNoise2D(
                static_cast<int32_t>(sAlong * 46.0f),
                static_cast<int32_t>(matchSeed_ & 0xFFu) * 17 + ((fw >= 0.0f) ? 97 : 13),
                677u
            );
            const float edgeVal = static_cast<float>(edgeNoise) / 256.0f; // [-1..+1]
            const float charChip = (baseChar > 0.42f && edgeVal < -0.35f)
                                       ? ((edgeVal + 0.35f) * (baseChar - 0.42f) * 1.15f)
                                       : 0.0f;
            const float charEdgeRough = edgeVal * (0.06f + baseChar * 0.48f) + charChip;
            const float halfW = clampf(stickHalfW_ - baseChar * 0.92f + charEdgeRough, 2.4f, stickHalfW_ + 0.4f);

            // 1px 亚像素覆盖率抗锯齿（平滑过渡边缘，彻底消除斜线锯齿）
            const float edgeDist = halfW - fabsf(fw);
            if (edgeDist <= -0.5f) {
                continue;
            }
            float edgeCov = clampf(edgeDist + 0.5f, 0.0f, 1.0f);
            // 顶部接火柴头端面平滑收口
            if (sAlong < 0.0f) {
                edgeCov *= clampf(sAlong + 1.0f, 0.0f, 1.0f);
            }

            // ── 有棱角的长方体双平面明暗着色（前亮面 + 清晰中棱线 + 右侧暗面） ──
            const float radial   = clampf(fw / (halfW + 0.001f), -1.0f, 1.0f); // -1(左棱) .. +1(右棱)
            const float radial01 = (radial + 1.0f) * 0.5f;
            constexpr float kRidgePos = 0.28f; // 纵向主棱线位置（略偏右，呈现立体两面透视）

            float facetShade = 0.94f;
            if (radial < kRidgePos - 0.10f) {
                // 正面受光平面：整体平整明亮，左外棱略有微暗折角
                facetShade = 0.94f + (radial + 1.0f) * 0.04f;
                if (radial < -0.82f) {
                    facetShade *= 0.84f;
                }
            } else if (radial <= kRidgePos + 0.08f) {
                // 清晰尖锐的主棱高光带（强化方木杆棱角感）
                const float ridgeDist = fabsf(radial - kRidgePos) / 0.10f;
                facetShade = 1.06f - ridgeDist * 0.10f;
            } else {
                // 右侧阴影平面：明显暗于正面，形成清晰的 90° 方体折面
                const float sideT = clampf((radial - (kRidgePos + 0.08f)) / (1.0f - (kRidgePos + 0.08f)), 0.0f, 1.0f);
                facetShade = 0.56f - sideT * 0.14f;
            }

            // 沿木杆纵向的细直木纹纤维
            const int32_t grainCol = static_cast<int32_t>(floorf(fw * 1.4f)) + 12;
            const int32_t grainRow = static_cast<int32_t>(sAlong * 0.25f);
            const uint32_t gHash   = (static_cast<uint32_t>(grainRow * 5 + grainCol * 37) ^ matchSeed_) & 0x1Fu;
            const float grain      = 0.91f + (static_cast<float>(gHash) / 31.0f) * 0.15f;

            // 确定性空间不规则炭化边界（加大横向自然起伏，彻底避免机械直线分界）
            const int32_t transverseNoise = flame::VelocityField::sampleSmoothNoise2D(
                static_cast<int32_t>((fw + 10.0f) * 58.0f),
                static_cast<int32_t>(matchSeed_ & 0xFFu) * 23 + static_cast<int32_t>(sAlong * 13.0f),
                743u
            );
            const float sideBias = biasL + (biasR - biasL) * radial01;
            const float localU   = clampf(u + sideBias + (static_cast<float>(transverseNoise) / 256.0f) * 0.036f, 0.0f, 1.0f);

            float pre = 0.0f, ch = 0.0f, ht = 0.0f, em = 0.0f, dummyL = 0.0f, dummyR = 0.0f;
            sampleZoneState(localU, pre, ch, ht, em, dummyL, dummyR);

            // Phase 4：独立计算火焰对木杆表面的局部暖光照射（与火焰自身亮度及余烬自发光分离）
            const float distFromFront = fabsf(u - frontU);
            float flameLit = (state_ == MatchstickState::UNLIT)
                                 ? 0.0f
                                 : clampf((1.0f - distFromFront * 1.50f) * surfaceLight, 0.0f, 1.15f);
            // Polish A (Section 7)：点燃期间木杆顶部随火柴头局部加热获得柔和暖色照亮
            if (state_ == MatchstickState::IGNITION && u < 0.26f) {
                const float topLocal = (1.0f - u / 0.26f);
                flameLit = clampf(flameLit + topLocal * topLocal * headHotspotLevel_ * 0.55f, 0.0f, 1.18f);
            }

            // A. 未燃烧区域：浅松木色 + 棱角双平面明暗 + 细直木纹
            const float litWood = clampf(ambientBase * 0.52f + flameLit * 0.90f, 0.12f, 1.22f) * facetShade * grain;
            float r = 192.0f * litWood;
            float g = 142.0f * litWood;
            float b =  86.0f * litWood;

            // B. 烘烤过渡区域：深棕渐暗 + 靠近炭化前沿更深 + 少量固定种子局部焦斑
            if (pre > 0.03f) {
                const float scorchWave = sinf(sAlong * 0.42f + fw * 0.95f + static_cast<float>(matchSeed_ & 63u));
                const float scorchSpot = (scorchWave > 0.45f) ? ((scorchWave - 0.45f) * 0.42f * pre) : 0.0f;
                const float darkPre    = clampf(1.0f - pre * 0.32f - scorchSpot, 0.42f, 1.0f);
                const float preLit     = clampf(ambientBase * 0.44f + flameLit * 0.85f, 0.11f, 1.14f) * facetShade * grain * darkPre;
                const float pr = 118.0f * preLit + flameLit * ht * 28.0f;
                const float pg =  62.0f * preLit + flameLit * ht * 11.0f;
                const float pb =  28.0f * preLit;
                r += (pr - r) * pre;
                g += (pg - g) * pre;
                b += (pb - b) * pre;
            }

            // C. 炭化区域：深褐与炭黑不规则炭面纹理 + 极克制微灰烬边缘，绝非纯黑填充
            if (ch > 0.04f) {
                const uint32_t cHash = (static_cast<uint32_t>(static_cast<int32_t>(sAlong) * 13 + grainCol * 19) ^ (matchSeed_ >> 3)) & 0x0Fu;
                const float charTex  = 0.72f + (static_cast<float>(cHash) / 15.0f) * 0.50f;
                const float charLit  = clampf(0.16f + flameLit * 0.34f, 0.10f, 0.56f) * facetShade * charTex;

                float cr = 22.0f * charLit + flameLit * 20.0f * facetShade;
                float cg = 14.0f * charLit + flameLit *  8.0f * facetShade;
                float cb = 12.0f * charLit + flameLit *  3.0f * facetShade;

                // 充分炭化表层极克制的灰白微烬层次（只出现在外缘与局部微斑，不破坏深炭主体）
                if (ch > 0.78f && cHash >= 13u && fabsf(radial) > 0.35f) {
                    const float ashK = ((ch - 0.78f) / 0.22f) * 0.35f * (0.45f + flameLit * 0.55f);
                    cr += ashK * 52.0f;
                    cg += ashK * 48.0f;
                    cb += ashK * 46.0f;
                }

                r += (cr - r) * ch;
                g += (cg - g) * ch;
                b += (cb - b) * ch;
            }

            // D. 红热余烬区域：炭化区内部离散斑块调制（暗红基调 + 局部橙红亮点，绝不连成霓虹红线）
            if (ch > 0.25f && em > 0.14f) {
                const float patchA = sinf(sAlong * 0.58f + fw * 1.15f + static_cast<float>(matchSeed_ & 127u));
                const float patchB = cosf(sAlong * 0.31f - fw * 0.85f + static_cast<float>((matchSeed_ >> 7) & 127u));
                const float patchMask = clampf((patchA * 0.55f + patchB * 0.45f - 0.12f) / 0.75f, 0.0f, 1.0f);
                const float heatGate  = clampf(0.35f + ht * 0.65f, 0.25f, 1.0f);
                const float localEm   = patchMask * em * heatGate * clampf((ch - 0.22f) / 0.45f, 0.0f, 1.0f);
                if (localEm > 0.05f) {
                    // 暗红基底 + 高热局部橙红亮点
                    const float hotCore = clampf((localEm - 0.45f) / 0.55f, 0.0f, 1.0f);
                    r += localEm * 138.0f + hotCore * 75.0f;
                    g += localEm * localEm * 36.0f + hotCore * 52.0f;
                    b += hotCore * 8.0f;
                }
            }

            const uint8_t outR = static_cast<uint8_t>(clampf(r, 3.0f, 255.0f));
            const uint8_t outG = static_cast<uint8_t>(clampf(g, 2.0f, 240.0f));
            const uint8_t outB = static_cast<uint8_t>(clampf(b, 2.0f, 180.0f));
            const uint8_t finalAlpha = static_cast<uint8_t>(clampf(edgeCov * visAlpha, 0.0f, 1.0f) * 255.0f);

            if (finalAlpha >= 252u) {
                uint16_t c = flame::FlamePalette::rgb565(outR, outG, outB);
                row[px] = byteSwap ? flame::FlamePalette::swap16(c) : c;
            } else if (finalAlpha > 3u) {
                row[px] = alphaBlend565(row[px], outR, outG, outB, finalAlpha, byteSwap);
            }
        }
    }

    drawZoneCracksAndEmbers(canvas, dx, dy, tx, ty, nx, ny, visAlpha, yShiftPx, byteSwap);
    drawMatchHead(canvas, dx, dy, len, surfaceLight, visAlpha, yShiftPx, byteSwap);
}

void MatchstickScene::drawZoneCracksAndEmbers(M5Canvas& canvas,
                                              float dx, float dy,
                                              float tx, float ty,
                                              float nx, float ny,
                                              float visAlpha,
                                              float yShiftPx,
                                              bool byteSwap) const {
    if (state_ == MatchstickState::UNLIT || visAlpha <= 0.05f) {
        return;
    }

    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t w = canvas.width();
    const int32_t h = canvas.height();
    if (frameBuf == nullptr || w <= 0 || h <= 0) {
        return;
    }

    for (size_t i = 0; i < kShaftZones; ++i) {
        const MatchZone& z = zones_[i];
        if (z.charProgress < 0.25f) {
            continue;
        }

        const float u  = (static_cast<float>(i) + 0.5f) / static_cast<float>(kShaftZones);
        const float cx = topX_ + dx * u;
        const float cy = topY_ + dy * u + yShiftPx;

        const int32_t wave = flame::VelocityField::fastSinQ8((emberBreathPhaseQ8_ >> 3) + static_cast<int32_t>(i * 29u));
        const float breath = 0.90f + (static_cast<float>(wave) / 256.0f) * 0.12f;
        const float em = clampf(z.emberLevel * breath, 0.0f, 1.0f);

        // Phase 3：沿木杆方向 (tx, ty) 为主的纵向细裂纹 + 稀疏短分支（柔边混合，随 crackLevel 渐显不消失）
        if (z.hasCrack && z.crackLevel > 0.12f) {
            const float cLen = static_cast<float>(z.crackAlongLen) * clampf(0.45f + z.crackLevel * 0.55f, 0.45f, 1.0f);
            const int32_t steps = static_cast<int32_t>(ceilf(cLen));
            const float startX = cx + nx * static_cast<float>(z.crackStartW);
            const float startY = cy + ny * static_cast<float>(z.crackStartW);

            float cr = 10.0f, cg = 8.0f, cb = 8.0f;
            float alpha = clampf(z.crackLevel * 0.85f * visAlpha, 0.0f, 0.88f);
            if (em > 0.48f && ((z.variationSeed & 3u) == 0u)) {
                cr = 125.0f + em * 115.0f;
                cg =  18.0f + em * em * 56.0f;
                cb =   5.0f;
            } else if (em > 0.14f) {
                cr = 44.0f + em * 96.0f;
                cg =  7.0f + em * 14.0f;
                cb =  4.0f;
            }
            const uint8_t cr8 = static_cast<uint8_t>(clampf(cr, 0.0f, 255.0f));
            const uint8_t cg8 = static_cast<uint8_t>(clampf(cg, 0.0f, 220.0f));
            const uint8_t cb8 = static_cast<uint8_t>(clampf(cb, 0.0f, 160.0f));
            const uint8_t a8  = static_cast<uint8_t>(alpha * 255.0f);

            for (int32_t s = 0; s <= steps; ++s) {
                const float sf = (steps > 0) ? (static_cast<float>(s) / static_cast<float>(steps)) : 0.0f;
                const float pxF = startX + tx * (sf * cLen) + nx * (sf * static_cast<float>(z.crackCrossOff));
                const float pyF = startY + ty * (sf * cLen) + ny * (sf * static_cast<float>(z.crackCrossOff));
                const int32_t px = static_cast<int32_t>(roundf(pxF));
                const int32_t py = static_cast<int32_t>(roundf(pyF));
                if (px >= 0 && px < w && py >= 0 && py < h) {
                    uint16_t& dst = frameBuf[static_cast<uint32_t>(py) * static_cast<uint32_t>(w) + static_cast<uint32_t>(px)];
                    dst = alphaBlend565(dst, cr8, cg8, cb8, a8, byteSwap);
                }
            }
            // 极稀疏短分支（仅 1~2px，避免网格或电路板感）
            if (z.crackBranch != 0 && z.crackLevel > 0.45f) {
                const float midX = startX + tx * (cLen * 0.55f);
                const float midY = startY + ty * (cLen * 0.55f);
                const int32_t bx = static_cast<int32_t>(roundf(midX + nx * static_cast<float>(z.crackBranch) + tx));
                const int32_t by = static_cast<int32_t>(roundf(midY + ny * static_cast<float>(z.crackBranch) + ty));
                if (bx >= 0 && bx < w && by >= 0 && by < h) {
                    uint16_t& dst = frameBuf[static_cast<uint32_t>(by) * static_cast<uint32_t>(w) + static_cast<uint32_t>(bx)];
                    dst = alphaBlend565(dst, cr8, cg8, cb8, static_cast<uint8_t>(a8 * 75u / 100u), byteSwap);
                }
            }
        }

        // 局部离散余烬亮点（暗红底 + 高热局部橙红核心）
        if (em > 0.14f) {
            const int32_t ex = static_cast<int32_t>(roundf(cx + nx * static_cast<float>(z.emberSpotW)));
            const int32_t ey = static_cast<int32_t>(roundf(cy + ny * static_cast<float>(z.emberSpotW)));

            if (ex >= 1 && ex < w - 1 && ey >= 1 && ey < h - 1) {
                if (em > 0.55f) {
                    const float t = (em - 0.55f) / 0.45f;
                    uint16_t& coreDst = frameBuf[static_cast<uint32_t>(ey) * static_cast<uint32_t>(w) + static_cast<uint32_t>(ex)];
                    coreDst = alphaBlend565(coreDst,
                                            static_cast<uint8_t>(185.0f + t * 66.0f),
                                            static_cast<uint8_t>(38.0f + t * 66.0f),
                                            static_cast<uint8_t>(5.0f + t * 10.0f),
                                            static_cast<uint8_t>(clampf(visAlpha * 0.90f, 0.0f, 1.0f) * 255.0f),
                                            byteSwap);
                    const int32_t rx = ex + ((z.variationSeed & 1u) ? 1 : -1);
                    uint16_t& rimDst = frameBuf[static_cast<uint32_t>(ey) * static_cast<uint32_t>(w) + static_cast<uint32_t>(rx)];
                    rimDst = alphaBlend565(rimDst, 128u, 18u, 4u,
                                           static_cast<uint8_t>(clampf(visAlpha * 0.65f, 0.0f, 1.0f) * 255.0f),
                                           byteSwap);
                } else {
                    const float t = (em - 0.14f) / 0.41f;
                    uint16_t& fadeDst = frameBuf[static_cast<uint32_t>(ey) * static_cast<uint32_t>(w) + static_cast<uint32_t>(ex)];
                    fadeDst = alphaBlend565(fadeDst,
                                            static_cast<uint8_t>(48.0f + t * 108.0f),
                                            static_cast<uint8_t>(6.0f + t * 18.0f),
                                            3u,
                                            static_cast<uint8_t>(clampf(visAlpha * 0.78f, 0.0f, 1.0f) * 255.0f),
                                            byteSwap);
                }
            }
        }
    }
}

void MatchstickScene::drawMatchHead(M5Canvas& canvas,
                                    float dx, float dy, float len,
                                    float surfaceLight,
                                    float visAlpha,
                                    float yShiftPx,
                                    bool byteSwap) const {
    if (visAlpha <= 0.02f || len < 1.0f) {
        return;
    }

    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t scrW = canvas.width();
    const int32_t scrH = canvas.height();
    if (frameBuf == nullptr || scrW <= 0 || scrH <= 0) {
        return;
    }

    // 与木杆共享同一局部坐标系：tx/ty 沿木杆向下，nx/ny 垂直木杆向右
    const float invLen = 1.0f / len;
    const float tx = dx * invLen;
    const float ty = dy * invLen;
    const float nx = -ty;
    const float ny =  tx;

    // 药头锚定在木杆顶端（跟随顶端热卷曲偏移，始终严密包裹木杆顶部）
    const float tipBendX = sampleBendOffsetX(0.0f);
    const float headCx = topX_ + tipBendX - tx * 4.6f;
    const float headCy = topY_ - ty * 4.6f + yShiftPx;

    // 药头动态尺寸：引燃期轻微热胀，燃烧期炭化缩形
    const float rxBase = clampf(7.6f + headSwellPx_ * 0.85f - headShrinkPx_ * 0.82f, 5.2f, 9.2f);
    const float ryBase = clampf(10.2f + headSwellPx_ * 0.95f - headShrinkPx_ * 1.02f, 6.8f, 11.8f);

    const float boundR = ((rxBase > ryBase) ? rxBase : ryBase) + 2.5f;
    int32_t y0 = static_cast<int32_t>(floorf(headCy - boundR));
    int32_t y1 = static_cast<int32_t>(ceilf(headCy + boundR));
    int32_t x0 = static_cast<int32_t>(floorf(headCx - boundR));
    int32_t x1 = static_cast<int32_t>(ceilf(headCx + boundR));
    if (y0 < 0) y0 = 0;
    if (y1 >= scrH) y1 = scrH - 1;
    if (x0 < 0) x0 = 0;
    if (x1 >= scrW) x1 = scrW - 1;

    const float headEmber = clampf(zones_[0].emberLevel * cfg_.emberGlowStrength, 0.0f, 1.0f);
    const float seedF     = static_cast<float>(matchSeed_ & 255u) * 0.09f;
    const float litAmt    = (state_ == MatchstickState::UNLIT)
                                ? 0.56f
                                : ((state_ == MatchstickState::SPENT)
                                       ? (0.28f + emberHeat_ * 0.35f)
                                       : clampf(0.45f + surfaceLight * 0.65f, 0.35f, 1.15f));

    for (int32_t py = y0; py <= y1; ++py) {
        uint16_t* row = frameBuf + static_cast<uint32_t>(py) * static_cast<uint32_t>(scrW);
        const float relY = static_cast<float>(py) - headCy;

        for (int32_t px = x0; px <= x1; ++px) {
            const float relX = static_cast<float>(px) - headCx;

            // 逆投影到火柴头局部坐标系：u 横向 [-1..+1]，v 纵向 [-1(顶部)..+1(底部包木杆)]
            const float localAlong = relX * tx + relY * ty;
            const float localCross = relX * nx + relY * ny;
            const float v = localAlong / ryBase;
            if (v < -1.18f || v > 1.18f) continue;

            // 水滴/药囊轮廓：顶部略饱满圆润，底部自然收窄并柔和包裹木杆顶端
            const float taper = clampf(1.0f - v * 0.24f - (v > 0.35f ? (v - 0.35f) * 0.16f : 0.0f), 0.62f, 1.18f);
            const float u = localCross / (rxBase * taper);

            // 固定种子轻微不规则边缘起伏 + Phase 1 持续燃烧期顶部与外缘渐进不规则烧蚀消耗
            const float angleApprox  = u * 2.1f + v * 2.9f + seedF;
            const float contourIrreg = sinf(angleApprox) * 0.045f + cosf(u * 3.7f - v * 2.3f + seedF) * 0.032f;
            const float charWarp     = headCharLevel_ * sinf(v * 5.2f + u * 4.1f + seedF) * 0.075f;
            // 燃烧中后期顶部 (v < 0) 与外缘率先出现不规则烧蚀凹缺（绝非简单整体透明度淡出，底部与木杆保持稳固）
            const float topExpose    = clampf((0.25f - v) / 1.25f, 0.0f, 1.0f);
            const float erodeNoise   = 0.55f + 0.45f * sinf(u * 4.8f - v * 3.6f + seedF * 1.3f);
            const float lateErode    = clampf((headCharLevel_ - 0.35f) / 0.65f, 0.0f, 1.0f);
            const float burnErosion  = lateErode * topExpose * erodeNoise * 0.24f;
            const float dist = sqrtf(u * u + v * v) + contourIrreg + charWarp + burnErosion;

            if (dist >= 1.12f) continue;
            // 1px 亚像素抗锯齿边缘覆盖率
            const float edgeCov = clampf((1.03f - dist) / 0.16f, 0.0f, 1.0f);
            if (edgeCov <= 0.04f) continue;

            // 哑光药头曲面明暗：左上方柔和受光、右下方深褐背光（绝无塑料糖果高光）
            const float zSurf = sqrtf(clampf(1.0f - clampf(dist, 0.0f, 1.0f) * clampf(dist, 0.0f, 1.0f), 0.0f, 1.0f));
            const float dirShade = clampf(0.46f + zSurf * 0.46f - u * 0.24f - v * 0.14f, 0.24f, 1.08f);

            // 极克制的哑光药粉细颗粒感（固定种子确定性哈希，无闪烁、无大量噪点）
            const int32_t gCellU = static_cast<int32_t>(floorf((u + 2.0f) * 5.5f));
            const int32_t gCellV = static_cast<int32_t>(floorf((v + 2.0f) * 6.5f));
            const uint32_t gHash = (static_cast<uint32_t>(gCellU * 31 + gCellV * 17) ^ matchSeed_) & 0x0Fu;
            const float granule  = 0.93f + (static_cast<float>(gHash) / 15.0f) * 0.14f;

            // 底部蘸药包裹木杆处的轻微过渡阴影
            const float neckShade = (v > 0.62f) ? (1.0f - (v - 0.62f) * 0.45f) : 1.0f;

            // 1) 未点燃基础药头材质：暗红 / 赭红 / 深棕红（受光面略暖红赭，背光面深褐红）
            const float baseLit = dirShade * granule * neckShade * litAmt;
            float r = 166.0f * baseLit + 14.0f;
            float g =  44.0f * baseLit +  5.0f;
            float b =  30.0f * baseLit +  4.0f;
            // 受光面略偏向哑光赭红橙（克制，绝不提前发光）
            if (u < 0.1f && v < 0.2f && state_ == MatchstickState::UNLIT) {
                const float warmFace = clampf(1.0f - sqrtf((u + 0.30f) * (u + 0.30f) + (v + 0.25f) * (v + 0.25f)), 0.0f, 1.0f);
                r += warmFace * 24.0f;
                g += warmFace * 11.0f;
                b += warmFace *  4.0f;
            }

            // 2) Ignition：局部摩擦热点亮起 -> 向周围平滑扩散 -> 边缘微橙红 -> 内部高温核心
            if (state_ == MatchstickState::IGNITION) {
                const float du = u - headHotspotU_;
                const float dv = v - headHotspotV_;
                const float dHot = sqrtf(du * du + dv * dv);
                const float spread = (headHeatSpread_ > 0.12f) ? headHeatSpread_ : 0.12f;
                const float localHeat = clampf(1.0f - (dHot / spread), 0.0f, 1.0f) * headHotspotLevel_;
                const float coreHeat  = clampf(1.0f - (dHot / (spread * 0.48f + 0.08f)), 0.0f, 1.0f) * headHotspotLevel_;

                // 外围温和橙红过渡 + 高温核心亮橙黄（无闪烁、无整颗瞬间变亮橙）
                r += localHeat * 145.0f + coreHeat * 95.0f;
                g += localHeat *  62.0f + coreHeat * 142.0f;
                b += localHeat *  12.0f + coreHeat *  62.0f;

                // 药头边缘在 Local Heating 后出现轻微橙红受热边
                if (headHotspotLevel_ > 0.45f && dist > 0.65f) {
                    const float rimHeat = clampf((dist - 0.65f) / 0.35f, 0.0f, 1.0f) * (headHotspotLevel_ - 0.45f) * 1.2f;
                    r += rimHeat * 56.0f;
                    g += rimHeat * 18.0f;
                }
            } else if (state_ != MatchstickState::UNLIT) {
                // 3) Phase 1 持续燃烧演化：中期表面发亮并出现局部暗色烧蚀 -> 后期破碎炭化，残留暗红与橙红裂隙结构
                const float charMix   = clampf(headCharLevel_, 0.0f, 1.0f);
                const float midBright = clampf(1.0f - fabsf(charMix - 0.52f) / 0.38f, 0.0f, 1.0f) *
                                        ((state_ == MatchstickState::BURNING) ? 1.0f : 0.25f);
                // 局部暗色烧蚀斑块（固定种子，平滑扩张不闪烁）
                const float darkPatch = (sinf(u * 5.4f + v * 4.6f + seedF) > (0.45f - charMix * 0.75f)) ? 1.0f : 0.0f;
                const float localChar = clampf(charMix * (0.78f + darkPatch * 0.35f), 0.0f, 1.0f);

                const float charLit = clampf(0.18f + surfaceLight * 0.32f, 0.12f, 0.56f) * dirShade * granule;
                const float cr = 24.0f * charLit + 6.0f;
                const float cg = 14.0f * charLit + 4.0f;
                const float cb = 12.0f * charLit + 4.0f;

                r += (cr - r) * localChar;
                g += (cg - g) * localChar;
                b += (cb - b) * localChar;

                // 中期药头表面受高温与火焰影响的橙红/亮橙过渡
                if (midBright > 0.04f) {
                    const float surfGlow = midBright * (0.55f + zSurf * 0.45f) * (1.0f - darkPatch * 0.45f);
                    r += surfGlow * 120.0f;
                    g += surfGlow *  52.0f;
                    b += surfGlow *  10.0f;
                }

                // 局部高温核心与残留暗红/橙红炭化裂隙
                const float du = u - headHotspotU_ * 0.7f;
                const float dv = v - headHotspotV_ * 0.7f;
                const float dHot = sqrtf(du * du + dv * dv);
                const float spotGlow = clampf(1.0f - dHot * 1.15f, 0.0f, 1.0f) * headEmber;
                const float crackPat = fabsf(sinf(u * 6.5f + v * 5.0f + seedF));
                const float fissure  = (crackPat < 0.14f && dist < 0.85f) ? ((1.0f - crackPat / 0.14f) * headEmber * 0.88f) : 0.0f;

                const float emPow = clampf(spotGlow * 0.70f + fissure, 0.0f, 1.15f);
                if (emPow > 0.04f) {
                    r += emPow * 195.0f;
                    g += emPow * emPow * 86.0f;
                    b += emPow * 10.0f;
                }
            }

            const uint8_t outR = static_cast<uint8_t>(clampf(r, 4.0f, 255.0f));
            const uint8_t outG = static_cast<uint8_t>(clampf(g, 3.0f, 245.0f));
            const uint8_t outB = static_cast<uint8_t>(clampf(b, 3.0f, 195.0f));
            const uint8_t finalAlpha = static_cast<uint8_t>(clampf(edgeCov * visAlpha, 0.0f, 1.0f) * 255.0f);

            if (finalAlpha >= 252u) {
                uint16_t c = flame::FlamePalette::rgb565(outR, outG, outB);
                row[px] = byteSwap ? flame::FlamePalette::swap16(c) : c;
            } else if (finalAlpha > 3u) {
                row[px] = alphaBlend565(row[px], outR, outG, outB, finalAlpha, byteSwap);
            }
        }
    }
}

void MatchstickScene::drawFlameRootAccent(M5Canvas& canvas, bool byteSwap) const {
    // 火焰根部紧贴燃烧前沿/火柴头的稳定连接过渡（柔和暗橙/淡暖根环，强化火焰与木杆的连接感）
    if (flameScale_ < 0.22f || reigniting_) {
        return;
    }

    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t w = canvas.width();
    const int32_t h = canvas.height();
    if (frameBuf == nullptr) {
        return;
    }

    float fx = 0.0f, fy = 0.0f;
    computeBurnFrontPos(fx, fy);
    const int32_t cx = static_cast<int32_t>(fx);
    const int32_t cy = static_cast<int32_t>(fy - 3.0f);
    const int32_t rx = 5;
    const int32_t ry = 4;

    for (int32_t dy = -ry; dy <= ry; ++dy) {
        const int32_t py = cy + dy;
        if (py < 0 || py >= h) continue;
        uint16_t* row = frameBuf + static_cast<uint32_t>(py) * static_cast<uint32_t>(w);
        for (int32_t dx = -rx; dx <= rx; ++dx) {
            const int32_t px = cx + dx;
            if (px < 0 || px >= w) continue;
            const float d2 = static_cast<float>(dx * dx) / static_cast<float>(rx * rx)
                           + static_cast<float>(dy * dy) / static_cast<float>(ry * ry);
            if (d2 >= 1.0f) continue;
            const float k = (1.0f - d2) * flameScale_ * 0.45f;
            row[px] = addBlend565(row[px],
                                  static_cast<uint8_t>(k * 210.0f),
                                  static_cast<uint8_t>(k *  88.0f),
                                  static_cast<uint8_t>(k *  22.0f),
                                  byteSwap);
        }
    }
}

void MatchstickScene::drawIgnitionFlash(M5Canvas& canvas, bool byteSwap) const {
    if (ignitionFlash_ <= 0.04f) {
        return;
    }

    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t w = canvas.width();
    const int32_t h = canvas.height();
    if (frameBuf == nullptr) {
        return;
    }

    const int32_t cx  = static_cast<int32_t>(topX_ + headHotspotU_ * 4.0f);
    const int32_t cy  = static_cast<int32_t>(topY_ - 5.0f + headHotspotV_ * 4.0f);
    const int32_t rad = static_cast<int32_t>(10.0f + ignitionFlash_ * 12.0f);
    const float invR2 = 1.0f / static_cast<float>(rad * rad);

    int32_t y0 = cy - rad; if (y0 < 0) y0 = 0;
    int32_t y1 = cy + rad; if (y1 >= h) y1 = h - 1;
    int32_t x0 = cx - rad; if (x0 < 0) x0 = 0;
    int32_t x1 = cx + rad; if (x1 >= w) x1 = w - 1;

    for (int32_t y = y0; y <= y1; ++y) {
        const float dy = static_cast<float>(y - cy);
        uint16_t* row = frameBuf + static_cast<uint32_t>(y) * static_cast<uint32_t>(w);
        for (int32_t x = x0; x <= x1; ++x) {
            const float dx = static_cast<float>(x - cx);
            const float d2 = (dx * dx + dy * dy) * invR2;
            if (d2 >= 1.0f) continue;
            const float fall = (1.0f - d2) * (1.0f - d2) * ignitionFlash_;
            row[x] = addBlend565(row[x],
                                 static_cast<uint8_t>(fall * 190.0f),
                                 static_cast<uint8_t>(fall * 122.0f),
                                 static_cast<uint8_t>(fall *  42.0f),
                                 byteSwap);
        }
    }
}

void MatchstickScene::drawSmokeWisps(M5Canvas& canvas, bool byteSwap) const {
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const int32_t w = canvas.width();
    const int32_t h = canvas.height();
    if (frameBuf == nullptr) {
        return;
    }

    // 轻量半透明扭曲细烟丝（灰/灰褐色，随上升渐宽渐淡，绝非圆形气泡或光源）
    for (size_t i = 0; i < kMaxSmokeWisps; ++i) {
        const SmokeWisp& s = smoke_[i];
        if (!s.active) {
            continue;
        }

        const float lifeNorm = static_cast<float>(s.lifeMs) / static_cast<float>(s.maxLifeMs);
        // 出生前 15% 柔和渐入，后 85% 持续渐隐
        const float fade = (lifeNorm < 0.15f)
                               ? (lifeNorm / 0.15f)
                               : ((1.0f - lifeNorm) / 0.85f);
        const uint8_t alpha = static_cast<uint8_t>(static_cast<float>(s.baseAlpha) * fade * fade);
        if (alpha < 6u) {
            continue;
        }

        const int32_t cx = static_cast<int32_t>(s.x);
        const int32_t cy = static_cast<int32_t>(s.y);
        const int32_t rx = static_cast<int32_t>(s.width);
        const int32_t ry = 2;

        // 轻微扭曲斜向短丝（而非规整圆）
        const int32_t tilt = ((s.driftSeed & 1u) != 0u) ? 1 : -1;
        for (int32_t dy = -ry; dy <= ry; ++dy) {
            const int32_t py = cy + dy;
            if (py < 0 || py >= h) continue;
            uint16_t* row = frameBuf + static_cast<uint32_t>(py) * static_cast<uint32_t>(w);
            const int32_t rowShift = dy * tilt;
            for (int32_t dx = -rx; dx <= rx; ++dx) {
                const int32_t px = cx + dx + rowShift;
                if (px < 0 || px >= w) continue;
                const float nx = static_cast<float>(dx) / (static_cast<float>(rx) + 0.6f);
                const float ny = static_cast<float>(dy) / (static_cast<float>(ry) + 0.6f);
                const float d2 = nx * nx + ny * ny;
                if (d2 >= 1.0f) continue;

                const uint8_t pixAlpha = static_cast<uint8_t>(static_cast<float>(alpha) * (1.0f - d2));
                if (pixAlpha < 5u) continue;

                // 低饱和暖灰褐色烟丝（不发光）
                row[px] = alphaBlend565(row[px], 112u, 108u, 106u, pixAlpha, byteSwap);
            }
        }
    }
}

void MatchstickScene::drawMicroSparks(M5Canvas& canvas) const {
    const int32_t w = canvas.width();
    const int32_t h = canvas.height();
    for (size_t i = 0; i < kMaxMicroSparks; ++i) {
        const MicroSpark& s = sparks_[i];
        if (!s.active) {
            continue;
        }
        const int32_t px = static_cast<int32_t>(s.x);
        const int32_t py = static_cast<int32_t>(s.y);
        if (px < 0 || px >= w || py < 0 || py >= h) {
            continue;
        }
        const float fade = 1.0f - (static_cast<float>(s.lifeMs) / static_cast<float>(s.maxLifeMs));
        const uint8_t r = static_cast<uint8_t>(static_cast<float>(s.bright) * fade);
        const uint8_t g = static_cast<uint8_t>(static_cast<float>(s.bright) * 0.62f * fade * fade);
        const uint8_t b = static_cast<uint8_t>(static_cast<float>(s.bright) * 0.16f * fade * fade);
        canvas.drawPixel(px, py, rgb565(r, g, b));
    }
}

void MatchstickScene::renderPixelated(SceneContext& ctx,
                                      uint16_t* dstBuf,
                                      uint16_t dstW,
                                      uint16_t dstH,
                                      bool byteSwap) {
    if (ctx.pixelTarget == nullptr) {
        return;
    }
    render::PixelRenderTarget& pixelTarget_ = *ctx.pixelTarget;
#if PIXEL_RENDER_SCALE == 3
    constexpr uint16_t kLogW  = 45u;
    constexpr uint16_t kLogH  = 80u;
    constexpr uint8_t  kScale = 3u;
#else
    constexpr uint16_t kLogW  = 68u;
    constexpr uint16_t kLogH  = 120u;
    constexpr uint8_t  kScale = 2u;
#endif

    pixelTarget_.configure(kLogW, kLogH, kScale);
    auto packCol = [byteSwap](uint8_t r, uint8_t g, uint8_t b) -> uint16_t {
        const uint16_t c = flame::FlamePalette::rgb565(r, g, b);
        return byteSwap ? flame::FlamePalette::swap16(c) : c;
    };

    // 有限精致像素调色板（高对比、分层清晰、无抗锯齿灰边）
    const uint16_t colBgDeep      = packCol(6, 20, 26);    // 深冷暗夜青黑
    const uint16_t colGlowFar     = packCol(18, 28, 30);   // 极淡暖晕外层
    const uint16_t colGlowMid     = packCol(42, 34, 24);   // 柔和暗暖晕中层
    const uint16_t colGlowNear    = packCol(74, 46, 22);   // 近焰暖晕内层

    const uint16_t colFlameEdge   = packCol(234, 92, 14);  // 火焰外沿橙红（微火星用）
    const uint16_t colFlameYellow = packCol(255, 218, 20); // 火焰亮黄（微火星用）

    const uint16_t colWoodLight   = packCol(242, 226, 178);// 木杆亮面（受光）
    const uint16_t colWoodShade   = packCol(186, 152, 98); // 木杆暗面（阴影）
    const uint16_t colWoodToast   = packCol(122, 68, 34);  // 预热烘烤褐
    const uint16_t colWoodChar    = packCol(36, 18, 12);   // 不可逆焦黑炭化
    const uint16_t colWoodEmber   = packCol(196, 48, 16);  // 暗红余烬点

    const uint16_t colHeadRaw     = packCol(158, 44, 34);  // 未燃暗红火柴头
    const uint16_t colHeadRawDark = packCol(98, 24, 20);   // 火柴头阴影
    const uint16_t colHeadHot     = packCol(246, 118, 32); // 引燃红橙热点
    const uint16_t colHeadChar    = packCol(32, 14, 10);   // 烧黑炭化头

    const uint16_t colSmokeDim    = packCol(42, 56, 62);   // 淡像素烟
    const uint16_t colSmokeMid    = packCol(74, 86, 92);   // 中像素烟

    const float invScale = 1.0f / static_cast<float>(kScale);
    const int32_t pw = static_cast<int32_t>(kLogW);
    const int32_t ph = static_cast<int32_t>(kLogH);

    // 1. 背景 + 复用 Foundation 绘制克制的 3 级像素环境暖光
    pixelTarget_.clear(colBgDeep);
    float frontX = topX_, frontY = topY_;
    computeBurnFrontPos(frontX, frontY);
    const float glowPower = clampf(glowScale_ * (reigniting_ ? matchVisAlpha_ : 1.0f), 0.0f, 1.15f);
    const float gx = (frontX + buoyX_ * 14.0f) * invScale;
    const float gy = (frontY + buoyY_ * 16.0f + matchShiftY_) * invScale;
    const float maxR = (28.0f + glowPower * 18.0f) * (2.0f / static_cast<float>(kScale));
    render::PixelColorMapper::drawPixelWarmGlow(pixelTarget_, gx, gy, maxR, glowPower,
                                                colGlowFar, colGlowMid, colGlowNear);

    // 2. 低分辨率像素烟雾（错落像素小团，避免僵硬方柱）
    for (size_t i = 0; i < kMaxSmokeWisps; ++i) {
        const SmokeWisp& w = smoke_[i];
        if (!w.active || w.maxLifeMs == 0u) continue;
        const float age = static_cast<float>(w.lifeMs) / static_cast<float>(w.maxLifeMs);
        const float env = (age < 0.2f) ? (age / 0.2f) : (1.0f - (age - 0.2f) / 0.8f);
        if (env <= 0.12f) continue;

        const int32_t sx = static_cast<int32_t>(lroundf(w.x * invScale));
        const int32_t sy = static_cast<int32_t>(lroundf(w.y * invScale));
        const uint16_t sCol = (env > 0.52f) ? colSmokeMid : colSmokeDim;
        pixelTarget_.putPixel(sx, sy, sCol);
        if (w.width > 4.0f && env > 0.35f) {
            const int32_t ox = ((w.driftSeed & 1u) != 0u) ? 1 : -1;
            pixelTarget_.putPixel(sx + ox, sy, colSmokeDim);
            pixelTarget_.putPixel(sx, sy - 1, colSmokeDim);
        }
    }

    // 3. 复用 Foundation 绘制 5 阶分层像素火焰（直接读取 FlameEngine::field() 唯一模拟温度场）
    if (state_ != MatchstickState::UNLIT && !reigniting_ && ctx.engine != nullptr) {
        const render::PixelPalette flamePal = render::PixelPalette::makeWarmFlame5(byteSwap);
        render::PixelColorMapper::renderFlameField5(pixelTarget_, ctx.engine->field(), flamePal);
    }

    // 4. 专用像素几何火柴木杆与火柴头（法向等厚栅格化，任意角度台阶规律、宽度恒定、零断点）
    if (matchVisAlpha_ > 0.15f) {
        // 先将两端点量化对齐到逻辑像素网格中心，确保规则 Bresenham 类均匀阶梯，消除不规则断节
        const float topPx = roundf(topX_ * invScale);
        const float topPy = roundf((topY_ + matchShiftY_) * invScale);
        const float botPx = roundf(botX_ * invScale);
        const float botPy = roundf((botY_ + matchShiftY_) * invScale);

        const float dx = botPx - topPx;
        const float dy = botPy - topPy;
        const float len = sqrtf(dx * dx + dy * dy);
        if (len >= 1.0f) {
            const float invLen = 1.0f / len;
            const float tx = dx * invLen;
            const float ty = dy * invLen;
            // 杆身单位法向量（垂直于木杆方向，确保任意斜率下视觉厚度恒定）
            const float nx = -ty;
            const float ny =  tx;

            // 根据内部像素分辨率选取合适且恒定的法向半宽（68x120 约 3.2px，45x80 约 2.2px）
            const float baseHalfW = (kScale == 2u) ? 1.62f : 1.12f;
            const float charHalfW = (kScale == 2u) ? 1.12f : 0.86f;

            // 计算包含弯曲偏移在内的紧凑包围盒（放宽至 24px 防止强卷曲被裁剪）
            const float maxBendPad = 24.0f * invScale + baseHalfW + 2.0f;
            const int32_t minX = static_cast<int32_t>(floorf(((topPx < botPx) ? topPx : botPx) - maxBendPad));
            const int32_t maxX = static_cast<int32_t>(ceilf (((topPx > botPx) ? topPx : botPx) + maxBendPad));
            const int32_t minY = static_cast<int32_t>(floorf(((topPy < botPy) ? topPy : botPy) - baseHalfW - 2.0f));
            const int32_t maxY = static_cast<int32_t>(ceilf (((topPy > botPy) ? topPy : botPy) + baseHalfW + 2.0f));

            const uint16_t colWoodMid = packCol(220, 194, 142); // 木材主体中调（清晰区分受光亮面与暗面）

            for (int32_t py = minY; py <= maxY; ++py) {
                if (py < 0 || py >= ph) continue;
                const float relY = static_cast<float>(py) - topPy;
                for (int32_t px = minX; px <= maxX; ++px) {
                    if (px < 0 || px >= pw) continue;
                    const float relX = static_cast<float>(px) - topPx;

                    // 沿杆投影长度 sAlong 与沿法向有符号距离 fw
                    const float sAlong = relX * tx + relY * ty;
                    if (sAlong < -0.5f || sAlong > len + 0.5f) continue;

                    const float u = clampf(sAlong * invLen, 0.0f, 1.0f);
                    const float bendOffset = sampleBendOffsetX(u) * invScale;
                    const float adjRelX = relX - bendOffset;
                    const float fwExact = adjRelX * nx + relY * ny;

                    float zPre = 0.0f, zChar = 0.0f, zHeat = 0.0f, zEmb = 0.0f, bL = 0.0f, bR = 0.0f;
                    sampleZoneState(u, zPre, zChar, zHeat, zEmb, bL, bR);

                    const float halfW = (zChar > 0.50f) ? charHalfW : baseHalfW;
                    if (fabsf(fwExact) > halfW) continue;

                    // 归一化法向位置 [-1=左侧受光亮面 .. +1=右侧阴影暗面]，严格使用有限像素色阶（无模糊）
                    const float wNorm = fwExact / (halfW > 0.1f ? halfW : 1.0f);
                    const int32_t grainIdx = static_cast<int32_t>(sAlong * 0.55f) + static_cast<int32_t>(matchSeed_ & 7u);
                    const bool subtleGrain = ((grainIdx % 5) == 0);

                    uint16_t pixCol = colWoodMid;
                    if (zChar > 0.45f) {
                        pixCol = colWoodChar;
                        if (zEmb > 0.42f && fabsf(wNorm) < 0.45f && (((px + py + static_cast<int32_t>(matchSeed_)) & 3) == 0)) {
                            pixCol = colWoodEmber;
                        }
                    } else if (zPre > 0.35f) {
                        pixCol = (wNorm > 0.25f) ? colWoodChar : ((wNorm < -0.35f) ? colWoodShade : colWoodToast);
                    } else {
                        if (wNorm < -0.36f) {
                            pixCol = colWoodLight;
                        } else if (wNorm > 0.34f) {
                            pixCol = colWoodShade;
                        } else {
                            pixCol = subtleGrain ? colWoodShade : colWoodMid;
                        }
                    }

                    pixelTarget_.putPixel(px, py, pixCol);
                }
            }
        }

        // 火柴头清晰像素轮廓（严格绑定到量化后的顶端与卷曲偏移，与杆身无缝连接）
        const int32_t hx = static_cast<int32_t>(lroundf(topPx + sampleBendOffsetX(0.0f) * invScale));
        const int32_t hy = static_cast<int32_t>(lroundf(topPy)) - 1;
        uint16_t hMain = colHeadRaw;
        uint16_t hDark = colHeadRawDark;
        if (headCharLevel_ > 0.55f) {
            hMain = colHeadChar;
            hDark = colHeadChar;
        } else if (state_ == MatchstickState::IGNITION && headHotspotLevel_ > 0.35f) {
            hMain = colHeadHot;
            hDark = colHeadRaw;
        }

        if (kScale == 2u) {
            // 5x5 切角圆润像素火柴头
            pixelTarget_.drawHLine(hx - 1, hy - 2, 3, hMain);
            pixelTarget_.drawHLine(hx - 2, hy - 1, 5, hMain);
            pixelTarget_.drawHLine(hx - 2, hy,     4, hMain);
            pixelTarget_.putPixel (hx + 2, hy,        hDark);
            pixelTarget_.drawHLine(hx - 1, hy + 1, 3, hDark);
            if (headCharLevel_ > 0.55f && emberHeat_ > 0.35f) {
                pixelTarget_.putPixel(hx, hy, colWoodEmber);
            }
        } else {
            // 3x3 紧凑像素火柴头
            pixelTarget_.drawHLine(hx - 1, hy - 1, 3, hMain);
            pixelTarget_.drawHLine(hx - 1, hy,     2, hMain);
            pixelTarget_.putPixel (hx + 1, hy,        hDark);
            pixelTarget_.putPixel (hx,     hy + 1,    hDark);
        }
    }

    // 5. 稀疏微火星（单像素亮橙/金黄点）
    for (size_t i = 0; i < kMaxMicroSparks; ++i) {
        const MicroSpark& s = sparks_[i];
        if (!s.active) continue;
        const int32_t sx = static_cast<int32_t>(lroundf(s.x * invScale));
        const int32_t sy = static_cast<int32_t>(lroundf(s.y * invScale));
        const float fade = 1.0f - (static_cast<float>(s.lifeMs) / static_cast<float>(s.maxLifeMs + 1u));
        pixelTarget_.putPixel(sx, sy, (fade > 0.5f) ? colFlameYellow : colFlameEdge);
    }

    // 6. 严格整数倍最近邻放大至 135x240 目标帧缓冲（绝无平滑模糊）
    pixelTarget_.presentNearest(dstBuf, dstW, dstH);
}

void MatchstickScene::render(SceneContext& ctx) {
    if (ctx.canvas == nullptr || ctx.engine == nullptr) {
        return;
    }

    M5Canvas& canvas = *ctx.canvas;
    uint16_t* frameBuf = static_cast<uint16_t*>(canvas.getBuffer());
    const uint16_t dstW = static_cast<uint16_t>(canvas.width());
    const uint16_t dstH = static_cast<uint16_t>(canvas.height());
    if (frameBuf == nullptr || dstW == 0u || dstH == 0u) {
        return;
    }

    const bool byteSwapped = ctx.engine->palette().byteSwap();

    // 运行时全局像素模式（长按 BtnA 切换，默认普通渲染模式）
    if (ctx.pixelMode && ctx.pixelTarget != nullptr) {
        renderPixelated(ctx, frameBuf, dstW, dstH, byteSwapped);
        return;
    }

    // 1. 背景 + 跟随燃烧前沿移动的局部暖光
    uint16_t glowStartY = dstH;
    if (ctx.lighting != nullptr && glowScale_ > 0.01f) {
        ctx.lighting->drawBackgroundGlow(frameBuf, dstW, dstH, byteSwapped, glowStartY);
        if (glowStartY > 0u) {
            canvas.fillRect(0, 0, dstW, glowStartY, TFT_BLACK);
        }
    } else {
        canvas.fillSprite(TFT_BLACK);
        glowStartY = 0u;
    }

    // 2. 熄灭后轻柔烟缕（置于火柴后方偏上，自然飘散且不遮挡主火柴头）
    drawSmokeWisps(canvas, byteSwapped);

    // 3. 24 区段渐进炭化方木杆（亚像素抗锯齿）、稀疏裂纹、三态余烬与独立火柴头燃烧模型
    const float surfLight = (ctx.lighting != nullptr) ? ctx.lighting->state().surfaceLighting : 0.0f;
    drawMatchstickBody(canvas, surfLight, matchVisAlpha_, matchShiftY_, byteSwapped);

    // 3.5 点燃初期淡白烟（位于火焰之前绘制，不遮挡火焰主体）
    ignitionSmoke_.draw(canvas, byteSwapped);

    // 4. 复用 FlameEngine 将分层火焰平滑合成到火柴上方 + 根部紧贴连接过渡
    if (state_ != MatchstickState::UNLIT && !reigniting_) {
        ctx.engine->renderWithBackLayer(frameBuf, dstW, dstH, 0u);
        drawFlameRootAccent(canvas, byteSwapped);
    }

    // 5. 短暂引燃闪光与稀疏微火星
    drawIgnitionFlash(canvas, byteSwapped);
    drawMicroSparks(canvas);
}

} // namespace scene
