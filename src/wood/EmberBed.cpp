#include "EmberBed.h"
#include "../flame/VelocityField.h"
#include <math.h>
#include <string.h>

namespace wood {

namespace {

inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return lgfx::color565(r, g, b);
}

inline float clampf(float v, float lo, float hi) {
    if (!isfinite(v)) return lo;
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

} // namespace

EmberBed::EmberBed()
    : breathPhaseQ8_(0),
      brightnessScaleQ8_(256u),
      rngState_(0x9E3779B9u),
      chunkSpawnCooldownMs_(0u) {
    reset();
}

uint32_t EmberBed::nextRand() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x;
    return x;
}

uint32_t EmberBed::randRange(uint32_t minV, uint32_t maxV) {
    if (maxV <= minV) {
        return minV;
    }
    return minV + (nextRand() % (maxV - minV + 1u));
}

int EmberBed::colIndexFromX(float screenX) const {
    int idx = static_cast<int>((screenX - static_cast<float>(kBedLeftX)) / static_cast<float>(kBedColW));
    if (idx < 0) idx = 0;
    if (idx >= static_cast<int>(EMBER_BED_COLS)) idx = static_cast<int>(EMBER_BED_COLS) - 1;
    return idx;
}

void EmberBed::spawnChunk(float cx, float initTemp, float initAsh, bool buried) {
    // 优先找空闲槽；满池时仅回收最冷且灰烬覆盖最厚的旧炭块，保留炽热炭块
    EmberChunk* slot = nullptr;
    for (size_t i = 0; i < kMaxEmberChunks; ++i) {
        if (!chunks_[i].active) {
            slot = &chunks_[i];
            break;
        }
    }
    if (slot == nullptr) {
        float lowestScore = 99.0f;
        for (size_t i = 0; i < kMaxEmberChunks; ++i) {
            const float score = chunks_[i].temperature - chunks_[i].ashCoverage * 0.45f;
            if (score < lowestScore) {
                lowestScore = score;
                slot = &chunks_[i];
            }
        }
    }
    if (slot == nullptr) return;

    const float clampedX = clampf(cx, static_cast<float>(kBedLeftX + 6),
                                  static_cast<float>(kBedLeftX + static_cast<int16_t>(EMBER_BED_COLS) * kBedColW - 6));
    const float surfY = surfaceYAt(clampedX);

    slot->x             = clampedX;
    slot->y             = clampf(surfY + (buried ? 1.8f : 0.4f) + static_cast<float>(static_cast<int>(nextRand() % 3u) - 1) * 0.7f,
                                 122.0f, 133.2f);
    // 尺寸具有明显差异（小炭粒 3.2x2.0 到大炭块 8.5x4.4）
    slot->width         = 3.2f + static_cast<float>(nextRand() % 54u) * 0.1f;
    slot->height        = 2.0f + static_cast<float>(nextRand() % 25u) * 0.1f;
    slot->angle         = (static_cast<float>(static_cast<int>(nextRand() % 64u) - 32) / 32.0f) * 0.55f;
    slot->temperature   = clampf(initTemp, 0.14f, 1.0f);
    slot->ashCoverage   = clampf(initAsh, 0.0f, 0.85f);
    slot->emberLevel    = clampf(slot->temperature * (1.0f - slot->ashCoverage * 0.42f), 0.0f, 1.0f);
    slot->charProgress  = clampf(0.75f + static_cast<float>(nextRand() % 25u) * 0.01f, 0.75f, 1.0f);
    slot->coolingMul    = 0.72f + static_cast<float>(nextRand() % 58u) * 0.01f;
    slot->phaseOffset   = static_cast<uint8_t>(nextRand() & 0xFFu);
    slot->variationSeed = static_cast<uint8_t>(nextRand() & 0xFFu);
    slot->buried        = buried;
    slot->active        = true;
}

void EmberBed::reset() {
    breathPhaseQ8_        = 0;
    chunkSpawnCooldownMs_ = 0u;
    memset(chunks_, 0, sizeof(chunks_));

    // 初始化不规则底座轮廓：中央炭床微隆、边缘较低，初始仅有薄层基础灰烬
    for (size_t i = 0; i < EMBER_BED_COLS; ++i) {
        const float norm = (static_cast<float>(i) + 0.5f) / static_cast<float>(EMBER_BED_COLS); // 0..1
        const float dist = (norm - 0.5f) * 2.0f; // -1..+1
        const float bell = clampf(1.0f - dist * dist, 0.0f, 1.0f);

        BedColumn& c = cols_[i];
        c.ashHeight     = 1.2f + bell * 2.6f + static_cast<float>(nextRand() % 10u) * 0.08f;
        c.temperature   = 0.36f + bell * 0.42f;
        c.charAmount    = 0.30f + bell * 0.45f;
        c.glowIntensity = c.temperature * 0.85f;
        c.coolingRate   = 0.72f + static_cast<float>(nextRand() % 60u) * 0.01f; // 各列冷却速度各异
        c.phaseOffset   = static_cast<uint8_t>(nextRand() & 0xFFu);
        c.contourBias   = static_cast<int8_t>(static_cast<int>(nextRand() % 4u) - 1);
    }

    // Polish C：初始化 14 块非均匀分布、尺寸和温度各异的不规则炭块（部分半埋在灰烬中，预留 4 槽给后续木柴脱落）
    for (size_t k = 0; k < 14u; ++k) {
        const float frac = (static_cast<float>(k) + 0.5f) / 14.0f;
        const float jitterX = static_cast<float>(static_cast<int>(nextRand() % 15u) - 7);
        const float cx = 36.0f + frac * 168.0f + jitterX;
        const float centerDist = fabsf((cx - 120.0f) / 88.0f);
        const float initT = clampf((0.32f + (1.0f - centerDist * centerDist) * 0.52f) +
                                       static_cast<float>(static_cast<int>(nextRand() % 24u) - 12) * 0.01f,
                                   0.16f, 0.92f);
        const float initAsh = clampf(0.12f + centerDist * 0.25f + static_cast<float>(nextRand() % 28u) * 0.01f,
                                     0.08f, 0.62f);
        spawnChunk(cx, initT, initAsh, (k & 1u) == 0u);
    }

    for (size_t i = 0; i < kHotSpotCount; ++i) {
        hotSpots_[i].colIdx    = static_cast<uint8_t>(6u + i * 5u);
        hotSpots_[i].waitMs    = randRange(1400u + static_cast<uint32_t>(i) * 1200u,
                                           4200u + static_cast<uint32_t>(i) * 1400u);
        hotSpots_[i].elapsedMs = 0u;
        hotSpots_[i].attackMs  = 340u;
        hotSpots_[i].decayMs   = 1050u;
        hotSpots_[i].envQ8     = 0u;
        hotSpots_[i].active    = false;
    }
}

void EmberBed::depositAsh(float screenX, float amount, float maxHeightPx) {
    const int idx = colIndexFromX(screenX);
    cols_[idx].ashHeight = clampf(cols_[idx].ashHeight + amount, 0.0f, maxHeightPx);

    // 轻微向相邻两列自然滑落摊平，保持不规则柔和丘状轮廓
    if (idx > 0) {
        cols_[idx - 1].ashHeight = clampf(cols_[idx - 1].ashHeight + amount * 0.35f, 0.0f, maxHeightPx);
    }
    if (idx + 1 < static_cast<int>(EMBER_BED_COLS)) {
        cols_[idx + 1].ashHeight = clampf(cols_[idx + 1].ashHeight + amount * 0.35f, 0.0f, maxHeightPx);
    }
}

void EmberBed::addCharMass(float screenX, float charDelta, float tempBoost, float maxHeightPx) {
    const int idx = colIndexFromX(screenX);
    cols_[idx].charAmount  = clampf(cols_[idx].charAmount + charDelta, 0.0f, 1.0f);
    cols_[idx].temperature = clampf(cols_[idx].temperature + tempBoost, 0.0f, 1.0f);
    depositAsh(screenX, charDelta * 1.1f, maxHeightPx);

    // Phase 3：木柴炭化残留逐步进入余烬床形成独立新炭块（受冷却节流，绝不凭空刷屏）
    if (charDelta >= 0.16f && chunkSpawnCooldownMs_ == 0u) {
        const float initTemp = clampf(cols_[idx].temperature * 0.65f + tempBoost * 1.15f + 0.18f, 0.20f, 0.95f);
        spawnChunk(screenX + static_cast<float>(static_cast<int>(nextRand() % 9u) - 4), initTemp, 0.14f, false);
        chunkSpawnCooldownMs_ = 1600u;
    }
}

void EmberBed::disturbAt(float screenX, float heatBoost) {
    const int center = colIndexFromX(screenX);
    for (int d = -2; d <= 2; ++d) {
        const int idx = center + d;
        if (idx < 0 || idx >= static_cast<int>(EMBER_BED_COLS)) {
            continue;
        }
        const float w = (d == 0) ? 1.0f : ((d == -1 || d == 1) ? 0.65f : 0.35f);
        // 拨动灰层使下方红炭短暂显露并提亮
        cols_[idx].temperature = clampf(cols_[idx].temperature + heatBoost * w, 0.0f, 1.0f);
        if (cols_[idx].ashHeight > 2.2f) {
            cols_[idx].ashHeight -= 0.45f * w;
        }
    }
    // 同步激发附近炭块升温并拨落少量表层浮灰
    for (size_t i = 0; i < kMaxEmberChunks; ++i) {
        EmberChunk& ch = chunks_[i];
        if (!ch.active) continue;
        const float dist = fabsf(ch.x - screenX);
        if (dist < 28.0f) {
            const float w = 1.0f - (dist / 28.0f);
            ch.temperature = clampf(ch.temperature + heatBoost * 0.65f * w, 0.0f, 1.0f);
            ch.ashCoverage = clampf(ch.ashCoverage - 0.18f * w, 0.04f, 0.90f);
        }
    }
}

float EmberBed::surfaceYAt(float screenX) const {
    const int idx = colIndexFromX(screenX);
    return kFloorBaseY - cols_[idx].ashHeight;
}

void EmberBed::update(uint32_t dtMs,
                      const RegionalHeat& flameHeat,
                      bool hasFlame,
                      float coolRate,
                      float maxHeightPx) {
    if (dtMs > 100u) {
        dtMs = 100u;
    }

    const float dtSec = static_cast<float>(dtMs) / 1000.0f;
    if (chunkSpawnCooldownMs_ > dtMs) {
        chunkSpawnCooldownMs_ -= dtMs;
    } else {
        chunkSpawnCooldownMs_ = 0u;
    }

    // 极慢呼吸相位（周期约 8.5 秒）
    breathPhaseQ8_ += static_cast<int32_t>((28u * dtMs) / 1000u);
    if (breathPhaseQ8_ >= (1 << 20)) {
        breathPhaseQ8_ -= (1 << 20);
    }

    const float hL = static_cast<float>(flameHeat.leftQ8)   / 255.0f;
    const float hC = static_cast<float>(flameHeat.centerQ8) / 255.0f;
    const float hR = static_cast<float>(flameHeat.rightQ8)  / 255.0f;
    const float extScale = static_cast<float>(brightnessScaleQ8_) / 256.0f;

    for (size_t i = 0; i < EMBER_BED_COLS; ++i) {
        BedColumn& c = cols_[i];
        c.ashHeight = clampf(c.ashHeight, 0.5f, maxHeightPx);

        // 映射本列对应的上方火焰区域热量
        float regFlame = hC;
        if (i < 8u)       regFlame = hL * 0.75f + hC * 0.25f;
        else if (i >= 16u) regFlame = hR * 0.75f + hC * 0.25f;

        if (hasFlame) {
            // 有明火时：缓慢向区域目标炭温靠拢（tau ≈ 2.2s）
            const float targetT = clampf(0.28f + regFlame * 0.62f + c.charAmount * 0.14f, 0.22f, 1.0f);
            const float alpha = dtSec / (2.2f + dtSec);
            c.temperature += (targetT - c.temperature) * alpha;
        } else {
            // EMBER 无明火状态：独立连续冷却；灰烬越厚保温越强、冷却越慢
            const float ashInsulation = 1.0f - clampf(c.ashHeight / (maxHeightPx * 1.45f), 0.0f, 0.58f);
            const float drop = coolRate * c.coolingRate * ashInsulation * dtSec;
            c.temperature -= drop;
            // 保留极微弱暗红底温，避免短时间彻底死黑（随极长时间仍继续趋近暗红）
            if (c.temperature < 0.12f) {
                c.temperature = 0.12f;
            }
        }

        // 厚灰层对视觉发光的遮蔽：灰薄处更易透出暗红余烬，厚灰层下发光较弱
        const float ashCoverRatio = clampf((c.ashHeight - 2.0f) / (maxHeightPx - 1.5f), 0.0f, 1.0f);
        const float visibility = 1.0f - ashCoverRatio * 0.48f;

        // 非同步缓慢微幅呼吸
        const int32_t wave = flame::VelocityField::fastSinQ8((breathPhaseQ8_ >> 3) + c.phaseOffset);
        const float breath = 1.0f + (static_cast<float>(wave) / 256.0f) * 0.14f;

        c.glowIntensity = clampf(c.temperature * visibility * breath * extScale, 0.0f, 1.0f);
    }

    // Phase 2：独立推进 18 块不规则炭块的温度、灰烬覆盖与非同步余烬亮度（三者解耦，绝不同步闪烁）
    for (size_t i = 0; i < kMaxEmberChunks; ++i) {
        EmberChunk& ch = chunks_[i];
        if (!ch.active) continue;

        const int cIdx = colIndexFromX(ch.x);
        const BedColumn& col = cols_[cIdx];
        const float colL = (cIdx > 0) ? cols_[cIdx - 1].temperature : col.temperature;
        const float colR = (cIdx + 1 < static_cast<int>(EMBER_BED_COLS)) ? cols_[cIdx + 1].temperature : col.temperature;
        const float neighborTemp = (colL + col.temperature * 2.0f + colR) * 0.25f;

        if (hasFlame) {
            // 受上方火焰与附近高温炭床传导升温（再受热可重新增强）
            const float spotBias = 0.78f + (static_cast<float>(ch.variationSeed & 15u) / 15.0f) * 0.34f;
            const float targetT  = clampf(neighborTemp * spotBias, 0.16f, 1.0f);
            const float tau      = (targetT >= ch.temperature) ? 2.4f : 5.2f;
            ch.temperature = clampf(ch.temperature + (targetT - ch.temperature) * (dtSec / (tau + dtSec)), 0.10f, 1.0f);
        } else {
            // 火焰减弱时缓慢独立衰减（灰烬越厚保温越久）
            const float insul = 1.0f - ch.ashCoverage * 0.50f;
            ch.temperature = clampf(ch.temperature - coolRate * ch.coolingMul * insul * dtSec, 0.10f, 1.0f);
        }

        // 灰烬覆盖缓慢演化（与温度独立，绝不每帧跳变）
        const float ashGrow = (hasFlame ? 0.0018f : 0.0028f) * (0.65f + (1.0f - ch.temperature) * 0.55f);
        ch.ashCoverage = clampf(ch.ashCoverage + ashGrow * dtSec, 0.04f, 0.86f);

        // 缓慢贴合底部灰床高度变化
        const float targetY = clampf(surfaceYAt(ch.x) + (ch.buried ? 1.8f : 0.3f), 122.0f, 133.2f);
        ch.y += (targetY - ch.y) * clampf(dtSec * 1.5f, 0.0f, 1.0f);

        // 独立非同步慢呼吸余烬亮度（受灰烬覆盖适度遮蔽，绝不同步闪烁）
        const int32_t cWave = flame::VelocityField::sampleSmoothNoise2D(
            breathPhaseQ8_ + static_cast<int32_t>(ch.phaseOffset) * 19,
            static_cast<int32_t>(ch.variationSeed) * 23,
            733u + ch.variationSeed
        );
        const float cBreath = 0.88f + (static_cast<float>(cWave) / 256.0f) * 0.20f;
        const float ashVis  = 1.0f - ch.ashCoverage * 0.48f;
        ch.emberLevel = clampf(ch.temperature * ashVis * cBreath * extScale, 0.0f, 1.0f);
    }

    // 更新 3 路偶发局部高温增强亮点（非规律、缓慢起伏）
    for (size_t i = 0; i < kHotSpotCount; ++i) {
        HotSpot& hs = hotSpots_[i];
        if (hs.active) {
            hs.elapsedMs += dtMs;
            if (hs.elapsedMs < hs.attackMs) {
                const uint32_t t = (hs.elapsedMs * 255u) / hs.attackMs;
                hs.envQ8 = static_cast<uint8_t>((t * (510u - t)) >> 8);
            } else if (hs.elapsedMs < static_cast<uint32_t>(hs.attackMs) + hs.decayMs) {
                const uint32_t rem = (static_cast<uint32_t>(hs.attackMs) + hs.decayMs) - hs.elapsedMs;
                const uint32_t t   = (rem * 255u) / hs.decayMs;
                hs.envQ8 = static_cast<uint8_t>((t * t) >> 8);
            } else {
                hs.active    = false;
                hs.elapsedMs = 0u;
                hs.envQ8     = 0u;
                hs.waitMs    = randRange(hasFlame ? 2800u : 4500u, hasFlame ? 6800u : 11000u);
            }
        } else {
            hs.envQ8 = 0u;
            if (dtMs >= hs.waitMs) {
                const uint8_t pick = static_cast<uint8_t>(randRange(4u, EMBER_BED_COLS - 5u));
                if (cols_[pick].temperature > 0.22f) {
                    hs.colIdx    = pick;
                    hs.active    = true;
                    hs.elapsedMs = 0u;
                    hs.attackMs  = static_cast<uint16_t>(randRange(280u, 460u));
                    hs.decayMs   = static_cast<uint16_t>(randRange(800u, 1450u));
                } else {
                    hs.waitMs = 1500u;
                }
            } else {
                hs.waitMs -= dtMs;
            }
        }
    }
}

uint16_t EmberBed::emberColor(float glow) {
    // 以暗红、深橙和少量橙红为主，避免大面积亮黄和霓虹感
    const float g = clampf(glow, 0.0f, 1.0f);
    const uint8_t r = static_cast<uint8_t>(38.0f + g * 204.0f);
    const uint8_t gr = static_cast<uint8_t>(4.0f + g * g * 88.0f);
    const uint8_t b = static_cast<uint8_t>(2.0f + g * 10.0f);
    return rgb565(r, gr, b);
}

uint16_t EmberBed::ashColor(uint8_t level) {
    // 灰褐 -> 浅灰白（避免纯白）
    const uint8_t r = static_cast<uint8_t>(52u + ((static_cast<uint16_t>(level) * 112u) >> 8));
    const uint8_t g = static_cast<uint8_t>(48u + ((static_cast<uint16_t>(level) * 106u) >> 8));
    const uint8_t b = static_cast<uint8_t>(46u + ((static_cast<uint16_t>(level) * 102u) >> 8));
    return rgb565(r, g, b);
}

void EmberBed::drawChunk(lgfx::LovyanGFX& dst, const EmberChunk& ch) const {
    if (!ch.active) return;

    const float ca = cosf(ch.angle);
    const float sa = sinf(ch.angle);
    const float hw = ch.width * 0.5f;
    const float hh = ch.height * 0.5f;

    // 固定种子微调四角，形成不规则多边形炭块（彻底告别统一圆形）
    const float j0 = (static_cast<float>(static_cast<int>(ch.variationSeed & 3u) - 1)) * 0.55f;
    const float j1 = (static_cast<float>(static_cast<int>((ch.variationSeed >> 2) & 3u) - 1)) * 0.55f;
    const float j2 = (static_cast<float>(static_cast<int>((ch.variationSeed >> 4) & 3u) - 1)) * 0.45f;

    auto rotPt = [&](float lx, float ly, int16_t& ox, int16_t& oy) {
        ox = static_cast<int16_t>(ch.x + lx * ca - ly * sa);
        oy = static_cast<int16_t>(ch.y + lx * sa + ly * ca);
    };

    int16_t p0x, p0y, p1x, p1y, p2x, p2y, p3x, p3y;
    rotPt(-hw + j0, -hh,      p0x, p0y);
    rotPt( hw,      -hh + j1, p1x, p1y);
    rotPt( hw + j2,  hh,      p2x, p2y);
    rotPt(-hw,       hh - j2, p3x, p3y);

    // 1. 暗黑炭块主体（半埋炭块略暗，与前景炭块形成遮挡明暗层次）
    const uint8_t darkBase = ch.buried ? 10u : 15u;
    const uint16_t colCharDark  = rgb565(darkBase, static_cast<uint8_t>(darkBase * 65u / 100u), static_cast<uint8_t>(darkBase * 58u / 100u));
    const uint16_t colCharFacet = rgb565(static_cast<uint8_t>(darkBase + 10u), static_cast<uint8_t>(darkBase + 4u), static_cast<uint8_t>(darkBase + 2u));
    dst.fillTriangle(p0x, p0y, p1x, p1y, p2x, p2y, colCharFacet);
    dst.fillTriangle(p0x, p0y, p2x, p2y, p3x, p3y, colCharDark);

    // 2. 局部暗红受热区与橙红高温点（遵循温度/余烬独立演化，不遮死高温点）
    if (ch.emberLevel > 0.14f) {
        const uint16_t colEmberEdge = emberColor(ch.emberLevel * (ch.buried ? 0.72f : 0.92f));
        dst.drawLine(p3x, p3y, p2x, p2y, colEmberEdge);
        if (ch.emberLevel > 0.30f) {
            int16_t hx, hy;
            rotPt(j0 * 0.6f, 0.0f, hx, hy);
            dst.drawLine(hx - 1, hy, hx + 1, hy, emberColor(clampf(ch.emberLevel * 1.05f, 0.0f, 1.0f)));
            if (ch.emberLevel > 0.56f && !ch.buried) {
                dst.drawPixel(hx, hy, rgb565(255u, static_cast<uint8_t>(110.0f + ch.emberLevel * 85.0f), 26u));
            }
        }
    }

    // 3. 灰烬覆盖（灰白/灰褐不规则局部薄层，不画纯白噪点，不遮死高温核心）
    if (ch.ashCoverage > 0.24f) {
        const uint8_t ashLvl = static_cast<uint8_t>(clampf((ch.ashCoverage - 0.20f) / 0.75f, 0.0f, 1.0f) * 195.0f);
        const uint16_t colAsh = ashColor(ashLvl);
        dst.drawLine(p0x, p0y, p1x, p1y, colAsh);
        if (ch.ashCoverage > 0.55f && ch.width > 5.0f) {
            int16_t ax, ay;
            rotPt(-hw * 0.35f, -hh * 0.4f, ax, ay);
            dst.drawPixel(ax, ay, colAsh);
        }
    }
}

void EmberBed::drawBedBase(lgfx::LovyanGFX& dst) const {
    // 1. 底层：暗色灰烬丘基底与炭块间局部暗红/橙红高温缝隙
    const uint16_t colDeepAsh = rgb565(22, 13, 11);

    for (size_t i = 0; i < EMBER_BED_COLS; ++i) {
        const BedColumn& c = cols_[i];
        const int16_t cx   = static_cast<int16_t>(kBedLeftX + static_cast<int16_t>(i) * kBedColW + (kBedColW >> 1));
        const int16_t hPx  = static_cast<int16_t>(c.ashHeight) + c.contourBias;
        const int16_t topY = static_cast<int16_t>(kFloorBaseY) - ((hPx > 1) ? hPx : 1);

        // 底层深色灰堆
        dst.fillEllipse(cx, static_cast<int16_t>(kFloorBaseY), 7, (hPx > 2) ? (hPx + 1) : 3, colDeepAsh);

        // 炭块缝隙中的局部暗红与橙红高温区（非统一亮红带）
        if (c.glowIntensity > 0.16f) {
            const uint16_t colDim = emberColor(c.glowIntensity * 0.55f);
            dst.fillEllipse(cx, static_cast<int16_t>(topY + 3), 5, 2, colDim);
            if ((i & 1u) == 0u && i + 1 < EMBER_BED_COLS && c.glowIntensity > 0.28f) {
                dst.drawLine(cx - 2, static_cast<int16_t>(topY + 3),
                             cx + 5, static_cast<int16_t>(topY + 2 + (c.contourBias & 1)),
                             emberColor(c.glowIntensity * 1.08f));
            }
        }

        // 不规则浅灰褐灰烬轮廓（避免纯白大块）
        if (c.ashHeight > 2.4f) {
            const uint8_t ashLvl = static_cast<uint8_t>(clampf((c.ashHeight - 2.2f) / 8.0f, 0.0f, 1.0f) * 195.0f);
            dst.fillEllipse(cx - 1, topY + 1, 5, 1, ashColor(ashLvl));
        }
    }

    // 2. 半埋在灰烬中的后排不规则炭块
    for (size_t i = 0; i < kMaxEmberChunks; ++i) {
        if (chunks_[i].active && chunks_[i].buried) {
            drawChunk(dst, chunks_[i]);
        }
    }
}

void EmberBed::drawFrontEmbers(lgfx::LovyanGFX& dst) const {
    // 1. 前排独立不规则炭块（不同尺寸、温度、灰烬覆盖与自然遮挡层次）
    for (size_t i = 0; i < kMaxEmberChunks; ++i) {
        if (chunks_[i].active && !chunks_[i].buried) {
            drawChunk(dst, chunks_[i]);
        }
    }

    // 2. 偶发局部余烬增强亮点 + 柔和周围局部微光（不规律、无霓虹感）
    for (size_t i = 0; i < kHotSpotCount; ++i) {
        const HotSpot& hs = hotSpots_[i];
        if (!hs.active || hs.envQ8 < 20u) {
            continue;
        }
        const BedColumn& c = cols_[hs.colIdx % EMBER_BED_COLS];
        if (c.temperature < 0.16f) {
            continue;
        }

        const int16_t cx   = static_cast<int16_t>(kBedLeftX + static_cast<int16_t>(hs.colIdx) * kBedColW + 4);
        const int16_t cy   = static_cast<int16_t>(kFloorBaseY - c.ashHeight * 0.55f);
        const float env    = static_cast<float>(hs.envQ8) / 255.0f;
        const float peak   = clampf(c.temperature * 0.75f + env * 0.55f, 0.0f, 1.0f);

        if (hs.envQ8 > 90u) {
            dst.fillEllipse(cx, cy, 4, 2, emberColor(peak * 0.62f));
        }
        dst.fillEllipse(cx, cy, 2, 1, emberColor(peak));
        if (hs.envQ8 > 165u && c.temperature > 0.32f) {
            dst.drawPixel(cx, cy, rgb565(255, 160, 34));
        }
    }
}

RegionalHeat EmberBed::regionalBedHeat() const {
    auto avgRange = [this](size_t a, size_t b, float xMin, float xMax) -> uint8_t {
        float colSum = 0.0f;
        for (size_t i = a; i < b; ++i) {
            colSum += cols_[i].glowIntensity;
        }
        const float colAvg = colSum / static_cast<float>(b - a);

        float chunkSum = 0.0f;
        uint8_t chunkCnt = 0u;
        for (size_t i = 0; i < kMaxEmberChunks; ++i) {
            if (chunks_[i].active && chunks_[i].x >= xMin && chunks_[i].x < xMax) {
                chunkSum += chunks_[i].emberLevel;
                ++chunkCnt;
            }
        }
        const float combined = (chunkCnt > 0u)
                                   ? (colAvg * 0.55f + (chunkSum / static_cast<float>(chunkCnt)) * 0.45f)
                                   : colAvg;
        return static_cast<uint8_t>(clampf(combined * 255.0f, 0.0f, 255.0f));
    };

    RegionalHeat out{};
    out.leftQ8   = avgRange(0u,  8u,   0.0f,  92.0f);
    out.centerQ8 = avgRange(8u,  16u, 92.0f, 148.0f);
    out.rightQ8  = avgRange(16u, EMBER_BED_COLS, 148.0f, 240.0f);
    return out;
}

} // namespace wood
