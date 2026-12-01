#pragma once
#include <stddef.h>
#include <stdint.h>

namespace interaction {
class AmbientSoundAnalyzer;
}

namespace audio {

/**
 * @brief 程序化场景音效类型（零音频文件资源、零堆分配）
 */
enum class SoundEffect : uint8_t {
    MATCH_STRIKE = 0,     // 划火柴：沙纸摩擦 + 点燃噗嗤声
    MATCH_WHOOSH_OUT,     // 甩灭火柴：短促气流呼啸声
    FIRE_CRACKLE,         // 壁炉柴火：清脆木纤维爆裂声
    FIRE_AMBIENT,         // 壁炉燃烧：温暖篝火低频呼呼声与细微沙沙火舌声
    FORGE_AMBIENT,        // 锻造炉燃烧：低沉稳重炭火热流声（无爆裂）
    WOOD_THUD,            // 壁炉添柴：沉稳木块落入炭床闷响
    ANVIL_CLANG,          // 锻造炉打铁：金属铁砧清脆泛音撞击声
    CAP_CLINK,            // 酒精灯灯帽：玻璃轻碰清脆声
    SPIRIT_IGNITE         // 酒精灯点燃：柔和气体引燃呼声
};

/**
 * @brief M5Stack StickS3 非阻塞程序化场景音效播放器
 *
 * 特性：
 * - 严格半双工仲裁：发声前暂停 ES8311 麦克风（AmbientSoundAnalyzer::pauseForSpeaker），
 *   播放结束后立即关闭扬声器并恢复麦克风，杜绝声学回授与 I2S 总线冲突。
 * - 固定静态 16kHz 单声道 PCM 缓冲（4096 样本 = 256ms），零动态堆分配。
 * - 冷却防抖 + 交互音效优先级高于环境柴火爆裂声。
 */
class SoundEffectPlayer {
public:
    static constexpr uint32_t kSampleRate = 16000u;
    static constexpr size_t   kMaxSamples = 4096u; // 256 ms @ 16 kHz

    SoundEffectPlayer();

    void init(interaction::AmbientSoundAnalyzer* soundAnalyzer);
    void update(uint32_t dtMs);
    void play(SoundEffect sfx, float intensity = 1.0f);

    inline bool isPlaying() const { return speakerActive_; }

private:
    size_t synthesize(SoundEffect sfx, float intensity);
    float  nextNoise(); // [-1.0 .. +1.0]

    interaction::AmbientSoundAnalyzer* sound_;
    int16_t  pcmBuf_[kMaxSamples];
    int16_t  anvilCache_[kMaxSamples];
    bool     anvilCached_;
    uint32_t rngState_;
    uint32_t holdMs_;
    uint32_t idleReleaseMs_;
    uint32_t interactCooldownMs_;
    uint32_t crackleCooldownMs_;
    bool     speakerActive_;
    bool     currentIsAmbient_;
};

} // namespace audio
