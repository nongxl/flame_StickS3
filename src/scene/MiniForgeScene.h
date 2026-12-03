#pragma once
#include <stddef.h>
#include <stdint.h>
#include "BaseScene.h"
#include "FireplaceHeatSources.h"
#include "ForgeFuelModel.h"
#include "MetalThermalModel.h"
#include "WorkpieceDeformationModel.h"
#include "../flame/FlameConfig.h"

namespace scene {

/**
 * @brief 锻造工件独立热态分段
 */
enum class WorkpieceThermalState : uint8_t {
    COLD = 0,
    HEATING,
    HOT,
    VERY_HOT
};

/**
 * @brief 铁砧上的红热金属工件实体
 */
struct ForgeWorkpiece {
    float                 coreTemp;        // 炉火维持的基线核心温度 [0..1]
    float                 localHeatBoost;  // 锤击引发的局部短时升温 [0..0.35]
    float                 impactFlash;     // 锤击瞬间接触点局部提亮 [0..1]
    float                 indentDepth;     // 受锻击后的克制微凹深度 [0..1.8px]
    float                 strikeOffsetX;   // 最近一次撞击的轻微水平偏移（增加自然感）
    uint16_t              strikeCount;     // 累计锻打锤数
    float                 forgeProgress;   // 工件长期演化进度 [0.0=粗糙铁坯 -> 1.0=成型刀坯]
    WorkpieceThermalState thermalState;
};

/**
 * @brief 铁匠铁锤非阻塞状态机（避免与 Arduino FALLING 等宏冲突）
 */
enum class HammerState : uint8_t {
    IDLE = 0,
    WINDUP,
    DOWNSTROKE,
    IMPACT,
    REBOUND,
    RECOVERING
};

/**
 * @brief 铁锤动画与打击状态控制器
 */
struct ForgeHammerController {
    HammerState state;
    uint32_t    stateElapsedMs;
    bool        impactEventPending; // 进入 IMPACT 帧单次置位，供场景消费触发火星/微震
    bool        queuedStrike;       // 锤击期间最多缓冲 1 次下一次锤击请求

    // 当前渲染位姿（由圆弧状态机每帧计算，Renderer 只读）
    float       headX;              // 锤头底面中心 X
    float       headY;              // 锤头底面中心 Y（IMPACT 时精准贴合工件顶面）
    float       angleRad;           // 挥锤圆弧角（弧度，正值=绕右侧枢轴向上抬起）
    float       downstrokeProgress; // DOWNSTROKE 阶段进度 [0..1]，用于绘制高速圆弧速度线
    float       idleBobPhase;       // 待机轻微呼吸相位
};

/**
 * @brief 锤击锻造火星粒子（固定容量数组，零动态分配）
 */
struct ForgeSpark {
    float    x, y;
    float    prevX, prevY;
    float    vx, vy;
    uint32_t lifeMs;
    uint32_t maxLifeMs;
    uint8_t  size;          // 1 或 2 像素核心
    uint8_t  shapeKind;     // 0=紧凑颗粒, 1=运动方向拉长颗粒, 2=轻微不规则颗粒
    float    brightness;    // 初始亮度 [0.55..1.0]
    float    radiusPx;      // 颗粒基础半径 [1.0..2.2]
    float    aspectRatio;   // 拉长比例 [1.15..1.95]
    float    hueShift;      // 个体色彩偏移 [-0.12..+0.12]
    float    coolRateMul;   // 个体冷却速率倍率 [0.82..1.18]
    uint32_t variationSeed;
    bool     highEnergyCore;// 仅少数高能颗粒拥有黄白高温核心
    bool     hasTrail;      // 高速火花带短暂拖尾
    bool     active;
};

/**
 * @brief Phase 6B 微型锻造炉（240x135 横屏，继承 BaseScene）
 *
 * 视觉主体：
 *   - 底部开放式耐火炉膛 + 18 块不规则炽热炭块 + 贴炭低矮紧凑炉火（复用 FlameEngine）
 *   - 上方厚重金属铁砧（砧角 / 平砧面 / 收腰砧身 / 宽厚底座）
 *   - 砧面中央烧红的金属锻造工件（独立热态 + 局部热梯度 + 锤击提亮与微凹反馈）
 *   - 上方铁匠铁锤（BtnA 触发：抬锤蓄力 -> 非线性加速砸落 -> 撞击定格 -> 反弹 -> 复位）
 *   - 锤击瞬间接触点集中迸发的不对称定向锻造火星（固定容量 32 槽位）
 */
class MiniForgeScene : public BaseScene {
public:
    static constexpr size_t kCoalCount      = ForgeFuelModel::kCoalCount;
    static constexpr size_t kMaxForgeSparks = 32;

    MiniForgeScene();

    const char* name() const override { return "MiniForgeScene"; }

    void enter(SceneContext& ctx) override;
    void exit(SceneContext& ctx) override;
    void update(SceneContext& ctx, uint32_t dtMs) override;
    void render(SceneContext& ctx) override;
    void onOrientationChanged(SceneContext& ctx, uint16_t width, uint16_t height) override;
    void onBtnAClick(SceneContext& ctx) override;
    void onBtnBHold(SceneContext& ctx) override;

private:
    void initWorkpiece();
    void initHammer();
    void resetSparks();

    void updateWorkpiece(float dtSec, const ForgeHeatOutput& heatOut, float breathHeatFactor);
    void updateHammer(uint32_t dtMs);
    void triggerHammerImpact(SceneContext& ctx);
    void spawnImpactSparks(float contactX, float contactY);
    void updateSparks(uint32_t dtMs, float dtSec, uint16_t screenW, uint16_t screenH);

    // 只读渲染分层
    void drawForgeTrough(M5Canvas& canvas, float bedGlow) const;
    void drawCoalBed(M5Canvas& canvas) const;
    void drawAnvil(M5Canvas& canvas, float bedGlow, int32_t shakeX, int32_t shakeY) const;
    void drawWorkpiece(M5Canvas& canvas, int32_t shakeX, int32_t shakeY) const;
    void drawImpactLocalGlow(M5Canvas& canvas, int32_t shakeX, int32_t shakeY) const;
    void drawHammer(M5Canvas& canvas, float bedGlow, int32_t shakeX, int32_t shakeY) const;
    void drawForgeSparks(M5Canvas& canvas) const;

    static uint16_t metalTempColor(float temp);
    static uint16_t coalGlowColor(float glow);
    static uint16_t sparkLifeColor(float lifeRatio, float brightness, float hueShift, bool highEnergy);
    static WorkpieceThermalState classifyThermalState(float temp);

    uint32_t nextRand();
    float    randFloat(float lo, float hi);

    flame::FlameConfig    baseFlameCfg_;
    FireplaceHeatSources  heatSources_;
    ForgeFuelModel        fuelModel_;
    ForgeWorkpiece            workpiece_;
    MetalThermalModel         thermalModel_;
    WorkpieceDeformationModel deformModel_;
    ForgeHammerController     hammer_;
    ForgeSpark            sparks_[kMaxForgeSparks];

    float                 bedGlowLevel_;   // 炭床平均亮度（驱动铁砧/锤头底部暖反光）
    float                 shakeTimerSec_;  // 撞击微震剩余时长
    float                 shakeAmpPx_;     // 撞击微震初始振幅（<= 1.5px）
    float                 anvilRecoilY_;   // 铁砧极轻微受击下沉偏移（<= 1.2px）
    float                 impactLightBoost_; // 局部短时照明增幅 [0..0.35]

    uint32_t              rngState_;
    bool                  initialized_;

    // 复用共享 EnvironmentInput 重力/倾角
    float                 gravX_;
    float                 gravY_;
    float                 buoyX_;
    float                 buoyY_;
};

} // namespace scene
