#include "FlameEngine.h"

namespace flame {

FlameEngine::FlameEngine()
    : config_(FlameConfig::makeDefault()),
      lastStepUs_(0),
      lastRenderUs_(0) {}

bool FlameEngine::init(uint16_t simWidth, uint16_t simHeight, const FlameConfig& cfg) {
    config_ = cfg;
    if (!velocity_.init(simWidth, simHeight)) {
        return false;
    }
    if (!field_.init(simWidth, simHeight)) {
        return false;
    }
    return true;
}

bool FlameEngine::resize(uint16_t simWidth, uint16_t simHeight) {
    if (!velocity_.init(simWidth, simHeight)) {
        return false;
    }
    if (!field_.init(simWidth, simHeight)) {
        return false;
    }
    return true;
}

void FlameEngine::clear() {
    field_.clear();
}

void FlameEngine::injectHeat(const HeatSource& source) {
    field_.injectHeat(source, velocity_.lowPhase());
}

void FlameEngine::step(uint32_t dtMs) {
    velocity_.update(dtMs, config_.velocity);
    field_.step(velocity_, config_.field);
}

bool FlameEngine::render(uint16_t* dstRgb565, uint16_t dstW, uint16_t dstH, uint16_t dstStride) {
    return renderer_.render(field_, palette_, dstRgb565, dstW, dstH, dstStride);
}

bool FlameEngine::renderWithBackLayer(uint16_t* dstRgb565,
                                      uint16_t dstW,
                                      uint16_t dstH,
                                      uint16_t compositeStartY,
                                      uint16_t dstStride) {
    return renderer_.renderWithBackLayer(field_, palette_, dstRgb565, dstW, dstH, compositeStartY, dstStride);
}

FlameStats FlameEngine::stats() const {
    FlameStats s{};
    s.simWidth     = field_.width();
    s.simHeight    = field_.height();
    s.minTemp      = field_.minTemp();
    s.maxTemp      = field_.maxTemp();
    s.stepTimeUs   = lastStepUs_;
    s.renderTimeUs = lastRenderUs_;
    return s;
}

} // namespace flame
