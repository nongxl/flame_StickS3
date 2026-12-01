#pragma once
#include <stddef.h>
#include <stdint.h>
#include <M5GFX.h>

namespace atmosphere {

/**
 * @brief Polish A1：点燃初期淡白烟预设（区分火柴与蜡烛的克制尺度）
 */
enum class IgnitionSmokePreset : uint8_t {
    MATCHSTICK = 0, // 火柴：略明显、集中在火柴头引燃处
    CANDLE     = 1, // 蜡烛：极细微克制、集中在棉芯顶端
};

/**
 * @brief 单个点燃淡白烟粒子（固定容量数组，零动态内存分配）
 */
struct IgnitionSmokeParticle {
    float    x, y;
    float    initX, initY;
    float    vx, vy;
    uint16_t ageMs;
    uint16_t lifetimeMs;
    float    width;
    float    height;
    float    opacity;      // 基础峰值不透明度 [0..1]
    float    expansion;    // 扩散速率（px/s）
    float    rotation;     // 倾斜丝状方向 [-1..+1]
    uint8_t  variationSeed;
    bool     active;
};

/**
 * @brief Polish A1：点燃初期淡白烟表现层（与熄灭烟雾生命周期完全独立）
 *
 * 特点：
 * - 淡白/浅灰白色、低透明度、边缘柔和的不规则斜向细烟丝（绝非规则圆形气泡或浓雾）。
 * - 运动严格复用共享浮力/重力投影方向 (buoyX, buoyY)，绝不直接读取原始 IMU。
 * - 不持续循环产生，停止触发后自然扩散消散；绘制顺序不遮挡火焰主体。
 */
class IgnitionSmoke {
public:
    static constexpr size_t kMaxParticles = 14;

    IgnitionSmoke();

    void reset();

    /**
     * @brief 在指定引燃位置发射一缕淡白烟（按预设控制尺寸与克制透明度）
     */
    void emit(float cx,
              float cy,
              IgnitionSmokePreset preset,
              float buoyX,
              float buoyY,
              float intensityMul = 1.0f);

    /**
     * @brief 推进粒子沿真实浮力方向飘升、柔和湍流扭曲、缓慢扩散与淡出
     */
    void update(uint32_t dtMs, float buoyX, float buoyY, float envDisturb = 0.0f);

    /**
     * @brief 半透明柔边绘制淡白细烟丝（适配 M5Canvas 大端字节序）
     */
    void draw(M5Canvas& canvas, bool byteSwap) const;

    bool hasActiveParticles() const;

private:
    uint32_t nextRand();
    float    randFloat(float lo, float hi);

    static uint16_t alphaBlend565(uint16_t bg, uint8_t r, uint8_t g, uint8_t b, uint8_t alphaQ8, bool swapped);

    IgnitionSmokeParticle particles_[kMaxParticles];
    int32_t               noisePhaseQ8_;
    uint32_t              rngState_;
};

/**
 * @brief Polish A2：火焰建立三阶段状态
 */
enum class EstablishStage : uint8_t {
    IDLE         = 0,
    IGNITION     = 1, // 局部小火苗：体积小、根部亮、顶部短且不稳定
    ESTABLISHING = 2, // 火焰逐渐形成：高度增长、轮廓完整、湍流收敛、光照扩大
    STABLE       = 3, // 稳定燃烧：完全平滑衔接原有正常燃烧参数（全乘数=1.0）
};

/**
 * @brief Polish A2：火焰从诞生到稳定的多维度调制参数
 */
struct FlameEstablishParams {
    EstablishStage stage;
    float          flameHeight;       // 高度倍率 [0.18..1.0]
    float          flameWidth;        // 宽度倍率 [0.25..1.0]
    float          flameIntensity;    // 热源强度倍率 [0.22..1.0]
    float          flameStability;    // 稳定度 [0.0..1.0]（越高越稳）
    float          turbulence;        // 湍流倍率 [1.0..1.55]（初期略高，稳定后归 1.0）
    float          flameTipVariation; // 顶部不稳定微颤幅度 [0.0..0.45]
    float          luminosity;        // 局部根部亮度增益 [0.75..1.18]
};

/**
 * @brief Polish A2：火焰建立过渡控制器（拒绝简单 0->1 线性放大）
 */
class FlameEstablishment {
public:
    FlameEstablishment();

    void reset();

    /**
     * @brief 启动点燃 -> 建立 -> 稳定流程
     * @param ignitionMs     初期局部不稳定小火苗时长（ms）
     * @param establishingMs 火焰成长收敛至稳定态时长（ms）
     */
    void begin(uint32_t ignitionMs, uint32_t establishingMs);

    /**
     * @brief 立即进入稳定态（用于兼容外部直接稳态恢复）
     */
    void forceStable();

    /**
     * @brief 推进火焰建立过渡并生成多维度平滑调制参数
     */
    void update(uint32_t dtMs);

    inline const FlameEstablishParams& params() const { return params_; }
    inline EstablishStage stage() const { return params_.stage; }
    inline bool isEstablishing() const {
        return params_.stage == EstablishStage::IGNITION || params_.stage == EstablishStage::ESTABLISHING;
    }

private:
    FlameEstablishParams params_;
    uint32_t             elapsedMs_;
    uint32_t             ignitionMs_;
    uint32_t             establishingMs_;
    int32_t              flickerPhaseQ8_;
};

} // namespace atmosphere
