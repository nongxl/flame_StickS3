#pragma once
#include <stdint.h>
#include "BaseScene.h"

namespace scene {

/**
 * @brief 支持的场景模式（BtnB 单击按顺序循环切换）
 */
enum class SceneMode : uint8_t {
    FIREPLACE     = 0, // 横屏壁炉（240x135, rotation=1）
    MATCHSTICK    = 1, // 竖屏火柴（135x240, rotation=0）
    CANDLE        = 2, // 竖屏蜡烛（135x240, rotation=0）
    SPIRIT_BURNER = 3, // Phase 6B 酒精灯（135x240, rotation=0）
    MINI_FORGE    = 4, // Phase 6C 微型锻炉（240x135, rotation=1）
    COUNT         = 5,
};

/**
 * @brief 统一多模式场景管理器（由 BtnB 显式循环切换 5 个场景，不依赖重力切屏）
 */
class SceneManager {
public:
    SceneManager();

    /**
     * @brief 绑定全局资源与 5 个场景实例（未注册的场景可传 nullptr）
     */
    void init(SceneContext& ctx,
              BaseScene* fireplaceScene,
              BaseScene* matchstickScene,
              BaseScene* candleScene = nullptr,
              BaseScene* spiritBurnerScene = nullptr,
              BaseScene* miniForgeScene = nullptr);

    bool selectMode(SceneMode mode, uint16_t displayWidth, uint16_t displayHeight);
    SceneMode nextAvailableMode() const;
    void syncCanvasSize(uint16_t displayWidth, uint16_t displayHeight);

    static uint8_t preferredRotationForMode(SceneMode mode);

    void update(uint32_t dtMs);
    void render();

    void handleBtnAClick();
    void handleBtnBHold();

    inline BaseScene* activeScene() const { return activeScene_; }
    inline SceneMode  activeMode() const  { return activeMode_; }
    inline bool       isLandscape() const { return lastWidth_ >= lastHeight_; }

private:
    void rebuildCanvas(uint16_t width, uint16_t height);

    SceneContext* ctx_;
    BaseScene*    scenes_[static_cast<uint8_t>(SceneMode::COUNT)];
    BaseScene*    activeScene_;
    SceneMode     activeMode_;

    uint16_t      lastWidth_;
    uint16_t      lastHeight_;
};

} // namespace scene
