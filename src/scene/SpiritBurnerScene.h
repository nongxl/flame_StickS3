#pragma once
#include <stdint.h>
#include "BaseScene.h"
#include "../flame/FlameConfig.h"
#include "../atmosphere/IgnitionEffects.h"
#include "../wood/SmokeWispSystem.h"

namespace scene {

enum class SpiritState : uint8_t {
    CAPPED             = 0, // 合盖熄灭：玻璃灯帽严密扣在灯芯座上
    OPENING            = 1, // 开盖动画：灯帽沿优雅弧线抬起移开
    UNCAP_IDLE         = 2, // 已开盖未点燃：等待按 BtnA 点燃
    IGNITION           = 3, // 点燃过渡：蓝焰建立
    BURNING            = 4, // 正常燃烧
    CAPPING_EXTINGUISH = 5, // 盖帽熄灭：灯帽回落扣合，蓝焰迅速闷灭
    EXTINGUISHING      = 6, // 燃料耗尽自然熄灭（开盖状态）
};

/**
 * @brief Phase 6B 实验室酒精灯原型（135x240 竖屏，继承 BaseScene）
 *
 * 视觉主体：宽底玻璃酒精瓶 + 透明浅青酒精液面 + 瓶内垂落白棉芯 + 陶瓷灯芯座 + 清澈蓝色/蓝紫/浅青火焰。
 * BtnA：开启 / 关闭酒精灯（开启执行点燃过渡，关闭自然缩小熄灭）。
 */
class SpiritBurnerScene : public BaseScene {
public:
    SpiritBurnerScene();

    const char* name() const override { return "SpiritBurnerScene"; }

    void enter(SceneContext& ctx) override;
    void exit(SceneContext& ctx) override;
    void update(SceneContext& ctx, uint32_t dtMs) override;
    void render(SceneContext& ctx) override;
    void onOrientationChanged(SceneContext& ctx, uint16_t width, uint16_t height) override;
    void onBtnAClick(SceneContext& ctx) override;
    void onBtnBHold(SceneContext& ctx) override;

private:
    static constexpr size_t kVolumeLutSize = 32;
    static constexpr size_t kWickRopeSegs  = 20;

    struct SpiritWickState {
        float    wetness;                    // 露出区浸润度 [0..1]
        float    dryProgress;                // 露出区干燥进度 [0..1]（独立于炭化）
        float    charProgress;               // 顶端不可逆炭化程度 [0..1]（单调递增）
        float    curlAmount;                 // 顶端卷曲偏移 [-1..+1]（带慢速惯性）
        float    wickExposure;               // 露出灯芯座上方的棉芯长度（px）
        uint32_t fiberSeed;                  // 固定编织纤维种子
        uint32_t charSeed;                   // 固定炭化斑块种子
        float    ropeSwing;                  // 瓶内棉绳中段强阻尼摆动偏移 [-1..+1]
        float    ropeSwingVel;               // 瓶内棉绳中段摆动速度
        float    ropeTailSwing;              // 瓶内棉绳沉重下垂尾段滞后偏移 [-1..+1]
        float    ropeTailVel;                // 瓶内棉绳尾段摆动速度
        float    segWetness[kWickRopeSegs];  // 瓶内棉绳各段浸润度（跟随动态倾斜液面）
        float    segDry[kWickRopeSegs];      // 瓶内棉绳各段干燥度
    };

    struct SpiritFirelight {
        float intensity; // 平滑后的火焰综合照明强度 [0..1.1]
        float warmth;    // 火焰根部局部微暖系数 [0..1]（熄灭平滑归零）
        float flicker;   // 低频克制微波动 [0.92..1.08]（防止玻璃整体闪烁）
        float dirX;      // 平滑火焰光照水平偏移 [-0.75..+0.75]（过滤 IMU 噪声）
    };

    // 实验室玻璃酒精灯统一几何剖面（供玻璃壁厚、液面、棉芯共享）
    float sampleOuterHalfW(float y) const;
    float sampleInnerHalfW(float y) const;
    float sampleLiquidSurfaceY(float x) const;
    void  sampleRopePoint(float u, float& outX, float& outY) const;
    void  buildVolumeLut();
    float mapVolumeToLevel(float volumeNorm) const;
    void  resetWickState();
    void  updateLiquidDynamics(float realDtSec);
    void  updateWickState(float realDtSec, float lifeDtSec, float swayNorm);
    void  updateFirelightState(float realDtSec, float brightnessFactor, float swayNorm);

    // 按 Phase 6A-Polish D1 统一遮挡顺序绘制：
    // 背景 -> 玻璃内腔折射 -> 瓶内编织棉绳 -> 酒精主体与弯月面（棉绳穿过液面） -> 玻璃内轮廓 -> 玻璃外轮廓/壁厚/高光 -> 扣合瓶口的金属灯芯座与露出棉芯 -> 火焰
    void drawGlassInteriorTint(M5Canvas& canvas, bool byteSwap) const;
    void drawAlcoholLiquid(M5Canvas& canvas, bool byteSwap) const;
    void drawBottleWickRope(M5Canvas& canvas, bool byteSwap) const;
    void drawMetalCollarAndWick(M5Canvas& canvas, bool byteSwap) const;
    void drawGlassInnerWall(M5Canvas& canvas, bool byteSwap) const;
    void drawGlassOuterWallAndHighlights(M5Canvas& canvas, bool byteSwap) const;
    void drawBlueFlameRoot(M5Canvas& canvas, bool byteSwap) const;
    void drawGlassCap(M5Canvas& canvas, bool byteSwap) const;

    flame::FlameConfig             baseFlameCfg_;
    atmosphere::IgnitionSmoke      ignitionSmoke_;
    atmosphere::FlameEstablishment flameEstablish_;
    wood::SmokeWispSystem          afterSmoke_;

    SpiritState     state_;
    uint32_t        stateElapsedMs_;
    uint32_t        nextIgnSmokeMs_;
    float           volumeLut_[kVolumeLutSize]; // 预计算容器截面积累计体积查找表（零动态分配）
    SpiritWickState wick_;                      // Phase 6A-Polish C 棉芯独立状态（零动态分配）
    SpiritFirelight firelight_;                 // Phase 6A-Polish D 共享火焰光照参数（每帧计算一次，Renderer 只读）
    float           alcoholLevel_;              // 剩余酒精燃料体积比例 [0..1]
    float           liquidLevel_;               // 按容器横截面积映射后的归一化液位高度 [0..1]
    float           liquidSurfaceSlope_;        // 当前液面倾斜斜率（经二阶阻尼平滑）
    float           liquidSurfaceVelocity_;     // 液面倾斜角速度（用于阻尼惯性）
    float           meniscusDepth_;             // 弯月面中央相对两侧的高度差（px）
    float           meniscusCurvature_;         // 弯月面边缘上弯曲率幂次
    float           liquidHighlightIntensity_;  // 液面高光强度系数
    float           flameIntensity_;            // 当前蓝焰强度 [0..1.1]
    float           flameSwayNorm_;             // 缓存当前火焰摆动量供 Renderer 只读使用
    float       wickGlow_;       // 关闭后短暂余热
    float       capProgress_;    // 0.0=严密扣合，1.0=完全掀开移出
    bool        capClinkPlayed_; // 盖帽落下碰撞瓶口音效单次触发标记
    float       timeScale_;
    bool        initialized_;
    bool        fastDemo_;

    float       gravX_;
    float       gravY_;
    float       buoyX_;
    float       buoyY_;
    float       prevBuoyX_;
    float       tiltWindX_;
};

} // namespace scene
