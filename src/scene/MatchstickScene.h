#pragma once
#include <stddef.h>
#include <stdint.h>
#include "BaseScene.h"
#include "../flame/FlameConfig.h"
#include "../atmosphere/IgnitionEffects.h"

namespace scene {

/**
 * @brief Phase 3-A 火柴独立生命周期主状态机（烟雾、火星、火焰、余烬均响应此主状态）
 */
enum class MatchstickState : uint8_t {
    UNLIT         = 0, // 未点燃：完整木杆与火柴头静静停留在黑暗中，等待 BtnA
    IGNITION      = 1, // 引燃中：火柴头亮起并短暂膨胀收缩、引燃闪光、火焰建立
    BURNING       = 2, // 燃烧中：单一分层火焰自然摆动，燃烧前沿沿木杆向下移动并不可逆炭化
    EXTINGUISHING = 3, // 熄灭中：火焰渐缩、停止新火星、开始升起轻柔烟缕、余烬冷却
    SPENT         = 4, // 残骸态：烧黑残骸、烟缕渐散、余烬冷却至全黑；等待 BtnA 平滑过渡到下一根
};

/**
 * @brief 火柴模式可调节配置参数（Phase 3-A / 3-B / 3C-D）
 */
struct MatchstickConfig {
    // 生命周期时长
    uint32_t ignitionDurationMs;      // 引燃阶段时长（ms，默认 780ms）
    uint32_t burnDurationMs;          // 持续燃烧总时长（ms，默认 26000ms）
    uint32_t extinguishDurationMs;    // 火焰自然收缩熄灭时长（ms，默认 2300ms）
    uint32_t spentCoolDurationMs;     // 残骸余烬冷却至全黑时长（ms，默认 7500ms）
    uint32_t reigniteTransMs;         // Spent -> 新火柴平滑退场/入场过渡时长（ms，默认 560ms）

    // 火焰尺寸与强度（明显小于壁炉火焰）
    float    flameRadiusXCells;       // 单热源横向半径（默认 3.2 格）
    float    flameRadiusYCells;       // 单热源纵向半径（默认 3.5 格）
    uint16_t flamePeakIntensity;      // 稳态热源峰值温度 [0..65535]
    float    emberGlowStrength;       // 余烬发光强度倍率 [0.3..1.4]

    // Phase 3-B 分区渐进炭化与三态余烬参数
    float    preheatRate;             // 预热变暖褐速率（默认 0.80/s）
    float    charRate;                // 不可逆炭化速率（默认 0.58/s）
    float    crackGrowRate;           // 细微裂纹形成速率（默认 0.36/s）
    float    emberCoolRate;           // 余烬冷却基础速率（默认 0.14/s）

    // Phase 3C-D 熄灭后轻烟参数
    uint32_t smokeAfterburnMs;        // 进入 Spent 后继续短暂释放烟缕的时长（ms，默认 3400ms）
    uint32_t smokeSpawnMinMs;         // 烟丝产生最小间隔（ms，默认 130ms）
    uint32_t smokeSpawnMaxMs;         // 烟丝产生最大间隔（ms，默认 260ms）

    static MatchstickConfig makeDefault() {
        MatchstickConfig cfg{};
        cfg.ignitionDurationMs   = 950u;
        cfg.burnDurationMs       = 26000u;
        cfg.extinguishDurationMs = 2300u;
        cfg.spentCoolDurationMs  = 7500u;
        cfg.reigniteTransMs      = 560u;

        cfg.flameRadiusXCells    = 3.2f;
        cfg.flameRadiusYCells    = 3.5f;
        cfg.flamePeakIntensity   = 62000u;
        cfg.emberGlowStrength    = 1.0f;

        cfg.preheatRate          = 0.80f;
        cfg.charRate             = 0.58f;
        cfg.crackGrowRate        = 0.36f;
        cfg.emberCoolRate        = 0.14f;

        cfg.smokeAfterburnMs     = 3400u;
        cfg.smokeSpawnMinMs      = 130u;
        cfg.smokeSpawnMaxMs      = 260u;
        return cfg;
    }
};

/**
 * @brief Phase 3-A / 3-B / 3C-D 竖屏火柴完整场景（135x240，继承 BaseScene）
 *
 * 完整视觉特性：
 * - 火柴头独立燃烧模型（不规则红褐轮廓 -> 引燃高亮微胀收缩 -> 燃烧炭化缩形与橙红裂隙 -> 焦黑残骸）。
 * - 24 区段不可逆渐进炭化木杆、稀疏裂纹与 Active/Fading/Cold 三态余烬。
 * - 复用 FlameEngine（45x80）呈现根部稳固、主体明亮、尖端灵活偶有拉长收缩的火柴尺度火焰。
 * - 熄灭与残骸初期升起克制轻柔的扭曲灰褐烟缕（固定 18 槽），随后完全消散回归黑暗。
 * - Spent 按 BtnA 平滑淡出旧残骸并浮现新火柴再引燃，保留残余烟缕不闪屏。
 */
class MatchstickScene : public BaseScene {
public:
    static constexpr size_t kShaftZones     = 24;
    static constexpr size_t kMaxMicroSparks = 6;
    static constexpr size_t kMaxSmokeWisps  = 18;

    MatchstickScene();

    const char* name() const override { return "MatchstickScene"; }

    void enter(SceneContext& ctx) override;
    void exit(SceneContext& ctx) override;
    void update(SceneContext& ctx, uint32_t dtMs) override;
    void render(SceneContext& ctx) override;
    void onOrientationChanged(SceneContext& ctx, uint16_t width, uint16_t height) override;
    void onBtnAClick(SceneContext& ctx) override;

    inline MatchstickState state() const { return state_; }
    inline float burnProgress() const { return burnProgress_; }
    inline MatchstickConfig& config() { return cfg_; }
    inline const MatchstickConfig& config() const { return cfg_; }

private:
    struct MatchZone {
        float    charProgress;
        float    preheatLevel;
        float    heatLevel;
        float    emberLevel;
        float    crackLevel;
        uint32_t variationSeed;

        float    sideBiasL;
        float    sideBiasR;
        float    emberCoolMul;
        int8_t   crackStartW;
        int8_t   crackAlongLen; // 沿木杆纵向主裂纹长度（3..6px）
        int8_t   crackCrossOff; // 纵向裂纹极轻微横向偏折（-1..+1px）
        int8_t   crackBranch;   // 稀疏分支方向（0=无分支, -1/1=短分支）
        int8_t   emberSpotW;
        uint8_t  hasCrack;
    };

    struct MicroSpark {
        float    x, y;
        float    vx, vy;
        uint16_t lifeMs;
        uint16_t maxLifeMs;
        uint8_t  bright;
        bool     active;
    };

    struct SmokeWisp {
        float    x, y;
        float    vx, vy;
        float    width;
        uint16_t lifeMs;
        uint16_t maxLifeMs;
        uint8_t  baseAlpha;
        uint8_t  driftSeed;
        bool     active;
    };

    // 生命周期与子系统更新
    void createFreshMatch(bool startIgnition, bool preserveSmoke);
    void initShaftZones();
    void updateReigniteTransition(SceneContext& ctx, uint32_t dtMs);
    void extinguishByShake(SceneContext& ctx);
    void updateStateMachine(uint32_t dtMs);
    void updateShaftZones(uint32_t dtMs);
    void updateFlameSimulation(SceneContext& ctx, uint32_t dtMs, float soundAct);
    void updateMicroSparks(uint32_t dtMs);
    void updateSmokeWisps(uint32_t dtMs);

    void computeBurnFrontPos(float& outX, float& outY) const;
    float sampleBendOffsetX(float u) const;
    void sampleZoneState(float u,
                         float& outPreheat,
                         float& outChar,
                         float& outHeat,
                         float& outEmber,
                         float& outBiasL,
                         float& outBiasR) const;

    // 分层绘制
    void drawMatchstickBody(M5Canvas& canvas, float surfaceLight, float visAlpha, float yShiftPx, bool byteSwap) const;
    void drawZoneCracksAndEmbers(M5Canvas& canvas, float dx, float dy, float tx, float ty, float nx, float ny, float visAlpha, float yShiftPx, bool byteSwap) const;
    void drawMatchHead(M5Canvas& canvas, float dx, float dy, float len, float surfaceLight, float visAlpha, float yShiftPx, bool byteSwap) const;
    void drawFlameRootAccent(M5Canvas& canvas, bool byteSwap) const;
    void drawIgnitionFlash(M5Canvas& canvas, bool byteSwap) const;
    void drawSmokeWisps(M5Canvas& canvas, bool byteSwap) const;
    void drawMicroSparks(M5Canvas& canvas) const;
    void renderPixelated(SceneContext& ctx, uint16_t* dstBuf, uint16_t dstW, uint16_t dstH, bool byteSwap);

    void spawnMicroSpark(float cx, float cy, bool ignitionBurst);
    void spawnSmokeWisp(float cx, float cy);
    uint32_t nextRand();
    float    randFloat(float lo, float hi);

    MatchstickConfig   cfg_;
    flame::FlameConfig baseFlameCfg_;
    MatchstickState    state_;

    // 单根火柴独立生命周期
    uint32_t matchId_;
    uint32_t matchSeed_;
    uint32_t stateElapsedMs_;
    float    burnProgress_;
    float    headCharLevel_;
    float    headSwellPx_;      // Ignition 阶段短暂膨胀收缩偏移
    float    headShrinkPx_;     // Burning 阶段炭化缩形量
    float    headHotspotLevel_; // Matchstick Polish A：局部摩擦起火点高温强度 [0..1]
    float    headHeatSpread_;   // Matchstick Polish A：局部高温向药头扩散半径 [0..1.4]
    float    headHotspotU_;     // 固定种子摩擦热点横向局部坐标 [-0.45..+0.45]
    float    headHotspotV_;     // 固定种子摩擦热点纵向局部坐标 [-0.45..+0.15]
    bool     ignitionSparkFired_; // 摩擦阶段克制火星仅触发一次
    float    flameScale_;
    float    ignitionFlash_;
    float    emberHeat_;
    float    glowScale_;
    int32_t  emberBreathPhaseQ8_;
    int32_t  flameDynPhaseQ8_;  // 非周期火焰拉长/收缩动态相位

    // Spent -> 新火柴平滑过渡状态（不闪屏、不双火柴重叠）
    bool     reigniting_;
    bool     reigniteSwapped_;
    uint32_t reigniteElapsedMs_;
    float    matchVisAlpha_;
    float    matchShiftY_;

    // 火柴几何与逐根随机热卷曲参数
    float    topX_, topY_;
    float    botX_, botY_;
    float    stickHalfW_;
    float    bendDirSign_;     // 每根随机向左(-1)或向右(+1)卷曲
    float    bendStrength_;    // 每根随机卷曲幅度倍率 [0.55..1.35]
    float    bendScurveBias_;  // 每根轻微次级扭曲偏置 [-0.22..+0.22]

    // 固定容量数组（零每帧堆分配）
    MatchZone  zones_[kShaftZones];
    MicroSpark sparks_[kMaxMicroSparks];
    SmokeWisp  smoke_[kMaxSmokeWisps];

    // Polish A：共享点燃淡白烟与火焰建立过渡
    atmosphere::IgnitionSmoke      ignitionSmoke_;
    atmosphere::FlameEstablishment flameEstablish_;
    uint32_t                       nextIgnSmokeMs_;

    uint32_t   nextEmberSparkMs_;
    uint32_t   nextSmokeSpawnMs_;
    int32_t    smokeTimePhaseQ8_;
    uint32_t   rngState_;
    bool       hasInitializedMatch_;

    // 实时屏幕重力向量与浮力方向（由 IMU 驱动火焰方向、燃烧速率与烟气）
    float      gravX_;
    float      gravY_;
    float      gravZ_;
    float      buoyX_;
    float      buoyY_;
    float      prevBuoyX_;
    float      tiltWindX_;
    float      burnGravityMul_;
    uint32_t   blowOutAccumMs_;
    uint32_t   strikeCooldownMs_;
};

} // namespace scene
