#include "AmbientSoundAnalyzer.h"
#include <M5Unified.h>
#include <math.h>
#include <string.h>

namespace interaction {

AmbientSoundAnalyzer::AmbientSoundAnalyzer()
    : cfg_(SoundAnalyzerConfig::makeDefault()),
      metrics_{},
      readIdx_(0u),
      paused_(false),
      calibElapsedMs_(0u),
      calibDbSum_(0.0f),
      calibCount_(0u),
      stallElapsedMs_(0u) {
    memset(pcmBuf_, 0, sizeof(pcmBuf_));
    bufInFlight_[0] = false;
    bufInFlight_[1] = false;
    metrics_.dbfs         = -90.0f;
    metrics_.noiseFloorDb = -62.0f;
}

bool AmbientSoundAnalyzer::enqueueBuffer(uint8_t idx) {
    if (!metrics_.micReady) {
        return false;
    }
    const bool ok = M5.Mic.record(pcmBuf_[idx], kWindowSamples, cfg_.sampleRate, false);
    bufInFlight_[idx] = ok;
    return ok;
}

bool AmbientSoundAnalyzer::begin(const SoundAnalyzerConfig& cfg) {
    cfg_ = cfg;
    metrics_              = {};
    metrics_.dbfs         = -90.0f;
    metrics_.noiseFloorDb = -62.0f;
    metrics_.calibrating  = true;
    readIdx_              = 0u;
    calibElapsedMs_       = 0u;
    calibDbSum_           = 0.0f;
    calibCount_           = 0u;
    stallElapsedMs_       = 0u;
    bufInFlight_[0]       = false;
    bufInFlight_[1]       = false;

    // 当前阶段关闭扬声器，避免与 ES8311 麦克风产生声学反馈或总线冲突
    if (M5.Speaker.isRunning()) {
        M5.Speaker.end();
    }

    if (!M5.Mic.isEnabled()) {
        metrics_.micReady    = false;
        metrics_.calibrating = false;
        return false;
    }

    auto micCfg = M5.Mic.config();
    micCfg.sample_rate = cfg_.sampleRate;
    micCfg.stereo      = false;
    M5.Mic.config(micCfg);

    if (!M5.Mic.begin()) {
        metrics_.micReady    = false;
        metrics_.calibrating = false;
        return false;
    }

    metrics_.micReady = true;

    // 预填充双缓冲队列，后续在 update() 中完全非阻塞接力
    enqueueBuffer(0u);
    enqueueBuffer(1u);
    return true;
}

void AmbientSoundAnalyzer::end() {
    if (metrics_.micReady && !paused_) {
        M5.Mic.end();
    }
    metrics_.micReady = false;
    paused_           = false;
    bufInFlight_[0]   = false;
    bufInFlight_[1]   = false;
}

void AmbientSoundAnalyzer::pauseForSpeaker() {
    if (!metrics_.micReady || paused_) {
        return;
    }
    M5.Mic.end();
    bufInFlight_[0] = false;
    bufInFlight_[1] = false;
    paused_         = true;
}

void AmbientSoundAnalyzer::resumeAfterSpeaker() {
    if (!paused_) {
        return;
    }
    auto micCfg = M5.Mic.config();
    micCfg.sample_rate = cfg_.sampleRate;
    micCfg.stereo      = false;
    M5.Mic.config(micCfg);

    if (M5.Mic.begin()) {
        metrics_.micReady = true;
        paused_           = false;
        stallElapsedMs_   = 0u;
        enqueueBuffer(0u);
        enqueueBuffer(1u);
    } else {
        metrics_.micReady = false;
        paused_           = false;
    }
}

void AmbientSoundAnalyzer::analyzeBuffer(const int16_t* samples, size_t count, float windowSec) {
    if (samples == nullptr || count == 0u) {
        return;
    }

    // 1. 去直流偏置（消除 MEMS / ES8311 静态偏置）
    int64_t sum = 0;
    for (size_t i = 0; i < count; ++i) {
        sum += samples[i];
    }
    const int32_t dc = static_cast<int32_t>(sum / static_cast<int64_t>(count));

    // 2. 计算 RMS
    uint64_t sqSum = 0;
    for (size_t i = 0; i < count; ++i) {
        const int32_t v = static_cast<int32_t>(samples[i]) - dc;
        sqSum += static_cast<uint64_t>(static_cast<int64_t>(v) * v);
    }
    const float rms = sqrtf(static_cast<float>(sqSum) / static_cast<float>(count));

    // 3. 转换为 dBFS（夹限在 [-90, 0]）
    float db = 20.0f * log10f((rms + 1.0f) / 32768.0f);
    if (db < -90.0f) db = -90.0f;
    if (db > 0.0f)   db = 0.0f;

    metrics_.rms  = rms;
    metrics_.dbfs = db;

    // 4. 启动期环境噪声基线校准
    if (metrics_.calibrating) {
        calibDbSum_ += db;
        ++calibCount_;
        calibElapsedMs_ += static_cast<uint32_t>(windowSec * 1000.0f);
        metrics_.noiseFloorDb = calibDbSum_ / static_cast<float>(calibCount_);
        metrics_.activity     = 0.0f;
        if (calibElapsedMs_ >= cfg_.calibrationMs) {
            metrics_.calibrating = false;
        }
        return;
    }

    // 5. 非对称自适应噪声底线：
    //    - 环境更安静时温和向下跟踪
    //    - 仅在接近底线时极缓慢向上微调
    //    - 持续高音量（> 底线 + floorFreezeSnrDb）时冻结向上学习，避免音乐被学成新的安静基线
    const float diffDb = db - metrics_.noiseFloorDb;
    if (diffDb < 0.0f) {
        const float alphaDown = windowSec / (cfg_.floorDownTauS + windowSec);
        metrics_.noiseFloorDb += diffDb * alphaDown;
    } else if (diffDb < cfg_.floorFreezeSnrDb) {
        const float alphaUp = windowSec / (cfg_.floorUpQuietTauS + windowSec);
        metrics_.noiseFloorDb += diffDb * alphaUp;
    }

    if (metrics_.noiseFloorDb < -85.0f) metrics_.noiseFloorDb = -85.0f;
    if (metrics_.noiseFloorDb > -25.0f) metrics_.noiseFloorDb = -25.0f;

    // 6. 计算瞬时活跃度 [0, 1] 并通过抗瞬时尖峰的慢速上升 EMA 平滑
    const float snrDb = db - metrics_.noiseFloorDb;
    float rawAct = 0.0f;
    if (snrDb > cfg_.snrMinDb) {
        const float span = (cfg_.snrFullDb > cfg_.snrMinDb) ? (cfg_.snrFullDb - cfg_.snrMinDb) : 1.0f;
        rawAct = (snrDb - cfg_.snrMinDb) / span;
        if (rawAct > 1.0f) rawAct = 1.0f;
    }

    const float tau = (rawAct > metrics_.activity) ? cfg_.activityAttackTauS : cfg_.activityReleaseTauS;
    const float alpha = windowSec / (tau + windowSec);
    metrics_.activity += (rawAct - metrics_.activity) * alpha;

    if (metrics_.activity < 0.0f) metrics_.activity = 0.0f;
    if (metrics_.activity > 1.0f) metrics_.activity = 1.0f;
}

void AmbientSoundAnalyzer::update(uint32_t dtMs) {
    if (paused_) {
        // 半双工发声期间温和衰减活跃度，不轮询麦克风队列
        const float decay = static_cast<float>(dtMs) / 1000.0f;
        metrics_.activity *= (1.0f / (1.0f + decay * 0.8f));
        return;
    }
    if (!metrics_.micReady) {
        // 降级模式：无麦克风时温和归零
        metrics_.activity = 0.0f;
        return;
    }

    const size_t queued = M5.Mic.isRecording();
    const float windowSec = static_cast<float>(kWindowSamples) / static_cast<float>(cfg_.sampleRate);

    if (queued < 2u) {
        stallElapsedMs_ = 0u;

        // 队头缓冲已完成 DMA 录制，立即分析并重新入队（完全非阻塞）
        if (bufInFlight_[readIdx_]) {
            analyzeBuffer(pcmBuf_[readIdx_], kWindowSamples, windowSec);
            enqueueBuffer(readIdx_);
            readIdx_ ^= 1u;
        }

        // 若队列意外为空（例如系统短暂调度延迟），补齐另一块缓冲保持连续采样
        if (M5.Mic.isRecording() < 2u) {
            enqueueBuffer(readIdx_);
        }
    } else {
        // 异常保护：若超过 500ms 队列未推进，尝试温和恢复，避免永久卡死
        stallElapsedMs_ += dtMs;
        if (stallElapsedMs_ > 500u) {
            stallElapsedMs_ = 0u;
            metrics_.activity *= 0.9f;
        }
    }
}

} // namespace interaction
