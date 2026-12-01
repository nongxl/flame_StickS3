#include <M5Unified.h>
#include <esp_log.h>
#include <math.h>
#include "config.h"
#include "flame/FlameEngine.h"
#include "interaction/AmbientSoundAnalyzer.h"
#include "interaction/FireStateController.h"
#include "atmosphere/FireBreathingController.h"
#include "atmosphere/FireLightingSystem.h"
#include "audio/SoundEffectPlayer.h"
#include "scene/SceneManager.h"
#include "scene/FireplaceScene.h"
#include "scene/MatchstickScene.h"
#include "scene/CandleScene.h"
#include "scene/SpiritBurnerScene.h"
#include "scene/MiniForgeScene.h"

namespace {

// ─────────────────────────────────────────────────────────────
//  应用层统一管理的全局硬件与核心资源（不由各场景重复初始化，零堆分配）
// ─────────────────────────────────────────────────────────────
static M5Canvas                            gCanvas(&M5.Display);
static flame::FlameEngine                  gEngine;
static interaction::AmbientSoundAnalyzer   gSoundAnalyzer;
static interaction::FireStateController    gFireCtrl;
static atmosphere::FireBreathingController gBreathing;
static atmosphere::FireLightingSystem      gLighting;
static audio::SoundEffectPlayer            gSfxPlayer;

static scene::FireplaceScene               gFireplaceScene;
static scene::MatchstickScene              gMatchstickScene;
static scene::CandleScene                  gCandleScene;
static scene::SpiritBurnerScene            gSpiritBurnerScene;
static scene::MiniForgeScene               gMiniForgeScene;
static scene::SceneManager                 gSceneManager;
static scene::SceneContext                 gSceneCtx{};

// 非阻塞帧率与音频轮询计时
static uint32_t gLastLoopUs  = 0;
static uint32_t gLastFrameUs = 0;

// ─────────────────────────────────────────────────────────────
//  IMU 50 Hz 重力感知（不再切屏，而是将真实重力映射到当前屏幕坐标系，
//  驱动火焰方向、燃烧速率、火星与烟气飘升方向）
// ─────────────────────────────────────────────────────────────
static bool     gImuReady        = false;
static float    gAccX            = 0.0f;
static float    gAccY            = 0.0f;
static float    gAccZ            = 0.0f;
static bool     gAccInitialized  = false;
static uint32_t gImuPollAccumMs  = 0u;
static float    gLastLinG        = 0.0f;
static uint32_t gShakeCooldownMs = 0u;
static bool     gPendingShake    = false;

static inline float clampf(float v, float lo, float hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static void syncScreenGravityFromImu() {
    if (!gImuReady || !gAccInitialized) {
        gSceneCtx.gravityX = 0.0f;
        gSceneCtx.gravityY = 1.0f;
        gSceneCtx.gravityZ = 0.0f;
        gSceneCtx.imuReady = false;
        return;
    }

    // StickS3 IMU 硬件轴向映射至当前显示旋转方向 (rotation 0..3) 的屏幕坐标系：
    // 屏幕 +X = 向右，屏幕 +Y = 向下（正向握持时 gravityX≈0, gravityY≈+1）
    float gx = 0.0f;
    float gy = 1.0f;
    const uint8_t rot = static_cast<uint8_t>(M5.Display.getRotation()) & 3u;
    switch (rot) {
        case 0u: // 竖屏 135x240（火柴 / 蜡烛）
            gx = -gAccY;
            gy = -gAccX;
            break;
        case 1u: // 横屏 240x135（壁炉）
            gx = -gAccX;
            gy =  gAccY;
            break;
        case 2u: // 倒竖屏
            gx =  gAccY;
            gy =  gAccX;
            break;
        case 3u: // 倒横屏
            gx =  gAccX;
            gy = -gAccY;
            break;
    }

    gSceneCtx.gravityX = clampf(gx, -1.0f, 1.0f);
    gSceneCtx.gravityY = clampf(gy, -1.0f, 1.0f);
    gSceneCtx.gravityZ = clampf(gAccZ, -1.0f, 1.0f);
    gSceneCtx.imuReady = true;
}

static void updateImuGravity(uint32_t dtMs) {
    if (!gImuReady || dtMs == 0u) {
        return;
    }

    if (gShakeCooldownMs > dtMs) {
        gShakeCooldownMs -= dtMs;
    } else {
        gShakeCooldownMs = 0u;
    }

    // 约 50 Hz 轮询 IMU + 一阶低通滤波，平滑无抖动且跟手响应
    gImuPollAccumMs += dtMs;
    if (gImuPollAccumMs < 20u) {
        return;
    }
    gImuPollAccumMs = 0u;

    float ax = 0.0f, ay = 0.0f, az = 0.0f;
    if (!M5.Imu.getAccelData(&ax, &ay, &az)) {
        return;
    }

    if (!gAccInitialized) {
        gAccX = ax;
        gAccY = ay;
        gAccZ = az;
        gAccInitialized = true;
        gLastLinG       = 0.0f;
    } else {
        // 高通线性加速度分量用于检测甩动动作（必须在更新 gAcc 前计算）
        const float dx = ax - gAccX;
        const float dy = ay - gAccY;
        const float dz = az - gAccZ;
        gLastLinG = sqrtf(dx * dx + dy * dy + dz * dz);
        if (gLastLinG > 1.45f && gShakeCooldownMs == 0u) {
            gPendingShake    = true;
            gShakeCooldownMs = 550u;
        }

        gAccX = gAccX * IMU_LPF_ALPHA + ax * (1.0f - IMU_LPF_ALPHA);
        gAccY = gAccY * IMU_LPF_ALPHA + ay * (1.0f - IMU_LPF_ALPHA);
        gAccZ = gAccZ * IMU_LPF_ALPHA + az * (1.0f - IMU_LPF_ALPHA);
    }

    syncScreenGravityFromImu();
}

static void switchToMode(scene::SceneMode mode) {
    const uint8_t rot = scene::SceneManager::preferredRotationForMode(mode);
    M5.Display.setRotation(rot);
    syncScreenGravityFromImu();
    gSceneManager.selectMode(mode,
                             static_cast<uint16_t>(M5.Display.width()),
                             static_cast<uint16_t>(M5.Display.height()));
}

static void handleButtons() {
    if (M5.BtnA.wasClicked()) {
        // BtnA 交互路由：壁炉模式添柴 / 火柴模式换柴与点燃 / 蜡烛模式重置状态
        gSceneManager.handleBtnAClick();
    }

    if (M5.BtnB.wasHold()) {
        // BtnB 长按：壁炉模式切换 1x / 15x 生命周期速率
        gSceneManager.handleBtnBHold();
    } else if (M5.BtnB.wasClicked()) {
        // BtnB 单击：按顺序切换 壁炉 -> 火柴 -> 蜡烛(就绪后自动加入) 模式
        const scene::SceneMode nextMode = gSceneManager.nextAvailableMode();
        switchToMode(nextMode);
    }
}

} // namespace

void setup() {
    // 防止 ESP32-S3 USB CDC 在未连接串口监控器时阻塞开机
#if defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
    Serial.setTxTimeoutMs(0);
#endif
    esp_log_level_set("*", ESP_LOG_NONE);

    auto cfg = M5.config();
    cfg.serial_baudrate = 0;    // 禁止 M5Unified 自动初始化串口
    cfg.internal_spk    = true; // 开启内置扬声器能力，由 SoundEffectPlayer 与麦克风严格半双工互斥管理
    M5.begin(cfg);
    M5.Display.setBrightness(SYSTEM_BRIGHTNESS);
    M5.Display.setRotation(scene::SceneManager::preferredRotationForMode(scene::SceneMode::FIREPLACE));
    M5.BtnA.setHoldThresh(600);
    M5.BtnB.setHoldThresh(800);

    // 初始化 IMU 用于真实重力物理感知（火焰方向、燃烧速率、烟气飘升）
    gImuReady = M5.Imu.isEnabled();
    if (!gImuReady) {
        gImuReady = M5.Imu.begin();
    }
    if (gImuReady) {
        float ax = 0.0f, ay = 0.0f, az = 0.0f;
        if (M5.Imu.getAccelData(&ax, &ay, &az)) {
            gAccX = ax; gAccY = ay; gAccZ = az;
            gAccInitialized = true;
        }
    }

    // 全局初始化麦克风分析器、燃烧状态机与半双工场景音效播放器
    gFireCtrl.init(interaction::FireControllerConfig::makeDefault());
    gSoundAnalyzer.begin(interaction::SoundAnalyzerConfig::makeDefault());
    gSfxPlayer.init(&gSoundAnalyzer);

    // M5GFX 16-bit Sprite 内部缓冲采用大端字节序（适配 SPI DMA 直接推送）
    gEngine.palette().setByteSwap(true);

    // 组装全局资源上下文并交给 SceneManager
    gSceneCtx.engine    = &gEngine;
    gSceneCtx.canvas    = &gCanvas;
    gSceneCtx.sound     = &gSoundAnalyzer;
    gSceneCtx.fireCtrl  = &gFireCtrl;
    gSceneCtx.breathing = &gBreathing;
    gSceneCtx.lighting  = &gLighting;
    gSceneCtx.sfx       = &gSfxPlayer;
    syncScreenGravityFromImu();

    gSceneManager.init(gSceneCtx,
                       &gFireplaceScene,
                       &gMatchstickScene,
                       &gCandleScene,
                       &gSpiritBurnerScene,
                       &gMiniForgeScene);

    // 默认启动进入横屏壁炉模式（用户随时可用 BtnB 切换模式）
    switchToMode(scene::SceneMode::FIREPLACE);

    const uint32_t nowUs = micros();
    gLastLoopUs  = nowUs;
    gLastFrameUs = nowUs;
}

void loop() {
    const uint32_t nowUs = micros();
    const uint32_t loopDtMs = (nowUs - gLastLoopUs) / 1000u;
    if (loopDtMs > 0u) {
        gLastLoopUs = nowUs;
    }

    // 1. 音频采集、半双工音效状态、IMU 重力/甩动感知与按键轮询
    M5.update();
    handleButtons();
    gSfxPlayer.update(loopDtMs);
    gSoundAnalyzer.update(loopDtMs);
    updateImuGravity(loopDtMs);

    // 2. 30 FPS 非阻塞单场景更新与渲染
    const uint32_t frameElapsedUs = nowUs - gLastFrameUs;
    constexpr uint32_t kFrameIntervalUs = 1000000u / FLAME_TARGET_FPS;
    if (frameElapsedUs < kFrameIntervalUs) {
        return;
    }

    gLastFrameUs = nowUs;
    const uint32_t dtMs = (frameElapsedUs >= 1000u) ? (frameElapsedUs / 1000u) : 1u;

    gSceneCtx.linearAccelG   = gLastLinG;
    gSceneCtx.shakeTriggered = gPendingShake;
    gPendingShake            = false;

    gSceneManager.update(dtMs);
    gSceneManager.render();

    // 屏幕始终保持纯沉浸式画面，不叠加任何文字、数字或调试信息
    gCanvas.pushSprite(0, 0);
}
