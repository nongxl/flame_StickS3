#pragma once
#include <stddef.h>
#include <stdint.h>

namespace scene {

/**
 * @brief Phase 5 蜡烛独立生命周期状态机（不复用火柴或壁炉状态机）
 */
enum class CandleState : uint8_t {
    UNLIT         = 0, // 未点燃：完整蜡体与干净棉芯，等待点燃
    IGNITION      = 1, // 引燃中：棉芯顶端亮起、小火苗渐次建立、顶部初融
    BURNING       = 2, // 燃烧中：蜡池形成、高度缓降、黏稠蜡液流淌凝固、棉芯炭化卷曲
    EXTINGUISHING = 3, // 熄灭中：火焰渐缩摇曳熄灭、棉芯短暂红热并升起轻烟
    SPENT         = 4, // 燃尽态：保留剩余矮蜡墩、凝固蜡痕与烧黑卷曲棉芯，等待 BtnA 重置
};

/**
 * @brief 蜡烛模式可调参数（时间、蜡量消耗、蜡液与棉芯行为）
 */
struct CandleConfig {
    uint32_t ignitionDurationMs;    // 引燃建立时长（ms，默认 1100ms）
    uint32_t extinguishDurationMs;  // 火焰熄灭时长（ms，默认 2200ms）
    uint32_t smokeAfterburnMs;      // 进入 Spent 后余烟持续时长（ms，默认 3600ms）

    float    initialHeightPx;       // 初始蜡烛高度（px，默认 104）
    float    minRemainingHeightPx;  // 燃尽后保留的矮蜡墩高度（px，默认 18）
    float    candleRadiusPx;        // 圆柱半径（px，默认 19）

    float    baseWaxBurnRate;       // 1x 正常燃烧每分钟消耗蜡量比例（默认 0.14/min ≈ 7 分钟燃尽）
    float    meltPoolGrowRate;      // 蜡池形成速率
    float    dripMinIntervalSec;    // 蜡液生成最小间隔（秒，克制不刷屏）
    float    dripMaxIntervalSec;    // 蜡液生成最大间隔（秒）
    float    timeScale;             // 时间倍率（1x 自然 / 15x 观察演示）

    static CandleConfig makeDefault() {
        CandleConfig cfg{};
        cfg.ignitionDurationMs   = 1100u;
        cfg.extinguishDurationMs = 2200u;
        cfg.smokeAfterburnMs     = 3600u;

        cfg.initialHeightPx      = 104.0f;
        cfg.minRemainingHeightPx = 18.0f;
        cfg.candleRadiusPx       = 19.0f;

        cfg.baseWaxBurnRate      = 0.14f / 60.0f; // 每秒消耗比例
        cfg.meltPoolGrowRate     = 0.055f;
        cfg.dripMinIntervalSec   = 6.5f;
        cfg.dripMaxIntervalSec   = 15.0f;
        cfg.timeScale            = 1.0f;
        return cfg;
    }
};

static constexpr size_t kCandleRimPoints  = 16;
static constexpr size_t kCandleSidePoints = 12;
static constexpr size_t kMaxWaxDrips      = 14;
static constexpr size_t kWaxDripNodes     = 8;

/**
 * @brief Phase 5 Polish C：蜡液三态凝固生命周期
 */
enum class WaxDripState : uint8_t {
    LIQUID     = 0, // 液态：缓慢黏稠流动、表面湿润高光明显
    COOLING    = 1, // 冷却中：流速明显下降、高光减弱、轮廓渐固定
    SOLIDIFIED = 2, // 已凝固：永久锁定在蜡体表面、乳白哑光立体蜡痕
};

/**
 * @brief 独立蜡烛实体模型（严格区分高度、蜡量、蜡池、棉芯炭化与卷曲）
 */
struct CandleEntity {
    CandleState state;

    float    initialHeight;     // 初始高度（px）
    float    remainingHeight;   // 当前剩余高度（px，底部锚定不变，上部缩短）
    float    radius;            // 圆柱半径（px）
    float    centerX;           // 蜡烛中心 X（屏幕坐标）
    float    baseY;             // 蜡烛底部锚点 Y（固定不变）

    float    waxRemaining;      // 剩余可燃蜡量 [0..1]
    float    waxTemperature;    // 顶部蜡体温度 [0..1]
    float    meltPoolLevel;     // 顶部液态蜡池深度/发育度 [0..1]

    float    wickLength;        // 露出棉芯长度（px）
    float    wickCharProgress;  // 棉芯不可逆炭化程度 [0..1]
    float    wickCurl;          // 棉芯卷曲偏移 [-1..+1]（带慢速惯性，绝不随 IMU 抖动）
    float    wickGlow;          // 棉芯顶端暗红余热 [0..1]

    float    burnTime;          // 累计有效燃烧秒数
    float    burnRate;          // 当前实时消耗倍率
    float    flameIntensity;    // 当前火焰强度 [0..1.2]
    float    temperature;       // 当前整体热状态 [0..1]
    float    accumulatedWax;    // 底部凝固积蜡量 [0..1]（有上限不无限增长）

    uint32_t seed;                             // 固定外观随机种子
    float    topLipBulge;                      // 顶部受热微软外膨量 [0..1.8px]
    float    rimNoise[kCandleRimPoints];       // 创建期预计算顶部不规则基础轮廓（绝不逐帧随机）
    float    rimHeight[kCandleRimPoints];      // 顶部 16 点真实剩余高度（px，不可逆从上往下烧蚀演化）
    float    rimMeltDepth[kCandleRimPoints];   // 相对当前最高顶缘的局部融化下陷深度（用于内壁与蜡池着色）
    float    sideWallL[kCandleSidePoints];     // 左侧壁轻微自然凹凸偏移（固定种子，柔和手工蜡柱感）
    float    sideWallR[kCandleSidePoints];     // 右侧壁轻微自然凹凸偏移（固定种子）
};

/**
 * @brief 固定容量黏稠蜡液流痕实体（Liquid -> Cooling -> Solidified，沿蜡体表面路径记录）
 */
struct WaxDrip {
    bool         active;
    uint16_t     id;
    WaxDripState state;
    bool         solidified;        // 兼容标记：凝固后彻底锁定，不再受设备倾斜影响

    float        sideNorm;          // 初始溢出周向位置 [-0.85..+0.85]
    float        startX;            // 溢出起点 X
    float        startY;            // 溢出起点 Y
    float        headX;             // 当前蜡滴头部 X（严格约束在蜡体表面内）
    float        headY;             // 当前蜡滴头部 Y
    float        xOffset;           // 相对起点的横向累积偏移
    float        length;            // 流痕总长度（px）
    float        targetMaxLen;      // 自然停滞最大流长（不同蜡液各异，部分中途凝固）
    float        width;             // 流痕宽度（px，1.5..3.1）
    float        thickness;         // 立体厚度系数 [0.7..1.35]
    float        temp;              // 当前蜡液温度 [0..1]
    float        viscosity;         // 黏稠度因子 [0.75..1.45]
    float        flowProgress;      // 流动进度 [0..1]
    float        solidProgress;     // 凝固进度 [0..1]
    float        flowSpeed;         // 基础黏稠流速（px/s）
    float        dirSmoothX;        // 平滑后的局部横向流动趋势（防止重力方向跳变）
    uint32_t     seed;

    // 固定容量表面弯曲路径节点（记录倾斜变化留下的真实弯曲蜡痕，凝固后永久保持）
    float        pathX[kWaxDripNodes];
    float        pathY[kWaxDripNodes];
    uint8_t      nodeCount;
};

} // namespace scene
