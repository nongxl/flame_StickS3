#include "SceneManager.h"
#include <Arduino.h>

namespace scene {

SceneManager::SceneManager()
    : ctx_(nullptr),
      scenes_{nullptr, nullptr, nullptr, nullptr, nullptr},
      activeScene_(nullptr),
      activeMode_(SceneMode::FIREPLACE),
      lastWidth_(0u),
      lastHeight_(0u) {}

void SceneManager::init(SceneContext& ctx,
                        BaseScene* fireplaceScene,
                        BaseScene* matchstickScene,
                        BaseScene* candleScene,
                        BaseScene* spiritBurnerScene,
                        BaseScene* miniForgeScene) {
    ctx_ = &ctx;
    scenes_[static_cast<uint8_t>(SceneMode::FIREPLACE)]     = fireplaceScene;
    scenes_[static_cast<uint8_t>(SceneMode::MATCHSTICK)]    = matchstickScene;
    scenes_[static_cast<uint8_t>(SceneMode::CANDLE)]        = candleScene;
    scenes_[static_cast<uint8_t>(SceneMode::SPIRIT_BURNER)] = spiritBurnerScene;
    scenes_[static_cast<uint8_t>(SceneMode::MINI_FORGE)]    = miniForgeScene;
    activeScene_ = nullptr;
    activeMode_  = SceneMode::FIREPLACE;
    lastWidth_   = 0u;
    lastHeight_  = 0u;
}

uint8_t SceneManager::preferredRotationForMode(SceneMode mode) {
    switch (mode) {
        case SceneMode::FIREPLACE:
        case SceneMode::MINI_FORGE:
            return 1u; // 横屏 240x135
        case SceneMode::MATCHSTICK:
        case SceneMode::CANDLE:
        case SceneMode::SPIRIT_BURNER:
        default:
            return 0u; // 竖屏 135x240
    }
}

void SceneManager::rebuildCanvas(uint16_t width, uint16_t height) {
    if (ctx_ == nullptr || ctx_->canvas == nullptr) {
        return;
    }
    M5Canvas& canvas = *ctx_->canvas;
    canvas.deleteSprite();
    canvas.setColorDepth(16);
    canvas.setPsram(false);
    if (!canvas.createSprite(width, height)) {
        canvas.setPsram(true);
        canvas.createSprite(width, height);
    }
}

SceneMode SceneManager::nextAvailableMode() const {
    constexpr uint8_t kCount = static_cast<uint8_t>(SceneMode::COUNT);
    const uint8_t cur = static_cast<uint8_t>(activeMode_);
    for (uint8_t step = 1u; step <= kCount; ++step) {
        const uint8_t idx = static_cast<uint8_t>((cur + step) % kCount);
        if (scenes_[idx] != nullptr) {
            return static_cast<SceneMode>(idx);
        }
    }
    return activeMode_;
}

bool SceneManager::selectMode(SceneMode mode, uint16_t displayWidth, uint16_t displayHeight) {
    if (ctx_ == nullptr || displayWidth == 0u || displayHeight == 0u) {
        return false;
    }
    const uint8_t idx = static_cast<uint8_t>(mode);
    if (idx >= static_cast<uint8_t>(SceneMode::COUNT) || scenes_[idx] == nullptr) {
        return false;
    }

    BaseScene* target = scenes_[idx];
    const bool changedScene = (activeScene_ != target);
    const bool changedSize  = (displayWidth != lastWidth_ || displayHeight != lastHeight_);

    if (!changedScene && !changedSize) {
        return true;
    }

    if (activeScene_ != nullptr && changedScene) {
        activeScene_->exit(*ctx_);
    }

    lastWidth_         = displayWidth;
    lastHeight_        = displayHeight;
    ctx_->screenWidth  = displayWidth;
    ctx_->screenHeight = displayHeight;

    if (changedSize || activeScene_ == nullptr) {
        rebuildCanvas(displayWidth, displayHeight);
    }

    activeScene_ = target;
    activeMode_  = mode;

    if (changedScene) {
        activeScene_->enter(*ctx_);
    } else {
        activeScene_->onOrientationChanged(*ctx_, displayWidth, displayHeight);
    }
    return true;
}

void SceneManager::syncCanvasSize(uint16_t displayWidth, uint16_t displayHeight) {
    if (activeScene_ == nullptr || displayWidth == 0u || displayHeight == 0u) {
        return;
    }
    if (displayWidth == lastWidth_ && displayHeight == lastHeight_) {
        return;
    }
    lastWidth_         = displayWidth;
    lastHeight_        = displayHeight;
    ctx_->screenWidth  = displayWidth;
    ctx_->screenHeight = displayHeight;
    rebuildCanvas(displayWidth, displayHeight);
    activeScene_->onOrientationChanged(*ctx_, displayWidth, displayHeight);
}

void SceneManager::update(uint32_t dtMs) {
    if (ctx_ != nullptr && activeScene_ != nullptr) {
        activeScene_->update(*ctx_, dtMs);
    }
}

void SceneManager::render() {
    if (ctx_ != nullptr && activeScene_ != nullptr) {
        activeScene_->render(*ctx_);
    }
}

void SceneManager::handleBtnAClick() {
    if (ctx_ != nullptr && activeScene_ != nullptr) {
        activeScene_->onBtnAClick(*ctx_);
    }
}

void SceneManager::handleBtnBHold() {
    if (ctx_ != nullptr && activeScene_ != nullptr) {
        activeScene_->onBtnBHold(*ctx_);
    }
}

} // namespace scene
