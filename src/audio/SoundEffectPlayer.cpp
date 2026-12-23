#include "SoundEffectPlayer.h"
#include "../config.h"
#include "../interaction/AmbientSoundAnalyzer.h"
#include <M5Unified.h>
#include <math.h>
#include <string.h>

namespace audio {

namespace {

constexpr float kTwoPi = 6.283185307f;

inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline int16_t toPcm16(float v) {
    const float c = clampf(v, -0.98f, 0.98f);
    return static_cast<int16_t>(c * 32000.0f);
}

} // namespace

SoundEffectPlayer::SoundEffectPlayer()
    : sound_(nullptr),
      anvilCached_(false),
      rngState_(0xA511E9B3u),
      holdMs_(0u),
      idleReleaseMs_(0u),
      interactCooldownMs_(0u),
      crackleCooldownMs_(0u),
      speakerActive_(false),
      currentIsAmbient_(false) {
    memset(pcmBuf_, 0, sizeof(pcmBuf_));
    memset(anvilCache_, 0, sizeof(anvilCache_));
}

void SoundEffectPlayer::init(interaction::AmbientSoundAnalyzer* soundAnalyzer) {
    sound_              = soundAnalyzer;
    holdMs_             = 0u;
    idleReleaseMs_      = 0u;
    interactCooldownMs_ = 0u;
    crackleCooldownMs_  = 0u;
    speakerActive_      = false;
    currentIsAmbient_   = false;
}

float SoundEffectPlayer::nextNoise() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return (static_cast<float>(static_cast<int32_t>(x >> 16) - 32768) / 32768.0f);
}

size_t SoundEffectPlayer::synthesize(SoundEffect sfx, float intensity) {
    const float gain  = clampf(intensity, 0.25f, 1.15f);
    const float pitch = 0.94f + (nextNoise() * 0.06f + 0.06f); // ±6% 细微音色随机变化
    const float sr    = static_cast<float>(kSampleRate);
    size_t count = 0u;

    switch (sfx) {
        case SoundEffect::MATCH_STRIKE: {
            // 195ms：前 115ms 带通沙纸摩擦噪声 + 后段 80ms 药头引燃“噗嗤”低频脉冲
            count = 3120u;
            float lp = 0.0f;
            float hpPrevIn = 0.0f;
            float hpOut = 0.0f;
            for (size_t i = 0; i < count; ++i) {
                const float t = static_cast<float>(i) / sr;
                const float n = nextNoise();
                // 简易带通
                lp += (n - lp) * 0.42f;
                hpOut = 0.78f * (hpOut + lp - hpPrevIn);
                hpPrevIn = lp;

                float env = 0.0f;
                float s = 0.0f;
                if (t < 0.115f) {
                    const float u = t / 0.115f;
                    env = sinf(u * 3.1415926f) * 0.65f;
                    s = hpOut * env * 1.45f;
                } else {
                    const float u = (t - 0.115f) / 0.080f;
                    env = expf(-u * 6.5f);
                    const float puff = sinf(kTwoPi * (165.0f * pitch) * (t - 0.115f)) * 0.35f;
                    s = (lp * 0.85f + puff) * env;
                }
                pcmBuf_[i] = toPcm16(s * gain * 0.82f);
            }
            break;
        }

        case SoundEffect::MATCH_WHOOSH_OUT: {
            // 150ms：快速甩动空气呼啸（低通滤波扫频噪声）
            count = 2400u;
            float lp = 0.0f;
            for (size_t i = 0; i < count; ++i) {
                const float u = static_cast<float>(i) / static_cast<float>(count);
                const float n = nextNoise();
                const float cutoff = 0.08f + 0.24f * sinf(u * 3.1415926f);
                lp += (n - lp) * cutoff;
                const float env = sinf(u * 3.1415926f) * (1.0f - u * 0.35f);
                pcmBuf_[i] = toPcm16(lp * env * gain * 1.15f);
            }
            break;
        }

        case SoundEffect::FIRE_CRACKLE: {
            // 85ms：短促清脆柴火爆裂声（主噼啪脉冲 + 次级碎裂）
            count = 1360u;
            float hpPrev = 0.0f;
            float hpOut  = 0.0f;
            const size_t secondPop = 420u + (rngState_ % 320u);
            for (size_t i = 0; i < count; ++i) {
                const float t = static_cast<float>(i) / sr;
                const float n = nextNoise();
                hpOut = 0.72f * (hpOut + n - hpPrev);
                hpPrev = n;

                float env = expf(-t * 88.0f);
                if (i >= secondPop) {
                    const float t2 = static_cast<float>(i - secondPop) / sr;
                    env += 0.52f * expf(-t2 * 110.0f);
                }
                const float snap = sinf(kTwoPi * (1450.0f * pitch) * t) * expf(-t * 140.0f) * 0.45f;
                pcmBuf_[i] = toPcm16((hpOut * env * 0.95f + snap) * gain * 0.85f);
            }
            break;
        }

        case SoundEffect::FIRE_AMBIENT: {
            // 256ms：温暖壁炉燃烧声（低频暖气流 + 柔和中高频沙沙火舌声，淡入淡出无生硬截断）
            count = kMaxSamples;
            float lpLow = 0.0f;
            float lpMid = 0.0f;
            float hpPrev = 0.0f;
            float hpMid  = 0.0f;
            for (size_t i = 0; i < count; ++i) {
                const float u = static_cast<float>(i) / static_cast<float>(count);
                const float n = nextNoise();
                lpLow += (n - lpLow) * 0.035f;
                lpMid += (n - lpMid) * 0.24f;
                hpMid = 0.80f * (hpMid + lpMid - hpPrev);
                hpPrev = lpMid;

                const float env = sinf(u * 3.1415926f);
                const float flutter = 0.82f + 0.18f * sinf(u * kTwoPi * 3.0f);
                const float s = (lpLow * 1.35f + hpMid * 0.38f) * env * flutter;
                pcmBuf_[i] = toPcm16(s * gain * 0.58f);
            }
            break;
        }

        case SoundEffect::FORGE_AMBIENT: {
            // 256ms：锻造炉炭火燃烧声（稳重低沉的炉膛热流呼呼声，无木柴爆裂）
            count = kMaxSamples;
            float lpLow = 0.0f;
            for (size_t i = 0; i < count; ++i) {
                const float u = static_cast<float>(i) / static_cast<float>(count);
                const float n = nextNoise();
                lpLow += (n - lpLow) * 0.048f;
                const float env = sinf(u * 3.1415926f);
                pcmBuf_[i] = toPcm16(lpLow * env * gain * 0.62f);
            }
            break;
        }

        case SoundEffect::WOOD_THUD: {
            // 110ms：添柴木块落入炭床的沉稳低频闷响
            count = 1760u;
            float lp = 0.0f;
            for (size_t i = 0; i < count; ++i) {
                const float t = static_cast<float>(i) / sr;
                const float freq = (135.0f * pitch) * expf(-t * 11.0f) + 55.0f;
                const float body = sinf(kTwoPi * freq * t) * expf(-t * 28.0f);
                lp += (nextNoise() - lp) * 0.14f;
                const float thudNoise = lp * expf(-t * 42.0f) * 0.55f;
                pcmBuf_[i] = toPcm16((body * 0.80f + thudNoise) * gain * 0.85f);
            }
            break;
        }

        case SoundEffect::ANVIL_CLANG: {
            // 256ms：铁匠敲击铁砧（固定清脆有力音调，首次合成后缓存，后续敲击零 sinf/expf 计算）
            count = kMaxSamples;
            if (!anvilCached_) {
                constexpr float f1 = 1320.0f;
                constexpr float f2 = 2060.0f;
                constexpr float f3 = 3340.0f;
                constexpr float f4 = 4620.0f;
                for (size_t i = 0; i < count; ++i) {
                    const float t = static_cast<float>(i) / sr;
                    const float impact = nextNoise() * expf(-t * 210.0f) * 0.55f;
                    const float ring =
                        sinf(kTwoPi * f1 * t) * expf(-t * 11.5f) * 0.46f +
                        sinf(kTwoPi * f2 * t) * expf(-t * 16.5f) * 0.32f +
                        sinf(kTwoPi * f3 * t) * expf(-t * 24.0f) * 0.20f +
                        sinf(kTwoPi * f4 * t) * expf(-t * 34.0f) * 0.12f;
                    anvilCache_[i] = toPcm16((impact + ring) * 0.90f);
                }
                anvilCached_ = true;
            }
            memcpy(pcmBuf_, anvilCache_, count * sizeof(int16_t));
            break;
        }

        case SoundEffect::CAP_CLINK: {
            // 95ms：玻璃灯帽与瓶口清脆轻碰声
            count = 1520u;
            const float f1 = 2380.0f * pitch;
            const float f2 = 4120.0f * pitch;
            for (size_t i = 0; i < count; ++i) {
                const float t = static_cast<float>(i) / sr;
                const float click = nextNoise() * expf(-t * 220.0f) * 0.25f;
                const float glass =
                    sinf(kTwoPi * f1 * t) * expf(-t * 34.0f) * 0.55f +
                    sinf(kTwoPi * f2 * t) * expf(-t * 52.0f) * 0.32f;
                pcmBuf_[i] = toPcm16((click + glass) * gain * 0.72f);
            }
            break;
        }

        case SoundEffect::SPIRIT_IGNITE: {
            // 135ms：酒精灯柔和引燃“噗”声
            count = 2160u;
            float lp = 0.0f;
            for (size_t i = 0; i < count; ++i) {
                const float t = static_cast<float>(i) / sr;
                const float u = static_cast<float>(i) / static_cast<float>(count);
                lp += (nextNoise() - lp) * 0.22f;
                const float env = sinf(u * 3.1415926f) * expf(-t * 12.0f);
                const float whoosh = sinf(kTwoPi * (140.0f * pitch) * t) * expf(-t * 26.0f) * 0.30f;
                pcmBuf_[i] = toPcm16((lp * 0.90f + whoosh) * env * gain * 0.82f);
            }
            break;
        }
    }

    return count;
}

void SoundEffectPlayer::play(SoundEffect sfx, float intensity) {
    const bool isAmbient = (sfx == SoundEffect::FIRE_CRACKLE ||
                            sfx == SoundEffect::FIRE_AMBIENT ||
                            sfx == SoundEffect::FORGE_AMBIENT);

    if (isAmbient) {
        if (crackleCooldownMs_ > 0u) return;
        // 环境燃烧/爆裂声绝不打断正在播放的交互音效
        if (speakerActive_ && !currentIsAmbient_) return;
        crackleCooldownMs_ = (sfx == SoundEffect::FIRE_CRACKLE) ? 1600u : 2200u;
    } else {
        if (interactCooldownMs_ > 0u) return;
        interactCooldownMs_ = 80u;
    }

    const size_t sampleCount = synthesize(sfx, intensity);
    if (sampleCount == 0u) return;

    // 严格半双工：先暂停麦克风，再开启扬声器播放
    if (sound_ != nullptr && !sound_->isPaused()) {
        sound_->pauseForSpeaker();
    }

    if (!M5.Speaker.isRunning()) {
        if (!M5.Speaker.begin()) {
            if (sound_ != nullptr) {
                sound_->resumeAfterSpeaker();
            }
            return;
        }
    }
    M5.Speaker.setVolume(SYSTEM_VOLUME);

    if (M5.Speaker.playRaw(pcmBuf_, sampleCount, kSampleRate, false, 1u, 0, true)) {
        speakerActive_    = true;
        currentIsAmbient_ = isAmbient;
        holdMs_           = static_cast<uint32_t>((sampleCount * 1000u) / kSampleRate) + 25u;
        // 环境音播放完毕立即释放扬声器，留出充足的麦克风监听窗口（避免 950ms < 3500ms 饿死麦克风）
        idleReleaseMs_    = isAmbient ? 0u : 1200u;
    } else {
        M5.Speaker.end();
        speakerActive_ = false;
        if (sound_ != nullptr) {
            sound_->resumeAfterSpeaker();
        }
    }
}

void SoundEffectPlayer::update(uint32_t dtMs) {
    if (interactCooldownMs_ > dtMs) {
        interactCooldownMs_ -= dtMs;
    } else {
        interactCooldownMs_ = 0u;
    }

    if (crackleCooldownMs_ > dtMs) {
        crackleCooldownMs_ -= dtMs;
    } else {
        crackleCooldownMs_ = 0u;
    }

    if (!speakerActive_) {
        return;
    }

    if (holdMs_ > dtMs) {
        holdMs_ -= dtMs;
    } else {
        holdMs_ = 0u;
    }

    if (idleReleaseMs_ > dtMs) {
        idleReleaseMs_ -= dtMs;
    } else {
        idleReleaseMs_ = 0u;
    }

    if (holdMs_ == 0u && idleReleaseMs_ == 0u && !M5.Speaker.isPlaying()) {
        M5.Speaker.end();
        speakerActive_    = false;
        currentIsAmbient_ = false;
        if (sound_ != nullptr) {
            sound_->resumeAfterSpeaker();
        }
    }
}

} // namespace audio
