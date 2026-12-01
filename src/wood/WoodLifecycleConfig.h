#pragma once
#include <stddef.h>
#include <stdint.h>

namespace wood {

static constexpr size_t MAX_WOOD_LOGS        = 8;  // Phase 2G-A 固定容量木柴池（8 根，零堆分配）
static constexpr size_t SEGMENTS_PER_LOG     = 3;  // 每根木柴 3 个独立生命周期分段
static constexpr size_t LOG_THERMAL_SAMPLES  = 9;  // Phase 2G-C 每根木柴 9 个沿轴向空间受热采样点（每段 3 点）
static constexpr size_t LOG_CHAR_ZONES       = 16; // Fireplace Polish B 每根木柴 16 个固定容量精细燃烧分区（零堆分配）
static constexpr size_t MAX_THERMAL_SOURCES  = 8;  // Phase 2G-C 空间热场固定热源上限（5 火焰热源 + 3 余烬床辐射区）
static constexpr size_t LOG_PROFILE_POINTS   = 7;  // 沿木柴长度 7 个预计算轮廓采样点（2 段/分段）
static constexpr size_t LOG_MAX_KNOTS      = 2;  // 每根木柴最多 2 个天然木节
static constexpr size_t LOG_GRAIN_LINES    = 3;  // 每根木柴 3 条适度木纹线
static constexpr size_t MAX_FRAGMENTS      = 12; // 断裂炭块固定池上限
static constexpr size_t MAX_ASH_PARTICLES  = 24; // 灰烬脱落碎屑固定池上限
static constexpr size_t EMBER_BED_COLS     = 24; // 低分辨率余烬/灰烬床列数

/**
 * @brief 木柴分段状态（Phase 2F-C）
 */
enum class SegmentState : uint8_t {
    INTACT    = 0, // 正常完整
    CRACKING  = 1, // 脆弱开裂警告期
    FRACTURED = 2, // 已断裂脱离
};

/**
 * @brief 木柴实体统一 6 态生命周期（Phase 2G-C）
 */
enum class LogLifecycleState : uint8_t {
    FRESH         = 0, // Fresh Wood：新鲜木柴，保留原始木纹与树皮
    HEATING       = 1, // Heating：升温干燥，颜色轻微加深预热
    CHARRING      = 2, // Charring：不可逆炭化，表面不规则黑化与裂纹生长
    ACTIVE_EMBER  = 3, // Active Ember：活跃余烬，裂纹内部橙红发光
    FADING_EMBER  = 4, // Fading Ember：余烬衰减，向暗红与黑色过渡
    COLD_CHARCOAL = 5, // Cold Charcoal / Ash：冷却炭块与灰烬，不再主动发光
};

/**
 * @brief 木柴几何形态种类（丰富添柴视觉与碰撞重量差异）
 */
enum class FirewoodShape : uint8_t {
    ROUND_LOG     = 0, // 经典圆木（中长、适中重量）
    SPLIT_HALF    = 1, // 劈开的半圆/楔形柴（一侧露浅色亮木芯、一侧粗糙树皮、棱角鲜明）
    THICK_CHUNK   = 2, // 粗短重木墩/劈块（短粗沉重，砸击柴堆冲击力与火花最强）
    SLIM_KINDLING = 3, // 细长微弯树枝/引火柴（轻盈灵动、易弹滚、引燃炭化更快）
};

/**
 * @brief Phase 2G-A 木柴程序化外观与随机性边界配置（有上下限，避免极端失真）
 */
struct FirewoodAppearanceConfig {
    float lengthJitterRatio;  // 长度随机起伏比例（默认 ±8%）
    float radiusJitterRatio;  // 半径随机起伏比例（默认 ±12%）
    float maxCurvaturePx;     // 最大轻微弯曲像素（默认 2.2px）
    float maxTaperRatio;      // 两端最大粗细差异比例（默认 0.18）
    float maxRoughnessPx;     // 表面最大自然凹凸像素（默认 1.15px）

    static FirewoodAppearanceConfig makeDefault() {
        FirewoodAppearanceConfig cfg{};
        cfg.lengthJitterRatio = 0.08f;
        cfg.radiusJitterRatio = 0.12f;
        cfg.maxCurvaturePx    = 2.2f;
        cfg.maxTaperRatio     = 0.18f;
        cfg.maxRoughnessPx    = 1.15f;
        return cfg;
    }
};

/**
 * @brief 阶段 2F/2G 全局可调生命周期参数
 */
struct WoodLifecycleConfig {
    // 2F-A 渐进炭化速度（每秒增量，基于 deltaTime）
    float charRateGentle;
    float charRateRoaring;
    float charRateEmber;

    // 2F-B 灰烬覆盖与脱落
    float ashFormRate;
    uint32_t ashFlakeMinMs;
    uint32_t ashFlakeMaxMs;
    float maxAshHeightPx;

    // 2F-C 结构完整度与断裂
    float integrityDecayRate;
    float crackWarnThreshold;
    float fractureThreshold;
    float crackingDurationSec;

    // 2F-D 余烬床与炭块冷却
    float fragmentCoolRate;
    float emberCoolRate;

    // 2F-E 时间倍率
    float timeScale;

    // 2G-A 程序化外观参数
    FirewoodAppearanceConfig appearance;

    // 2G-B 柴堆动力学参数
    float    gravityPxPerSec2;
    float    fixedStepSec;
    float    maxFrameDtSec;
    uint8_t  maxSubSteps;
    uint8_t  solverIterations;
    float    restitution;
    float    linearDamping;
    float    angularDamping;
    float    maxLinearSpeed;
    float    maxAngularSpeed;
    float    floorY;
    float    leftWallX;
    float    rightWallX;

    // 2G-C 空间受热与生命周期演化参数
    float    thermalUpdateHz;      // 空间受热采样更新频率（默认 15 Hz）
    float    tempHeatTauSec;       // 升温时间常数（秒，新柴逐渐升温不瞬时炭化）
    float    tempCoolTauSec;       // 降温时间常数（秒，远离热源/被遮挡缓慢冷却）
    float    charTempThreshold;    // 触发不可逆炭化的局部温度阈值 [0..1]
    float    emberTempThreshold;   // 维持活跃余烬发光的局部温度阈值 [0..1]
    float    occlusionFactor;      // 单根遮挡木柴的受热衰减系数（默认 0.58）

    // 2G-D 动态燃料供给与消耗参数
    float    fuelUpdateHz;         // 燃料供给模型更新频率（默认 15 Hz）
    float    baseFuelBurnRate;     // 基础单根木柴燃料消耗速率（每秒，1x 自然尺度）
    float    fuelHalfSatBurn;      // 总燃烧贡献非线性归一化半饱和常数
    float    fuelRefPotential;     // 潜在燃料储备归一化参考容量
    float    fuelRiseTauSec;       // 火焰目标强度上升平滑时间常数（秒，新柴渐增）
    float    fuelFallTauSec;       // 火焰目标强度下降平滑时间常数（秒，自然衰减）

    static WoodLifecycleConfig makeDefault() {
        WoodLifecycleConfig cfg{};
        cfg.charRateGentle      = 0.0022f;
        cfg.charRateRoaring     = 0.0075f;
        cfg.charRateEmber       = 0.0006f;

        cfg.ashFormRate         = 0.0038f;
        cfg.ashFlakeMinMs       = 900u;
        cfg.ashFlakeMaxMs       = 2600u;
        cfg.maxAshHeightPx      = 11.0f;

        cfg.integrityDecayRate  = 0.0030f;
        cfg.crackWarnThreshold  = 0.36f;
        cfg.fractureThreshold   = 0.14f;
        cfg.crackingDurationSec = 2.6f;

        cfg.fragmentCoolRate    = 0.012f;
        cfg.emberCoolRate       = 0.008f;

        cfg.timeScale           = 1.0f;
        cfg.appearance          = FirewoodAppearanceConfig::makeDefault();

        cfg.gravityPxPerSec2    = 480.0f;
        cfg.fixedStepSec        = 1.0f / 60.0f;
        cfg.maxFrameDtSec       = 0.05f;
        cfg.maxSubSteps         = 3u;
        cfg.solverIterations    = 5u;
        cfg.restitution         = 0.08f;
        cfg.linearDamping       = 0.996f;
        cfg.angularDamping      = 0.94f;
        cfg.maxLinearSpeed      = 280.0f;
        cfg.maxAngularSpeed     = 3.4f;
        cfg.floorY              = 130.0f;
        cfg.leftWallX           = 12.0f;
        cfg.rightWallX          = 228.0f;

        cfg.thermalUpdateHz     = 15.0f;
        cfg.tempHeatTauSec      = 3.8f;
        cfg.tempCoolTauSec      = 6.5f;
        cfg.charTempThreshold   = 0.34f;
        cfg.emberTempThreshold  = 0.30f;
        cfg.occlusionFactor     = 0.58f;

        cfg.fuelUpdateHz        = 15.0f;
        cfg.baseFuelBurnRate    = 0.0014f;
        cfg.fuelHalfSatBurn     = 0.65f;
        cfg.fuelRefPotential    = 5.2f;
        cfg.fuelRiseTauSec      = 2.2f;
        cfg.fuelFallTauSec      = 3.2f;
        return cfg;
    }
};

/**
 * @brief 单根木柴的一个独立几何段（整合 2F-A 炭化 + 2F-B 灰烬 + 2F-C 结构完整度）
 */
struct WoodSegment {
    float        charLevel;     // 不可逆炭化进度 [0..1]
    float        preheatLevel;  // 不可逆预热干燥变暗 [0..1]（Heating 阶段表现）
    float        localTemp;     // 动态局部温度 [0..1]（随位置、遮挡与模式升降）
    float        heatFlux;      // 当前空间热流输入（经暴露与遮挡调制）
    float        exposure;      // 当前暴露系数 [0.22..1.0]
    float        facingBias;    // 迎火侧受热偏置 [-1..+1]（+1 顶部迎火，-1 底部迎余烬）
    float        crackLevel;
    float        coreGlow;
    float        burnExposure;

    float        ashCoverage;
    float        ashThickness;
    float        ashAdhesion;

    float        integrity;
    float        weakness;
    float        heatWeight;
    float        crackTimerSec;
    float        microDropPx;
    SegmentState state;

    uint8_t      seed;
    int8_t       crackOffsetY;
    int8_t       knotOffset;
};

/**
 * @brief 独立木柴实体模型（FirewoodEntity / WoodLog 统一结构，兼容 Phase 2F 并预留 2G-B 物理字段）
 */
struct WoodLog {
    // 1. 基础属性
    uint32_t      id;
    bool          active;
    bool          isBackLayer;
    uint8_t       region;         // 0=Left, 1=Center, 2=Right
    FirewoodShape shape;          // 木柴形态（圆木 / 劈柴 / 粗短木墩 / 细枝）
    uint8_t       splitSide;      // 劈柴亮木芯朝向（0=上侧露木芯，1=下侧露木芯）
    uint32_t      variationSeed;  // 固定外观主随机种子

    // 中心与极坐标几何（与端点同步维护）
    float       x, y;           // 木柴中心位置
    float       length;         // 木柴长度
    float       radius;         // 基础半径
    float       angle;          // 旋转角度（弧度）

    // 兼容 Phase 2F 端点几何
    float       x0, y0, r0;
    float       x1, y1, r1;
    float       settleOffsetY;
    float       targetSettleY;

    // 2. 程序化几何属性（初始化时生成并保存，绝不逐帧重算）
    uint32_t    profileSeed;
    uint32_t    endShapeSeed;
    float       curvature;        // 轻微弯曲量（像素）
    float       taper;            // 两端粗细差异（-0.18..+0.18）
    float       surfaceRoughness; // 表面不规则粗糙度
    int8_t      visibleEnd;       // -1=左端面可见，+1=右端面可见，0=隐藏

    // 预计算沿木柴长度的 7 采样点不规则轮廓（局部坐标系）
    float       topRadius[LOG_PROFILE_POINTS];
    float       botRadius[LOG_PROFILE_POINTS];
    float       bendOffset[LOG_PROFILE_POINTS];

    // 3. 外观纹理属性（固定种子派生）
    uint8_t     woodTone;         // 基础木材色调
    int8_t      barkVariation;    // 树皮深浅暖冷差异
    uint32_t    grainSeed;
    uint32_t    knotSeed;
    uint32_t    defectSeed;

    // 预计算木纹、木节与树皮剥落天然缺陷
    float       grainV[LOG_GRAIN_LINES];      // 木纹在局部法向的位置 [-0.75..+0.75]
    int8_t      grainSkew[LOG_GRAIN_LINES];   // 木纹不完全平行的微偏斜
    uint8_t     knotCount;
    float       knotU[LOG_MAX_KNOTS];         // 木节沿长度位置 [0.15..0.85]
    float       knotV[LOG_MAX_KNOTS];         // 木节法向位置 [-0.5..+0.5]
    uint8_t     knotRadius[LOG_MAX_KNOTS];
    bool        hasDefect;                    // 少量树皮剥落/颜色变化区
    float       defectU;
    float       defectV;
    uint8_t     defectRx;

    // 4. 生命周期与燃料供给汇总属性（与 segs[] 同步；remainingFuel 由 FuelSupplyModel 单调消耗）
    float             temperature;
    float             preheatProgress;
    float             charProgress;
    float             emberLevel;
    float             remainingFuel;        // 单调递减剩余燃料储备 [0..1]
    float             fuelPotential;        // 潜在燃料储备 = volumeFactor * remainingFuel
    float             burningContribution;  // 当前实际参与燃烧的燃料贡献
    float             crackLevel;
    float             ashCoverage;
    LogLifecycleState lifecycleState;

    // 2G-C 沿木柴轴向 9 个空间采样点的平滑局部热量 [0..1]（供非均匀视觉与诊断）
    float             sampleHeat[LOG_THERMAL_SAMPLES];

    // Fireplace Polish B：16 个固定容量局部燃烧分区（精细不规则烘烤/炭化前沿与独立局部红热余烬）
    float             zonePreheat[LOG_CHAR_ZONES]; // 不可逆局部烘烤进度 [0..1]
    float             zoneChar[LOG_CHAR_ZONES];    // 不可逆局部炭化进度 [0..1]（单调递增）
    float             zoneEmber[LOG_CHAR_ZONES];   // 动态局部红热余烬强度 [0..1]（独立于炭化，可衰减与重燃）

    // 5. Phase 2G-B 物理属性预留（本阶段不做物理碰撞更新）
    float       vx;
    float       vy;
    float       angularVelocity;
    float       mass;
    float       friction;
    float       stability;

    // 现有添柴落入动画与 Phase 2F 分段数组
    float       dropProgress;
    float       dropStartY;
    bool        dropping;
    bool        landedEventFired;
    float       charSpeedMul;
    uint8_t     woodToneShift;
    uint32_t    rngSeed;

    WoodSegment segs[SEGMENTS_PER_LOG];
};

using FirewoodEntity = WoodLog;

/**
 * @brief 区域火焰热量（左/中/右 [0..255]，由 FireplaceScene 提供）
 */
struct RegionalHeat {
    uint8_t leftQ8;
    uint8_t centerQ8;
    uint8_t rightQ8;
};

/**
 * @brief Phase 2G-C 解析热源描述符（屏幕坐标系，与视觉火焰像素完全解耦）
 */
struct ThermalHeatSource {
    float x;        // 屏幕空间 X（0..240）
    float y;        // 屏幕空间 Y（0..135）
    float radiusX;  // 横向有效热辐射半径（像素）
    float radiusY;  // 纵向有效热辐射半径（像素）
    float strength; // 归一化热源强度 [0..1.5]
};

/**
 * @brief 固定容量空间热源集合（供 FirewoodThermalSystem 采样）
 */
struct ThermalSourceSet {
    ThermalHeatSource sources[MAX_THERMAL_SOURCES];
    size_t            count;
};

/**
 * @brief Phase 2G-E 统一性能与状态观测指标（供可选串口调试输出，绝不绘制到屏幕）
 */
struct WoodSystemMetrics {
    uint8_t  activeLogs;
    uint32_t dynamicsUs;
    uint32_t thermalUs;
    uint32_t fuelUs;
    uint32_t lifecycleUs;
    float    totalPotentialFuel;
    float    totalBurningFuel;
    float    burningIntensity;
};

} // namespace wood
