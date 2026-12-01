#include "FirewoodRenderer.h"
#include <math.h>

namespace wood {

namespace {

inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return lgfx::color565(r, g, b);
}

} // namespace

uint16_t FirewoodRenderer::lerpRgb565(uint8_t r0, uint8_t g0, uint8_t b0,
                                      uint8_t r1, uint8_t g1, uint8_t b1,
                                      float t) {
    const float k = clampf(t, 0.0f, 1.0f);
    const uint8_t r = static_cast<uint8_t>(static_cast<float>(r0) + (static_cast<float>(r1) - static_cast<float>(r0)) * k);
    const uint8_t g = static_cast<uint8_t>(static_cast<float>(g0) + (static_cast<float>(g1) - static_cast<float>(g0)) * k);
    const uint8_t b = static_cast<uint8_t>(static_cast<float>(b0) + (static_cast<float>(b1) - static_cast<float>(b0)) * k);
    return rgb565(r, g, b);
}

uint16_t FirewoodRenderer::crackGlowColor(float glow) {
    const float g = clampf(glow, 0.0f, 1.0f);
    const uint8_t r  = static_cast<uint8_t>(82.0f + g * 170.0f);
    const uint8_t gr = static_cast<uint8_t>(8.0f + g * g * 102.0f);
    const uint8_t b  = static_cast<uint8_t>(2.0f + g * 14.0f);
    return rgb565(r, gr, b);
}

void FirewoodRenderer::localToScreen(const WoodLog& log,
                                     float dropY,
                                     float cosA, float sinA,
                                     float localX, float localY,
                                     int16_t& outX, int16_t& outY) {
    const float sx = log.x + localX * cosA - localY * sinA;
    const float sy = log.y + log.settleOffsetY + dropY + localX * sinA + localY * cosA;
    outX = static_cast<int16_t>(sx);
    outY = static_cast<int16_t>(sy);
}

void FirewoodRenderer::drawVisibleEndFace(lgfx::LovyanGFX& dst,
                                          const WoodLog& log,
                                          float dropY,
                                          float cosA, float sinA,
                                          float endChar,
                                          float endLightMul) {
    if (log.visibleEnd == 0) {
        return;
    }

    const bool isLeft = (log.visibleEnd < 0);
    const size_t pIdx = isLeft ? 0u : (LOG_PROFILE_POINTS - 1u);
    const float lx    = isLeft ? (-log.length * 0.5f) : (log.length * 0.5f);
    const float ly    = log.bendOffset[pIdx];
    const float rad   = (log.topRadius[pIdx] + log.botRadius[pIdx]) * 0.5f;

    int16_t cx = 0, cy = 0;
    localToScreen(log, dropY, cosA, sinA, lx, ly, cx, cy);

    // 立体透视扁椭圆端面（宽略小于高，呈现斜向截断木柴的真实切面）
    const int16_t rx = static_cast<int16_t>(clampf(rad * 0.62f, 2.5f, 6.0f));
    const int16_t ry = static_cast<int16_t>(clampf(rad * 0.96f, 3.5f, 9.0f));
    const float lMul = clampf(endLightMul, 0.35f, 1.30f);

    // 1. 不规则厚糙树皮外圈（略深于内部切面，随炭化与光照动态变化）
    const uint8_t barkR = static_cast<uint8_t>(clampf((46.0f + static_cast<float>(log.barkVariation)) * lMul, 16.0f, 88.0f));
    const uint8_t barkG = static_cast<uint8_t>(clampf((25.0f + static_cast<float>(log.barkVariation) * 0.5f) * lMul, 10.0f, 52.0f));
    const uint8_t barkB = static_cast<uint8_t>(clampf((14.0f + static_cast<float>(log.barkVariation) * 0.3f) * lMul,  6.0f, 30.0f));
    const uint16_t colOuterBark = lerpRgb565(barkR, barkG, barkB, 14u, 9u, 8u, endChar);

    // 2. 浅色边材（外圈木质）与略深暖色心材（内圈核心）区分，彻底告别单色圆形贴片
    const uint8_t tone = log.woodTone;
    const uint8_t sapR = static_cast<uint8_t>(clampf((116.0f + static_cast<float>(tone)) * lMul, 44.0f, 182.0f));
    const uint8_t sapG = static_cast<uint8_t>(clampf((76.0f  + static_cast<float>(tone) * 0.6f) * lMul, 28.0f, 126.0f));
    const uint8_t sapB = static_cast<uint8_t>(clampf((40.0f  + static_cast<float>(tone) * 0.3f) * lMul, 14.0f, 70.0f));

    const uint8_t heartR = static_cast<uint8_t>(sapR * 78u / 100u);
    const uint8_t heartG = static_cast<uint8_t>(sapG * 74u / 100u);
    const uint8_t heartB = static_cast<uint8_t>(sapB * 68u / 100u);

    const uint16_t colSapWood   = lerpRgb565(sapR, sapG, sapB, 22u, 13u, 11u, endChar);
    const uint16_t colHeartWood = lerpRgb565(heartR, heartG, heartB, 16u, 10u, 8u, endChar);
    const uint16_t colRing      = lerpRgb565(sapR * 60u / 100u, sapG * 56u / 100u, sapB * 52u / 100u, 11u, 6u, 5u, endChar);

    // 固定种子微偏心（天然年轮中心不完全居中，外圈树皮带轻微不规则厚度）
    const int8_t jx = static_cast<int8_t>(static_cast<int>(log.endShapeSeed & 3u) - 1);
    const int8_t jy = static_cast<int8_t>(static_cast<int>((log.endShapeSeed >> 2) & 3u) - 1);
    const int16_t pithX = cx + (jx >> 1);
    const int16_t pithY = cy + (jy >> 1);

    if (log.shape == FirewoodShape::SPLIT_HALF) {
        // 劈柴楔形断面：一侧平直劈开露边材/心材纹理，一侧厚糙弧形树皮
        const int16_t xL = cx - rx;
        const int16_t xR = cx + rx;
        const int16_t yT = cy - ry;
        const int16_t yB = cy + ry;
        dst.fillTriangle(xL, yT, xR + 1, cy, xL, yB, colOuterBark);
        dst.fillTriangle(xL, yT, xR + 1, yT + 2, xR + 1, cy, colOuterBark);
        dst.fillTriangle(xL + 1, yT + 1, xR, cy, xL + 1, yB - 1, colSapWood);
        dst.fillTriangle(xL + 1, cy - (ry >> 1), cx + 1, cy, xL + 1, cy + (ry >> 1), colHeartWood);
        dst.drawLine(xL + 1, cy, xR, cy, colRing);
        dst.drawLine(xL + 1, cy - 2, xR - 1, cy - 1, colRing);
    } else if (log.shape == FirewoodShape::THICK_CHUNK) {
        // 粗短木墩：略带棱角不规则厚大端面 + 边材/心材分层 + 偏心双圈年轮 + 劈裂纹
        dst.fillEllipse(cx + jx, cy, rx + 2, ry + 1, colOuterBark);
        dst.fillEllipse(cx, cy + (jy >> 1), rx + 1, ry + 1, colOuterBark);
        dst.fillEllipse(cx, cy, rx, (ry > 1) ? (ry - 1) : 1, colSapWood);
        if (rx >= 3 && ry >= 4) {
            dst.fillEllipse(pithX, pithY, rx - 2, ry - 2, colHeartWood);
            dst.drawEllipse(pithX, pithY, rx - 1, ry - 2, colRing);
        }
        if (rx >= 4 && ry >= 6) {
            dst.drawEllipse(pithX, pithY, rx - 3, ry - 4, colRing);
        }
        dst.drawLine(cx - rx + 1, cy - 1, cx + rx - 1, cy + 1, colOuterBark);
    } else {
        // 圆木/细枝：双层错位不规则树皮外圈 + 边材/心材色差 + 偏心年轮与髓心
        dst.fillEllipse(cx + jx, cy, rx + 1, ry + 1, colOuterBark);
        dst.fillEllipse(cx, cy + (jy >> 1), rx + 1, ry, colOuterBark);
        dst.fillEllipse(cx, cy, (rx > 1) ? (rx - 1) : 1, (ry > 1) ? (ry - 1) : 1, colSapWood);
        if (rx >= 3 && ry >= 4) {
            dst.fillEllipse(pithX, pithY, rx - 2, ry - 2, colHeartWood);
            dst.drawEllipse(pithX, pithY, rx - 2, ry - 3, colRing);
        }
        dst.drawPixel(pithX, pithY, colOuterBark);
    }

    // 4. 固定种子派生的 2~3 条放射状细微端面干裂纹
    const int8_t crX = static_cast<int8_t>(static_cast<int>((log.endShapeSeed >> 4) % 3u) - 1);
    const int8_t crY = static_cast<int8_t>(1 + static_cast<int>((log.endShapeSeed >> 8) % 2u));
    dst.drawLine(pithX, pithY, pithX + crX * 2, pithY + crY * 2, colOuterBark);
    if ((log.endShapeSeed & 0x1000u) != 0u) {
        dst.drawLine(pithX, pithY, pithX - crX - 1, pithY - crY, colRing);
    }
    if (rx >= 3 && (log.endShapeSeed & 0x2000u) != 0u) {
        dst.drawLine(pithX, pithY, pithX + (isLeft ? -2 : 2), pithY + 1, colRing);
    }
}

void FirewoodRenderer::drawLog(lgfx::LovyanGFX& dst,
                               const WoodLog& log,
                               uint8_t rimHeatQ8,
                               uint8_t underEmberQ8,
                               float surfaceLight) {
    if (!log.active) {
        return;
    }

    float dropY = 0.0f;
    if (log.dropping) {
        const float p = clampf(log.dropProgress, 0.0f, 1.0f);
        const float easeOut = 1.0f - (1.0f - p) * (1.0f - p) * (1.0f - p);
        dropY = log.dropStartY * (1.0f - easeOut);
    }

    const float cosA    = cosf(log.angle);
    const float sinA    = sinf(log.angle);
    const float halfLen = log.length * 0.5f;

    // Phase 3 & 5：空间层次景深（后排木柴略暗拉开纵深）+ 方向性局部火焰照明（结合 FireLightingSystem、区域热量与木柴倾角）
    const float depthMul    = log.isBackLayer ? 0.74f : 1.0f;
    const float localFlame  = clampf(static_cast<float>(rimHeatQ8) / 255.0f, 0.0f, 1.0f);
    const float orientLight = 0.88f + fabsf(cosA) * 0.14f - sinA * ((log.region == 0u) ? 0.08f : ((log.region == 2u) ? -0.08f : 0.0f));
    const float lightFactor = clampf((0.46f + clampf(surfaceLight, 0.0f, 1.25f) * 0.42f + localFlame * 0.28f) * orientLight * depthMul,
                                     0.26f, 1.28f);

    // 基底树皮色（暖棕/深棕，随火焰强弱与方向自然明暗变化，火焰减弱时回归暗色）
    const uint8_t baseR = static_cast<uint8_t>(clampf((66.0f + static_cast<float>(log.woodTone) + static_cast<float>(log.barkVariation)) * lightFactor, 18.0f, 128.0f));
    const uint8_t baseG = static_cast<uint8_t>(clampf((36.0f + static_cast<float>(log.woodTone) * 0.55f + static_cast<float>(log.barkVariation) * 0.5f) * lightFactor, 10.0f, 76.0f));
    const uint8_t baseB = static_cast<uint8_t>(clampf((19.0f + static_cast<float>(log.woodTone) * 0.30f + static_cast<float>(log.barkVariation) * 0.3f) * lightFactor,  6.0f, 44.0f));

    // Fireplace Polish B：沿 7 点预计算轮廓插值为 12 个紧凑局部条带，精准呈现 16 分区不规则烘烤/炭化前沿与四层红热余烬
    constexpr size_t kStrips = 12u;
    auto sampleProfile = [](const float arr[LOG_PROFILE_POINTS], float u) -> float {
        const float pos = clampf(u, 0.0f, 1.0f) * static_cast<float>(LOG_PROFILE_POINTS - 1u);
        const size_t i0 = static_cast<size_t>(pos);
        const size_t i1 = (i0 + 1u < LOG_PROFILE_POINTS) ? (i0 + 1u) : i0;
        return arr[i0] + (arr[i1] - arr[i0]) * (pos - static_cast<float>(i0));
    };
    auto sampleZoneArr = [](const float arr[LOG_CHAR_ZONES], float u) -> float {
        const float pos = clampf(u, 0.0f, 1.0f) * static_cast<float>(LOG_CHAR_ZONES - 1u);
        const size_t i0 = static_cast<size_t>(pos);
        const size_t i1 = (i0 + 1u < LOG_CHAR_ZONES) ? (i0 + 1u) : i0;
        return arr[i0] + (arr[i1] - arr[i0]) * (pos - static_cast<float>(i0));
    };

    for (size_t q = 0; q < kStrips; ++q) {
        const size_t segIdx = (q * SEGMENTS_PER_LOG) / kStrips;
        const WoodSegment& seg = log.segs[segIdx];
        if (seg.state == SegmentState::FRACTURED) {
            continue;
        }

        const float u0   = static_cast<float>(q)      / static_cast<float>(kStrips);
        const float u1   = static_cast<float>(q + 1u) / static_cast<float>(kStrips);
        const float uMid = (u0 + u1) * 0.5f;

        // 读取本条带对应的精细烘烤/炭化/余烬状态（Renderer 仅只读）
        const float zPre    = sampleZoneArr(log.zonePreheat, uMid);
        const float zChar   = sampleZoneArr(log.zoneChar,    uMid);
        const float zEmber  = sampleZoneArr(log.zoneEmber,   uMid);
        const float ch      = (zChar > seg.charLevel * 0.25f) ? zChar : seg.charLevel;
        const float pre     = (zPre  > seg.preheatLevel * 0.25f) ? zPre : seg.preheatLevel;
        const float microY  = seg.microDropPx;

        // 局部空间采样热量 + 固定种子非均匀起伏（杜绝机械直线炭化前沿与像素阶梯）
        const size_t spIdx = (q * LOG_THERMAL_SAMPLES) / kStrips;
        const float localSampleHeat = clampf(log.sampleHeat[spIdx], 0.0f, 1.0f);
        const uint32_t qHash = ((log.variationSeed ^ (static_cast<uint32_t>(q + 1u) * 2654435761u)) >> 10) & 0x1Fu;
        const float seedIrreg = (static_cast<float>(qHash) / 31.0f - 0.5f) * 0.14f;

        // 三段连续受热颜色驱动：原始木材 -> 深棕烘烤（保留木纹）-> 黑褐/深黑炭化（木纹渐隐）
        const float toastAmt  = clampf(pre * 0.65f + localSampleHeat * 0.22f, 0.0f, 1.0f);
        const float charAmt   = clampf(ch + (ch > 0.06f ? seedIrreg : 0.0f), 0.0f, 1.0f);
        const float quadDark  = clampf(toastAmt * 0.34f + charAmt * 0.86f, 0.0f, 1.0f);
        const float biasShift = seg.facingBias * 0.16f * clampf(charAmt * 1.8f + toastAmt * 0.65f, 0.0f, 1.0f);
        const float topDark   = clampf(quadDark + biasShift, 0.0f, 1.0f);
        const float botDark   = clampf(quadDark - biasShift * 0.78f, 0.0f, 1.0f);

        const float lx0 = -halfLen + u0 * log.length;
        const float lx1 = -halfLen + u1 * log.length;

        const float b0  = sampleProfile(log.bendOffset, u0) + microY;
        const float b1  = sampleProfile(log.bendOffset, u1) + microY;
        // Phase 4：深度炭化区边缘极轻微不规则剥落收窄（固定种子，不闪烁）
        const float peel0 = (charAmt > 0.55f && (qHash & 3u) == 0u) ? ((charAmt - 0.55f) * 0.85f) : 0.0f;
        const float tr0 = clampf(sampleProfile(log.topRadius, u0) - peel0, 2.0f, 12.0f);
        const float br0 = clampf(sampleProfile(log.botRadius, u0) - peel0 * 0.5f, 2.0f, 12.0f);
        const float tr1 = clampf(sampleProfile(log.topRadius, u1) - peel0 * 0.6f, 2.0f, 12.0f);
        const float br1 = clampf(sampleProfile(log.botRadius, u1) - peel0 * 0.4f, 2.0f, 12.0f);

        // 1. 木柴主体三阶立体色带（迎火上坡暖面 + 暖棕中腹 + 下腹暗影）+ 底部接触阴影
        int16_t t0x, t0y, t1x, t1y, u0x, u0y, u1x, u1y, m0x, m0y, m1x, m1y, b0x, b0y, b1x, b1y;
        localToScreen(log, dropY, cosA, sinA, lx0, b0 - tr0, t0x, t0y);
        localToScreen(log, dropY, cosA, sinA, lx1, b1 - tr1, t1x, t1y);
        localToScreen(log, dropY, cosA, sinA, lx0, b0 - tr0 * 0.42f, u0x, u0y);
        localToScreen(log, dropY, cosA, sinA, lx1, b1 - tr1 * 0.42f, u1x, u1y);
        localToScreen(log, dropY, cosA, sinA, lx0, b0 + br0 * 0.28f, m0x, m0y);
        localToScreen(log, dropY, cosA, sinA, lx1, b1 + br1 * 0.28f, m1x, m1y);
        localToScreen(log, dropY, cosA, sinA, lx0, b0 + br0, b0x, b0y);
        localToScreen(log, dropY, cosA, sinA, lx1, b1 + br1, b1x, b1y);

        // Phase 3：前景木柴底部接触阴影（落在交叠木柴与炉膛灰床上，消除悬浮感、强化交叠暗部）
        if (!log.isBackLayer && !log.dropping) {
            const uint16_t colContact = rgb565(5u, 3u, 2u);
            dst.drawLine(b0x, b0y + 1, b1x, b1y + 1, colContact);
            dst.drawLine(b0x + 1, b0y + 2, b1x - 1, b1y + 2, colContact);
        }

        // 树皮纵向明暗微差（烘烤期增强对比，避免呆板纯色填充）
        const int8_t stripShade = static_cast<int8_t>(static_cast<int>(qHash & 7u) - 3);
        const float toastContrast = 1.0f + toastAmt * (1.0f - charAmt) * 0.35f;
        const uint8_t sr = static_cast<uint8_t>(clampf(static_cast<float>(baseR) + static_cast<float>(stripShade) * 2.8f * toastContrast, 16.0f, 136.0f));
        const uint8_t sg = static_cast<uint8_t>(clampf(static_cast<float>(baseG) + static_cast<float>(stripShade) * 1.6f * toastContrast,  9.0f,  84.0f));
        const uint8_t sb = static_cast<uint8_t>(clampf(static_cast<float>(baseB) + static_cast<float>(stripShade) * 0.9f * toastContrast,  5.0f,  48.0f));

        // 迎火上坡暖亮面（随局部火焰与表面光照叠加克制暖色）
        const float topWarm = clampf((localFlame * 0.55f + localSampleHeat * 0.45f) * (1.0f - topDark * 0.65f), 0.0f, 1.0f);
        const uint8_t litR = static_cast<uint8_t>(clampf(static_cast<float>(sr) * 1.18f + topWarm * 38.0f, 20.0f, 185.0f));
        const uint8_t litG = static_cast<uint8_t>(clampf(static_cast<float>(sg) * 1.14f + topWarm * 18.0f, 12.0f, 112.0f));
        const uint8_t litB = static_cast<uint8_t>(clampf(static_cast<float>(sb) * 1.08f + topWarm *  4.0f,  6.0f,  58.0f));

        // Phase 5 四层红热层次第 1~2 层：黑褐炭化表面 -> 局部深暗红热影响底韵（绝不整根均匀发红）
        const float emberRedBase = clampf((zEmber - 0.14f) / 0.72f, 0.0f, 1.0f) * clampf((charAmt - 0.20f) / 0.45f, 0.0f, 1.0f);
        const uint8_t charTargetR = static_cast<uint8_t>(clampf(15.0f + emberRedBase * 42.0f, 12.0f, 64.0f));
        const uint8_t charTargetG = static_cast<uint8_t>(clampf( 9.0f + emberRedBase *  8.0f,  7.0f, 22.0f));
        const uint8_t charTargetB = 7u;

        const uint16_t colTopLit   = lerpRgb565(litR, litG, litB, static_cast<uint8_t>(charTargetR + 4u), charTargetG, charTargetB, topDark);
        const uint16_t colBody     = lerpRgb565(sr, sg, sb, charTargetR, charTargetG, charTargetB, quadDark);
        const uint16_t colShadow   = lerpRgb565(sr * 46u / 100u, sg * 44u / 100u, sb * 42u / 100u, 8u, 5u, 4u, botDark);
        const uint16_t colGrain    = lerpRgb565(static_cast<uint8_t>(clampf(static_cast<float>(sr) + 18.0f, 24.0f, 160.0f)),
                                                static_cast<uint8_t>(clampf(static_cast<float>(sg) + 11.0f, 14.0f, 102.0f)),
                                                static_cast<uint8_t>(clampf(static_cast<float>(sb) +  5.0f,  8.0f,  56.0f)),
                                                20u, 13u, 11u, quadDark);
        const uint16_t colDarkBark = lerpRgb565(sr * 62u / 100u, sg * 58u / 100u, sb * 55u / 100u, 8u, 5u, 4u, quadDark);

        // 劈柴（SPLIT_HALF）劈裂面露出明显较浅的暖木芯色，与粗糙暗树皮形成鲜明劈砍立体对比
        uint16_t colBandTop = colTopLit;
        uint16_t colBandMid = colBody;
        uint16_t colBandBot = colShadow;
        if (log.shape == FirewoodShape::SPLIT_HALF) {
            const uint8_t heartR = static_cast<uint8_t>(clampf(static_cast<float>(sr) + 48.0f * lightFactor, 52.0f, 186.0f));
            const uint8_t heartG = static_cast<uint8_t>(clampf(static_cast<float>(sg) + 34.0f * lightFactor, 32.0f, 132.0f));
            const uint8_t heartB = static_cast<uint8_t>(clampf(static_cast<float>(sb) + 18.0f * lightFactor, 16.0f,  74.0f));
            const uint16_t colHeartLit   = lerpRgb565(static_cast<uint8_t>(clampf(static_cast<float>(heartR) + topWarm * 26.0f, 60.0f, 215.0f)),
                                                      static_cast<uint8_t>(clampf(static_cast<float>(heartG) + topWarm * 14.0f, 36.0f, 152.0f)),
                                                      heartB, static_cast<uint8_t>(charTargetR + 4u), charTargetG, charTargetB, topDark);
            const uint16_t colHeart      = lerpRgb565(heartR, heartG, heartB, charTargetR, charTargetG, charTargetB, quadDark);
            const uint16_t colHeartShade = lerpRgb565(heartR * 74u / 100u, heartG * 72u / 100u, heartB * 68u / 100u, 11u, 6u, 5u, botDark);
            if (log.splitSide == 0u) {
                colBandTop = colHeartLit;
                colBandMid = colHeart;
                colBandBot = colDarkBark;
            } else {
                colBandTop = colTopLit;
                colBandMid = colBody;
                colBandBot = colHeartShade;
            }
        }

        // 三阶圆柱曲面绘制：上亮带 + 中腹带 + 下影带
        dst.fillTriangle(t0x, t0y, t1x, t1y, u1x, u1y, colBandTop);
        dst.fillTriangle(t0x, t0y, u1x, u1y, u0x, u0y, colBandTop);
        dst.fillTriangle(u0x, u0y, u1x, u1y, m1x, m1y, colBandMid);
        dst.fillTriangle(u0x, u0y, m1x, m1y, m0x, m0y, colBandMid);
        dst.fillTriangle(m0x, m0y, m1x, m1y, b1x, b1y, colBandBot);
        dst.fillTriangle(m0x, m0y, b1x, b1y, b0x, b0y, colBandBot);

        if (log.shape == FirewoodShape::SPLIT_HALF) {
            dst.drawLine(m0x, m0y, m1x, m1y, colDarkBark);
        }

        // 木柴边缘少量不规则粗糙树皮凹凸与炭化剥落微缺口
        const uint32_t edgeBit = qHash & 7u;
        if (edgeBit == 1u || edgeBit == 4u) {
            const int16_t mx = static_cast<int16_t>((t0x + t1x) >> 1);
            const int16_t my = static_cast<int16_t>((t0y + t1y) >> 1);
            dst.drawPixel(mx, my - 1, colDarkBark);
        } else if (edgeBit == 6u) {
            const int16_t mx = static_cast<int16_t>((b0x + b1x) >> 1);
            const int16_t my = static_cast<int16_t>((b0y + b1y) >> 1);
            dst.drawPixel(mx, my + 1, colBandBot);
        }

        // 非可见端头收尾
        const bool boxyEnds = (log.shape == FirewoodShape::THICK_CHUNK || log.shape == FirewoodShape::SPLIT_HALF);
        if (!boxyEnds && q == 0u && log.visibleEnd >= 0) {
            int16_t ex, ey;
            localToScreen(log, dropY, cosA, sinA, lx0, b0, ex, ey);
            dst.fillEllipse(ex, ey, static_cast<int16_t>(tr0 * 0.65f), static_cast<int16_t>((tr0 + br0) * 0.5f), colBandMid);
        }
        if (!boxyEnds && q + 1u == kStrips && log.visibleEnd <= 0) {
            int16_t ex, ey;
            localToScreen(log, dropY, cosA, sinA, lx1, b1, ex, ey);
            dst.fillEllipse(ex, ey, static_cast<int16_t>(tr1 * 0.65f), static_cast<int16_t>((tr1 + br1) * 0.5f), colBandMid);
        }

        // 2. 树皮纵向木纹（Phase 3：在原始/烘烤区清晰保留，随炭化加深逐渐减弱消失）
        if (charAmt < 0.78f) {
            for (size_t g = 0; g < LOG_GRAIN_LINES; ++g) {
                if (charAmt > 0.52f && g == 2u) continue;
                const float v0 = log.grainV[g] * ((g == 0u) ? tr0 : br0);
                const float v1 = v0 + static_cast<float>(log.grainSkew[g]) * 0.35f;
                int16_t gx0, gy0, gx1, gy1;
                localToScreen(log, dropY, cosA, sinA, lx0, b0 + v0, gx0, gy0);
                localToScreen(log, dropY, cosA, sinA, lx1, b1 + v1, gx1, gy1);
                dst.drawLine(gx0, gy0, gx1, gy1, (g == 1u) ? colDarkBark : colGrain);
            }
        }

        // 3. Phase 2B & 4：烘烤局部焦斑与不规则深黑/黑褐炭化斑块
        if (charAmt > 0.22f || (toastAmt > 0.25f && (qHash & 3u) == 1u)) {
            int16_t px, py;
            const float patchOffY = (static_cast<float>(static_cast<int>((qHash >> 2) & 3u) - 1) * 0.28f) * (tr0 + br0);
            localToScreen(log, dropY, cosA, sinA, (lx0 + lx1) * 0.5f, (b0 + b1) * 0.5f + patchOffY, px, py);
            if (charAmt > 0.22f) {
                const int16_t prx = static_cast<int16_t>(2.0f + charAmt * 4.2f);
                const int16_t pry = static_cast<int16_t>(1.2f + charAmt * 1.8f);
                const uint16_t colCharPatch = (qHash & 1u) ? rgb565(9u, 5u, 4u) : rgb565(17u, 10u, 8u);
                dst.fillEllipse(px, py, prx, pry, colCharPatch);
            } else {
                // 烘烤期不规则深棕焦斑
                dst.fillEllipse(px, py - 1, 2, 1, colDarkBark);
            }
        }

        // 4. Phase 2F-B 灰烬覆盖（上表面与边缘不规则粉层与薄壳）
        if (seg.ashCoverage > 0.12f && charAmt > 0.38f && (q & 1u) == 0u) {
            const float ac = seg.ashCoverage;
            const uint8_t ashBase = static_cast<uint8_t>(76.0f + ac * 102.0f);
            const uint16_t colAshDust  = rgb565(ashBase, static_cast<uint8_t>(ashBase * 94u / 100u), static_cast<uint8_t>(ashBase * 88u / 100u));
            const uint16_t colAshCrust = rgb565(static_cast<uint8_t>(ashBase + 16u),
                                                static_cast<uint8_t>((ashBase + 16u) * 95u / 100u),
                                                static_cast<uint8_t>((ashBase + 16u) * 90u / 100u));
            int16_t ax, ay;
            localToScreen(log, dropY, cosA, sinA, (lx0 + lx1) * 0.5f, (b0 + b1) * 0.5f - (tr0 + tr1) * 0.35f, ax, ay);
            dst.fillEllipse(ax, ay, static_cast<int16_t>(3.0f + ac * 5.0f), 1, colAshDust);
            if (ac > 0.42f) {
                dst.drawLine(t0x + 1, t0y + 1, t1x - 1, t1y + 1, colAshCrust);
            }
        }

        // 5. Phase 4 & 5：少量高质量纵向为主的不规则炭化裂纹 + 四层红热余烬（第 3~4 层：暗红裂隙 + 少量橙红高温亮点）
        if (charAmt > 0.26f && (seg.crackLevel > 0.06f || charAmt > 0.42f) && ((qHash & 3u) != 3u)) {
            const float effEmber = clampf(zEmber * 0.72f + seg.coreGlow * 0.28f, 0.0f, 1.0f);
            // 克制的裂隙颜色：低温呈深炭裂隙，中温呈深暗红，仅高热核心呈克制橙红（绝不霓虹过亮）
            uint16_t colCrack = rgb565(18u, 14u, 13u);
            if (effEmber >= 0.34f) {
                colCrack = crackGlowColor(clampf(effEmber * 0.82f, 0.0f, 0.90f));
            } else if (effEmber >= 0.12f) {
                colCrack = crackGlowColor(effEmber * 0.52f);
            }

            const float cyOff = (static_cast<float>(static_cast<int>((qHash >> 1) & 3u) - 1) * 0.26f) * (tr0 + br0);
            const float skewY = ((qHash & 1u) ? 0.9f : -0.9f);
            int16_t c0x, c0y, c1x, c1y;
            localToScreen(log, dropY, cosA, sinA, lx0 + (lx1 - lx0) * 0.12f, b0 + cyOff, c0x, c0y);
            localToScreen(log, dropY, cosA, sinA, lx1 - (lx1 - lx0) * 0.08f, b1 + cyOff + skewY, c1x, c1y);
            dst.drawLine(c0x, c0y, c1x, c1y, colCrack);

            // 少量短分支（仅约 1/4 裂纹带 1 条极短分支，绝不形成规则网格）
            if ((qHash & 7u) == 2u && charAmt > 0.48f) {
                const int16_t mx = static_cast<int16_t>((c0x + c1x) >> 1);
                const int16_t my = static_cast<int16_t>((c0y + c1y) >> 1);
                const int16_t brDir = (qHash & 8u) ? 2 : -2;
                dst.drawLine(mx, my, mx + 2, my + brDir, (effEmber > 0.20f) ? crackGlowColor(effEmber * 0.48f) : rgb565(14u, 11u, 10u));
            }

            // 第 4 层：仅在高热离散局部裂隙核心点缀 1~2px 橙红高温亮点
            if (effEmber > 0.46f && (qHash & 1u) == 0u) {
                const int16_t hx = static_cast<int16_t>((c0x + c1x) >> 1);
                const int16_t hy = static_cast<int16_t>((c0y + c1y) >> 1);
                dst.drawPixel(hx, hy, crackGlowColor(clampf(effEmber * 1.05f, 0.0f, 1.0f)));
            }

            // 即将断裂警告裂纹保留兼容
            if (seg.state == SegmentState::CRACKING && (q == 3u || q == 7u)) {
                dst.drawLine(c1x, c1y - static_cast<int16_t>(tr1), c1x + 1, c1y + static_cast<int16_t>(br1),
                             crackGlowColor(clampf(effEmber * 1.15f, 0.25f, 1.0f)));
            }
        }

        // 6. 最终轮廓修饰：顶部火焰受热反光 + 底面余烬床暖红反光
        if (rimHeatQ8 > 32u) {
            const uint8_t rr = static_cast<uint8_t>(48u + ((static_cast<uint32_t>(rimHeatQ8) * 145u) >> 8));
            const uint8_t rg = static_cast<uint8_t>(16u + ((static_cast<uint32_t>(rimHeatQ8) * 64u)  >> 8));
            const uint8_t rb = static_cast<uint8_t>(6u  + ((static_cast<uint32_t>(rimHeatQ8) * 12u)  >> 8));
            dst.drawLine(t0x, t0y, t1x, t1y, rgb565(rr, rg, rb));
        }

        if (!log.isBackLayer && underEmberQ8 > 35u) {
            const uint8_t ur = static_cast<uint8_t>(38u + ((static_cast<uint32_t>(underEmberQ8) * 90u) >> 8));
            const uint8_t ug = static_cast<uint8_t>(7u  + ((static_cast<uint32_t>(underEmberQ8) * 22u) >> 8));
            dst.drawLine(b0x, b0y, b1x, b1y, rgb565(ur, ug, 3u));
        }
    }

    // 7. 绘制天然树皮剥落缺陷（浅色内木微露）
    if (log.hasDefect) {
        const size_t segIdx = static_cast<size_t>(clampf(log.defectU, 0.0f, 0.99f) * static_cast<float>(SEGMENTS_PER_LOG));
        if (log.segs[segIdx].state != SegmentState::FRACTURED && log.segs[segIdx].charLevel < 0.75f) {
            const size_t pIdx = static_cast<size_t>(clampf(log.defectU, 0.0f, 0.99f) * static_cast<float>(LOG_PROFILE_POINTS - 1u));
            const float lx = -halfLen + log.defectU * log.length;
            const float ly = log.bendOffset[pIdx] + log.defectV * log.radius;
            int16_t dxp, dyp;
            localToScreen(log, dropY, cosA, sinA, lx, ly, dxp, dyp);
            const uint16_t colPeeled = lerpRgb565(static_cast<uint8_t>(baseR + 28u),
                                                  static_cast<uint8_t>(baseG + 18u),
                                                  static_cast<uint8_t>(baseB + 10u),
                                                  16u, 10u, 8u,
                                                  log.segs[segIdx].charLevel);
            dst.fillEllipse(dxp, dyp, log.defectRx, 2, colPeeled);
        }
    }

    // 8. 绘制木节（1~2 个不规则深色小斑点/椭圆）
    for (uint8_t k = 0; k < log.knotCount && k < LOG_MAX_KNOTS; ++k) {
        const size_t segIdx = static_cast<size_t>(clampf(log.knotU[k], 0.0f, 0.99f) * static_cast<float>(SEGMENTS_PER_LOG));
        if (log.segs[segIdx].state == SegmentState::FRACTURED) {
            continue;
        }
        const size_t pIdx = static_cast<size_t>(clampf(log.knotU[k], 0.0f, 0.99f) * static_cast<float>(LOG_PROFILE_POINTS - 1u));
        const float lx = -halfLen + log.knotU[k] * log.length;
        const float ly = log.bendOffset[pIdx] + log.knotV[k] * log.radius;
        int16_t kx, ky;
        localToScreen(log, dropY, cosA, sinA, lx, ly, kx, ky);
        const uint16_t colKnot = lerpRgb565(26u, 14u, 8u, 7u, 4u, 3u, log.segs[segIdx].charLevel);
        dst.fillEllipse(kx, ky, log.knotRadius[k] + 1, log.knotRadius[k], colKnot);
    }

    // 9. 绘制立体可见端面（仅当该端所属分段未断裂时绘制）
    if (log.visibleEnd != 0) {
        const size_t endSeg = (log.visibleEnd < 0) ? 0u : (SEGMENTS_PER_LOG - 1u);
        if (log.segs[endSeg].state != SegmentState::FRACTURED) {
            const float endDark = clampf(log.segs[endSeg].charLevel + log.segs[endSeg].preheatLevel * 0.22f, 0.0f, 1.0f);
            drawVisibleEndFace(dst, log, dropY, cosA, sinA, endDark, lightFactor);
        }
    }
}

} // namespace wood
