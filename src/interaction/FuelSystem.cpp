#include "FuelSystem.h"

namespace interaction {

FuelSystem::FuelSystem(const FuelConfig& cfg)
    : cfg_(cfg),
      fuel_(100.0f),
      lastDrainPerMin_(0.0f) {}

void FuelSystem::setConfig(const FuelConfig& cfg) {
    cfg_ = cfg;
}

void FuelSystem::consume(uint32_t dtMs, float drainPerMin) {
    if (drainPerMin <= 0.0f || fuel_ <= 0.0f) {
        lastDrainPerMin_ = 0.0f;
        return;
    }

    lastDrainPerMin_ = drainPerMin;
    const float delta = (drainPerMin * static_cast<float>(dtMs)) / 60000.0f;
    fuel_ -= delta;
    if (fuel_ < 0.0f) {
        fuel_ = 0.0f;
    } else if (fuel_ > 100.0f) {
        fuel_ = 100.0f;
    }
}

void FuelSystem::refill() {
    fuel_ = 100.0f;
}

void FuelSystem::setFuel(float value) {
    if (value < 0.0f) value = 0.0f;
    if (value > 100.0f) value = 100.0f;
    fuel_ = value;
}

} // namespace interaction
