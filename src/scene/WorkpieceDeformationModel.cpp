#include "WorkpieceDeformationModel.h"
#include <math.h>
#include <string.h>

namespace scene {

namespace {

inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

inline float smoothstep01(float t) {
    t = clampf(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

WorkpieceDeformationModel::WorkpieceDeformationModel()
    : deformation_(0.0f),
      lengthFactor_(1.0f),
      thicknessFactor_(1.0f),
      centerShiftX_(0.0f),
      forgeability_(0.0f),
      totalHammerHits_(0u),
      shapeDirty_(true),
      nextMarkOverwrite_(0u),
      cachedLeftX_(kAnvilCenterX - kBaseHalfLen),
      cachedRightX_(kAnvilCenterX + kBaseHalfLen),
      cachedCenterX_(kAnvilCenterX),
      rngState_(0x5EED6E01u) {
    reset();
}

uint32_t WorkpieceDeformationModel::nextRand() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return x;
}

void WorkpieceDeformationModel::reset() {
    deformation_       = 0.0f;
    lengthFactor_      = 1.0f;
    thicknessFactor_   = 1.0f;
    centerShiftX_      = 0.0f;
    forgeability_      = 0.0f;
    totalHammerHits_   = 0u;
    nextMarkOverwrite_ = 0u;
    memset(marks_, 0, sizeof(marks_));

    for (size_t i = 0; i < kNodeCount; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(kNodeCount - 1u);
        const float endTaper = 1.0f - 0.08f * powf(fabsf(u - 0.5f) * 2.0f, 2.0f);
        nodeThick_[i]     = endTaper;
        nodeEdgeNoise_[i] = (static_cast<float>(static_cast<int32_t>(nextRand() & 0xFFu) - 128) / 128.0f) * 0.25f;
    }

    shapeDirty_ = true;
    rebuildGeometryIfDirty();
}

float WorkpieceDeformationModel::evalForgeability(float temp) {
    // 低温 (<0.22)：几乎不可锻造；中温平滑爬升；高温达到稳定可锻上限
    const float t = clampf(temp, 0.0f, 1.0f);
    if (t < 0.22f) {
        return 0.02f + 0.04f * (t / 0.22f);
    } else if (t < 0.55f) {
        const float s = smoothstep01((t - 0.22f) / 0.33f);
        return lerpf(0.06f, 0.55f, s);
    } else if (t < 0.85f) {
        const float s = smoothstep01((t - 0.55f) / 0.30f);
        return lerpf(0.55f, 0.94f, s);
    } else {
        const float s = smoothstep01((t - 0.85f) / 0.15f);
        return lerpf(0.94f, 1.0f, s);
    }
}

float WorkpieceDeformationModel::worldXToU(float worldX) const {
    const float span = (cachedRightX_ > cachedLeftX_) ? (cachedRightX_ - cachedLeftX_) : 1.0f;
    return clampf((worldX - cachedLeftX_) / span, 0.0f, 1.0f);
}

void WorkpieceDeformationModel::applyImpact(float worldHitX, float localTemp, float hitPower) {
    const float power = clampf(hitPower, 0.2f, 1.0f);
    forgeability_ = evalForgeability(localTemp);

    const float uHit = worldXToU(worldHitX);
    if (totalHammerHits_ < 60000u) {
        ++totalHammerHits_;
    }

    // 低温时基本不产生永久塑性形变与明显锤痕
    if (forgeability_ <= 0.09f) {
        return;
    }

    // 计算本次有效塑性形变量（随已达到的形变自动衰减，绝不无限压扁）
    const float headroom = clampf(1.0f - deformation_, 0.06f, 1.0f);
    const float plasticAmt = forgeability_ * power * 0.072f * headroom;

    // 1. 局部空间压薄（高斯衰减）+ 邻域材料挤出延展
    float nextThick[kNodeCount];
    float thickSum = 0.0f;
    for (size_t i = 0; i < kNodeCount; ++i) {
        const float u    = static_cast<float>(i) / static_cast<float>(kNodeCount - 1u);
        const float dist = fabsf(u - uHit) / 0.26f;
        const float wHit = (dist < 1.0f) ? (1.0f - dist * dist) : 0.0f;

        // 局部压薄量受当前节点厚度下限 (0.48) 约束，避免压成零厚度或面团
        const float cur = nodeThick_[i];
        const float localDrop = plasticAmt * 1.18f * wHit * clampf((cur - 0.48f) / 0.52f, 0.0f, 1.0f);
        nextThick[i] = clampf(cur - localDrop, 0.48f, 1.02f);
    }

    // 轻量邻域平滑，避免局部锤击造成明显折线断层
    for (size_t i = 0; i < kNodeCount; ++i) {
        const float l = (i > 0u) ? nextThick[i - 1u] : nextThick[i];
        const float r = (i + 1u < kNodeCount) ? nextThick[i + 1u] : nextThick[i];
        nodeThick_[i] = clampf(nextThick[i] * 0.86f + (l + r) * 0.07f, 0.48f, 1.02f);
        thickSum += nodeThick_[i];
    }

    // 2. 更新全局厚度、长度延展倍率与偏心延展（始终限制在铁砧支撑范围内）
    thicknessFactor_ = clampf(thickSum / static_cast<float>(kNodeCount), 0.54f, 1.0f);
    const float targetDeform = clampf((1.0f - thicknessFactor_) / 0.42f, 0.0f, 1.0f);
    deformation_  = clampf(lerpf(deformation_, targetDeform, 0.65f) + plasticAmt * 0.35f, 0.0f, 1.0f);
    lengthFactor_ = clampf(1.0f + deformation_ * 0.78f, 1.0f, 1.78f);

    // 打左端略向左延展，打右端略向右延展，整体仍稳固落在铁砧平砧面上
    const float biasDir = (uHit - 0.5f) * 2.0f; // [-1..+1]
    centerShiftX_ = clampf(centerShiftX_ + biasDir * plasticAmt * 6.5f, -5.0f, 5.0f);

    // 3. 记录永久锤痕
    addOrMergeHammerMark(uHit, forgeability_, power);

    shapeDirty_ = true;
    rebuildGeometryIfDirty();
}

void WorkpieceDeformationModel::addOrMergeHammerMark(float uHit, float forgeability, float hitPower) {
    if (forgeability < 0.14f) {
        return; // 低温基本不留永久锤痕
    }

    const float depth = clampf(0.45f + forgeability * hitPower * 0.95f, 0.35f, 1.45f);
    const float width = clampf(0.055f + (1.0f - deformation_) * 0.025f, 0.045f, 0.09f);

    // 优先合并邻近已有的锤痕，防止密集叠加成黑块
    for (size_t i = 0; i < kMaxMarks; ++i) {
        HammerMark& m = marks_[i];
        if (!m.active) continue;
        if (fabsf(m.uLocal - uHit) < 0.055f) {
            m.uLocal   = lerpf(m.uLocal, uHit, 0.45f);
            m.depthPx  = clampf(lerpf(m.depthPx, depth, 0.55f) + 0.12f, 0.35f, 1.55f);
            m.strength = clampf(lerpf(m.strength, forgeability, 0.5f), 0.15f, 1.0f);
            return;
        }
    }

    // 寻找空槽位
    size_t slot = kMaxMarks;
    for (size_t i = 0; i < kMaxMarks; ++i) {
        if (!marks_[i].active) {
            slot = i;
            break;
        }
    }
    if (slot >= kMaxMarks) {
        slot = nextMarkOverwrite_;
        nextMarkOverwrite_ = (nextMarkOverwrite_ + 1u) % kMaxMarks;
    }

    HammerMark& m = marks_[slot];
    m.uLocal   = clampf(uHit, 0.04f, 0.96f);
    m.widthU   = width;
    m.depthPx  = depth;
    m.dir      = ((nextRand() & 1u) != 0u) ? 1 : -1;
    m.strength = forgeability;
    m.seed     = nextRand();
    m.active   = true;
}

void WorkpieceDeformationModel::rebuildGeometryIfDirty() {
    if (!shapeDirty_) {
        return;
    }
    shapeDirty_ = false;

    const float halfLen = clampf(kBaseHalfLen * lengthFactor_, 20.0f, 39.5f);
    cachedCenterX_ = clampf(kAnvilCenterX + centerShiftX_, 115.0f, 129.0f);
    // 严格钳位在铁砧有效平砧面 (x=82..166) 内
    cachedLeftX_   = clampf(cachedCenterX_ - halfLen, 82.0f, 114.0f);
    cachedRightX_  = clampf(cachedCenterX_ + halfLen, 130.0f, 166.0f);
}

float WorkpieceDeformationModel::sampleLocalThicknessAtU(float u) const {
    const float pos = clampf(u, 0.0f, 1.0f) * static_cast<float>(kNodeCount - 1u);
    const size_t i0 = static_cast<size_t>(pos);
    const size_t i1 = (i0 + 1u < kNodeCount) ? (i0 + 1u) : i0;
    const float  f  = pos - static_cast<float>(i0);

    const float thickNorm = lerpf(nodeThick_[i0], nodeThick_[i1], f);
    const float noisePx   = lerpf(nodeEdgeNoise_[i0], nodeEdgeNoise_[i1], f) * (1.0f - deformation_ * 0.45f);
    return clampf(kBaseThickPx * thickNorm + noisePx, 3.8f, 9.2f);
}

void WorkpieceDeformationModel::sampleHammerMarkEffectAtU(float u, float& outIndentPx, float& outShadeDelta) const {
    float indent = 0.0f;
    float shade  = 0.0f;

    for (size_t i = 0; i < kMaxMarks; ++i) {
        const HammerMark& m = marks_[i];
        if (!m.active) continue;

        const float d = (u - m.uLocal) / m.widthU;
        const float ad = fabsf(d);
        if (ad < 1.0f) {
            // 凹陷谷底微暗，略带方向微偏
            const float w = (1.0f - d * d);
            indent += m.depthPx * w * 0.65f;
            shade  -= (0.09f + m.strength * 0.06f) * w;
        } else if (ad < 1.45f) {
            // 凹痕边缘轻微金属挤出隆起亮边
            const float rimT = 1.0f - (ad - 1.0f) / 0.45f;
            indent -= m.depthPx * 0.14f * rimT;
            shade  += 0.055f * rimT * m.strength;
        }
    }

    outIndentPx   = clampf(indent, -0.4f, 1.8f);
    outShadeDelta = clampf(shade, -0.22f, 0.14f);
}

float WorkpieceDeformationModel::sampleTopYAtX(float worldX) const {
    const float u = worldXToU(worldX);
    const float thickPx = sampleLocalThicknessAtU(u);
    float markIndent = 0.0f, markShade = 0.0f;
    sampleHammerMarkEffectAtU(u, markIndent, markShade);
    return kAnvilFaceY - clampf(thickPx - markIndent * 0.65f, 3.2f, 9.2f);
}

} // namespace scene
