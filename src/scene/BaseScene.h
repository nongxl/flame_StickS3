#pragma once
#include <stdint.h>
#include <M5GFX.h>

namespace flame {
class FlameEngine;
}

namespace interaction {
class AmbientSoundAnalyzer;
class FireStateController;
}

namespace atmosphere {
class FireBreathingController;
class FireLightingSystem;
}

namespace audio {
class SoundEffectPlayer;
}

namespace scene {

/**
 * @brief 应用层统一持有的全局共享资源上下文（避免各场景重复初始化硬件驱动）
 */
struct SceneContext {
    flame::FlameEngine*                  engine;
    M5Canvas*                            canvas;
    interaction::AmbientSoundAnalyzer*   sound;
    interaction::FireStateController*    fireCtrl;
    atmosphere::FireBreathingController* breathing;
    atmosphere::FireLightingSystem*      lighting;
    audio::SoundEffectPlayer*            sfx;
    uint16_t                             screenWidth;
    uint16_t                             screenHeight;

    // 实时屏幕坐标系重力向量（由 IMU 50Hz 低通滤波映射，正向握持时 gravityX≈0, gravityY≈+1）
    float                                gravityX;     // [-1..+1]，+1 指向屏幕右侧
    float                                gravityY;     // [-1..+1]，+1 指向屏幕下方
    float                                gravityZ;     // [-1..+1]，垂直屏幕法向
    float                                linearAccelG; // 高通滤波后的甩动线性加速度模长 (g)
    bool                                 shakeTriggered; // 单帧甩动事件（>= 1.45g 且冷却已过）
    bool                                 imuReady;
};

/**
 * @brief Phase 4A 场景抽象基类（FireplaceScene / CandleScene 统一生命周期接口）
 */
class BaseScene {
public:
    virtual ~BaseScene() = default;

    virtual const char* name() const = 0;

    virtual void enter(SceneContext& ctx) = 0;
    virtual void exit(SceneContext& ctx) = 0;
    virtual void update(SceneContext& ctx, uint32_t dtMs) = 0;
    virtual void render(SceneContext& ctx) = 0;
    virtual void onOrientationChanged(SceneContext& ctx, uint16_t width, uint16_t height) = 0;

    // 按键事件分发（各场景只响应属于自己的交互，例如 BtnA 添柴仅属于 FireplaceScene）
    virtual void onBtnAClick(SceneContext& ctx) { (void)ctx; }
    virtual void onBtnBHold(SceneContext& ctx) { (void)ctx; }
};

} // namespace scene
