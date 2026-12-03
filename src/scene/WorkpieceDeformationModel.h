#pragma once
#include <stddef.h>
#include <stdint.h>

namespace scene {

/**
 * @brief 永久锤痕实体（使用归一化局部坐标 uLocal，随工件延展同步移动）
 */
struct HammerMark {
    float    uLocal;    // 工件局部横向归一化位置 [0.0..1.0]
    float    widthU;    // 锤痕归一化半宽
    float    depthPx;   // 凹陷深度（像素）
    int8_t   dir;       // 轻微不对称斜向 (-1 / +1)
    float    strength;  // 产生时的形变强度 [0..1]
    uint32_t seed;
    bool     active;
};

/**
 * @brief Phase 6E 工件塑性形变与长期锻造演化模型（固定容量，零动态堆分配）
 */
class WorkpieceDeformationModel {
public:
    static constexpr size_t kNodeCount    = 13;
    static constexpr size_t kMaxMarks     = 20;
    static constexpr float  kAnvilCenterX = 122.0f;
    static constexpr float  kAnvilFaceY   = 94.0f;
    static constexpr float  kBaseHalfLen  = 22.0f; // 初始短粗铁坯半长（总长 44px）
    static constexpr float  kBaseThickPx  = 8.4f;  // 初始短粗铁坯厚度（8.4px）

    WorkpieceDeformationModel();

    void reset();

    /**
     * @brief 计算给定归一化温度对应的平滑可锻造程度 [0.0..1.0]
     */
    static float evalForgeability(float temp);

    /**
     * @brief 仅在锤击 IMPACT 事件时触发一次永久塑性形变与锤痕记录
     * @param worldHitX  实际撞击世界 X 坐标
     * @param localTemp  撞击点当前来自 MetalThermalModel 的真实温度 [0..1]
     * @param hitPower   锤击等效强度 [0..1]
     */
    void applyImpact(float worldHitX, float localTemp, float hitPower);

    /**
     * @brief 根据脏标记按需重算缓存几何边界与节点厚度（几何计算与渲染分离）
     */
    void rebuildGeometryIfDirty();

    /**
     * @brief 采样世界坐标 X 对应的工件表面局部状态（供渲染与锤子落点查询）
     */
    float sampleTopYAtX(float worldX) const;
    float sampleLocalThicknessAtU(float u) const;
    void  sampleHammerMarkEffectAtU(float u, float& outIndentPx, float& outShadeDelta) const;
    float worldXToU(float worldX) const;

    inline float    leftX() const { return cachedLeftX_; }
    inline float    rightX() const { return cachedRightX_; }
    inline float    centerX() const { return cachedCenterX_; }
    inline float    deformation() const { return deformation_; }
    inline float    lengthFactor() const { return lengthFactor_; }
    inline float    thicknessFactor() const { return thicknessFactor_; }
    inline float    lastForgeability() const { return forgeability_; }
    inline uint16_t totalHammerHits() const { return totalHammerHits_; }

private:
    void addOrMergeHammerMark(float uHit, float forgeability, float hitPower);
    uint32_t nextRand();

    // 全局形变参数
    float    deformation_;      // 累计形变程度 [0.0..1.0]
    float    lengthFactor_;     // 长度倍率 [1.0..1.80]
    float    thicknessFactor_;  // 全局平均厚度倍率 [0.54..1.0]
    float    centerShiftX_;     // 因偏心锤击导致的轻微质心偏移（严格限制在铁砧内）
    float    forgeability_;     // 最近一次撞击计算的可锻造度 [0..1]
    uint16_t totalHammerHits_;
    bool     shapeDirty_;

    // 空间形变节点（固定容量 13 节点）
    float    nodeThick_[kNodeCount];
    float    nodeEdgeNoise_[kNodeCount];

    // 永久锤痕池（固定容量 20 个）
    HammerMark marks_[kMaxMarks];
    size_t     nextMarkOverwrite_;

    // 缓存几何边界（仅在 shapeDirty_ 时更新，Renderer 只读）
    float    cachedLeftX_;
    float    cachedRightX_;
    float    cachedCenterX_;
    uint32_t rngState_;
};

} // namespace scene
