#pragma once
#include <stddef.h>
#include <stdint.h>

namespace scene {

/**
 * @brief 锻造金属工件独立热力学与空间温度分布模型（Phase 6C）
 *
 * 特性：
 * - 固定容量 9 区段横向温度场 + 邻域热传导扩散，零动态堆分配。
 * - 基于 deltaTime 的显式欧拉稳定积分：dT/dt = heating - cooling + diffusion。
 * - 独立于每一帧的火焰明暗闪烁，具有真实的金属大热惯性。
 * - 撞击闪光（ImpactFlash）与基础热模型严格解耦，不永久污染基础温度。
 */
struct MetalThermalConfig {
    float ambientTemp;       // 环境底温 [0..0.1]
    float heatingRate;       // 炉火加热系数 (1/s)
    float coolingRate;       // 环境散热系数 (1/s)
    float conductionRate;    // 相邻区段热传导系数 (1/s)
    float initialTemp;       // 进入场景时的初始温度 [0..1]

    static MetalThermalConfig makeDefault() {
        MetalThermalConfig cfg{};
        cfg.ambientTemp    = 0.05f;
        cfg.heatingRate    = 0.145f; // ~10..15s 从冷态逐步烧至炽热橙红
        cfg.coolingRate    = 0.068f; // 炉火减弱时平稳自然冷却
        cfg.conductionRate = 0.24f;  // 区域间平滑热传导，消除色块边界
        cfg.initialTemp    = 0.18f;  // 初始带轻微余温，随后受炉火逐渐烧红
        return cfg;
    }
};

class MetalThermalModel {
public:
    static constexpr size_t kZoneCount = 9;

    MetalThermalModel();

    void reset(const MetalThermalConfig& cfg = MetalThermalConfig::makeDefault());

    /**
     * @brief 推进金属热演化（基于 deltaTime，自带钳位与平滑防抖）
     * @param dtSec        帧时间间隔（秒）
     * @param rawHeatInput 来自炉火/炭床的归一化热输入 [0.0..1.0]
     * @param tiltBiasX    来自共享 EnvironmentInput 的轻微横向倾角 [-1.0..+1.0]
     */
    void update(float dtSec, float rawHeatInput, float tiltBiasX);

    /**
     * @brief 触发撞击局部热亮度反馈（独立短时视觉效果，不改写基础温度）
     * @param uHit     撞击位置归一化横向坐标 [0.0..1.0]
     * @param strength 撞击力度 [0.0..1.0]
     */
    void triggerImpactFlash(float uHit, float strength);

    /**
     * @brief 连续采样工件任意位置的真实基础温度（线性插值 + 上下表面梯度）
     * @param u 横向位置 [0.0=左端 .. 1.0=右端]
     * @param v 纵向位置 [0.0=顶面 .. 1.0=接触炽热砧面/底缘]
     */
    float sampleTemperature(float u, float v = 0.5f) const;

    /**
     * @brief 采样指定横向位置的独立撞击视觉提亮权重 [0.0..1.0]
     */
    float sampleImpactFlashAt(float u) const;

    inline float coreTemperature() const { return zoneTemp_[kZoneCount / 2u]; }
    inline float averageTemperature() const { return avgTemp_; }
    inline float smoothedHeatInput() const { return smoothHeatInput_; }
    inline float impactFlashLevel() const { return impactFlash_; }
    inline float impactFlashU() const { return impactU_; }

private:
    MetalThermalConfig cfg_;
    float              zoneTemp_[kZoneCount];
    float              zoneHeatWeight_[kZoneCount];
    float              zoneCoolMul_[kZoneCount];
    float              smoothHeatInput_;
    float              smoothTiltBiasX_;
    float              avgTemp_;

    // 独立短时撞击视觉反馈（绝不写入 zoneTemp_）
    float              impactFlash_;
    float              impactU_;
    float              simAccumSec_;
};

} // namespace scene
