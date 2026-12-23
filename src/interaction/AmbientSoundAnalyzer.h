#pragma once
#include <stddef.h>
#include <stdint.h>

namespace interaction {

/**
 * @brief 环境声音分析器配置参数
 */
struct SoundAnalyzerConfig {
    uint32_t sampleRate;          // 采样率（默认 16000 Hz）
    float    snrMinDb;            // 低于此信噪比视为安静（activity = 0），默认 3.5 dB
    float    snrFullDb;           // 达到此信噪比视为满活跃度（activity = 1），默认 20.0 dB
    float    activityAttackTauS;  // 活跃度上升平滑时间常数（秒，抑制瞬时拍手尖峰）
    float    activityReleaseTauS; // 活跃度回落平滑时间常数（秒）
    float    floorDownTauS;       // 噪声基线向下自适应时间常数（秒）
    float    floorUpQuietTauS;    // 安静时基线缓慢向上跟踪时间常数（秒）
    float    floorFreezeSnrDb;    // 超过基线该 dB 时冻结基线向上学习（防止持续音乐被学成安静基线）
    uint32_t calibrationMs;       // 开机初始环境噪声基线校准时长（毫秒）

    static SoundAnalyzerConfig makeDefault() {
        SoundAnalyzerConfig cfg{};
        cfg.sampleRate          = 16000u;
        cfg.snrMinDb            = 3.5f;
        cfg.snrFullDb           = 20.0f;
        cfg.activityAttackTauS  = 0.28f;
        cfg.activityReleaseTauS = 0.85f;
        cfg.floorDownTauS       = 8.0f;
        cfg.floorUpQuietTauS    = 28.0f;
        cfg.floorFreezeSnrDb    = 5.5f;
        cfg.calibrationMs       = 1500u;
        return cfg;
    }
};

/**
 * @brief 环境声音实时观测快照（供状态机与开发调试 HUD 读取）
 */
struct SoundMetrics {
    bool  micReady;      // 麦克风是否正常初始化并运行
    bool  calibrating;   // 是否处于开机基线校准期
    float rms;           // 当前窗口 PCM RMS [0..32768]
    float dbfs;          // 当前窗口音量 dBFS [-90..0]
    float noiseFloorDb;  // 当前自适应环境噪声基线 dBFS
    float activity;      // 平滑后的环境活跃度 [0.0..1.0]
};

/**
 * @brief M5Stack StickS3 内置 MEMS 麦克风（ES8311）非阻塞环境声分析器
 *
 * 特点：
 * - 使用 M5.Mic 双缓冲异步队列（16 kHz / 16-bit / 单声道 / 512 样本 = 32ms 窗口），
 *   绝不阻塞主渲染循环。
 * - 全静态缓冲区（2 KB），零动态内存分配。
 * - 去直流偏置 -> RMS -> dBFS -> 自适应噪声基线（高音量冻结）-> 抗尖峰 EMA 活跃度。
 * - 不做语音识别、不保存录音、不联网；麦克风初始化失败或读取异常时优雅降级。
 */
class AmbientSoundAnalyzer {
public:
    static constexpr size_t kWindowSamples = 512; // 16kHz 下为 32ms 窗口

    AmbientSoundAnalyzer();

    /**
     * @brief 初始化 M5.Mic 并启动非阻塞双缓冲采集
     * @return 是否成功启动麦克风（失败时模块自动降级为安静输出）
     */
    bool begin(const SoundAnalyzerConfig& cfg = SoundAnalyzerConfig::makeDefault());

    /**
     * @brief 停止采集
     */
    void end();

    /**
     * @brief 半双工扬声器仲裁：临时释放 ES8311/I2S 供扬声器播放音效
     */
    void pauseForSpeaker();

    /**
     * @brief 半双工扬声器仲裁：扬声器播放完成后恢复麦克风采集
     */
    void resumeAfterSpeaker();

    inline bool isPaused() const { return paused_; }

    /**
     * @brief 非阻塞轮询并分析已完成的音频窗口（在主循环每帧调用）
     */
    void update(uint32_t dtMs);

    inline const SoundMetrics& metrics() const { return metrics_; }
    inline float activity() const { return metrics_.activity; }
    inline bool isReady() const { return metrics_.micReady; }

private:
    void analyzeBuffer(const int16_t* samples, size_t count, float windowSec);
    bool enqueueBuffer(uint8_t idx);

    SoundAnalyzerConfig cfg_;
    SoundMetrics        metrics_;

    // 静态双缓冲 PCM（2 * 512 * 2B = 2.0 KB，无堆分配）
    int16_t  pcmBuf_[2][kWindowSamples];
    uint8_t  readIdx_;
    bool     bufInFlight_[2];
    bool     paused_;

    uint32_t calibElapsedMs_;
    float    calibDbSum_;
    uint32_t calibCount_;
    uint32_t stallElapsedMs_;
};

} // namespace interaction
