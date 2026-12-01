#include "FlameField.h"
#include <string.h>

namespace flame {

FlameField::FlameField()
    : width_(0),
      height_(0),
      front_(bufA_),
      back_(bufB_),
      minTemp_(0),
      maxTemp_(0) {
    memset(bufA_, 0, sizeof(bufA_));
    memset(bufB_, 0, sizeof(bufB_));
}

bool FlameField::init(uint16_t width, uint16_t height) {
    if (width == 0 || height == 0 ||
        width > MAX_SIM_WIDTH || height > MAX_SIM_HEIGHT ||
        static_cast<uint32_t>(width) * height > MAX_SIM_CELLS) {
        return false;
    }
    width_  = width;
    height_ = height;
    front_  = bufA_;
    back_   = bufB_;
    clear();
    return true;
}

void FlameField::clear() {
    const size_t bytes = static_cast<size_t>(width_) * height_ * sizeof(uint16_t);
    memset(bufA_, 0, bytes);
    memset(bufB_, 0, bytes);
    minTemp_ = 0;
    maxTemp_ = 0;
}

void FlameField::injectHeat(const HeatSource& source, int32_t phaseQ8) {
    if (width_ == 0 || height_ == 0 || source.radiusX <= 0 || source.radiusY <= 0) {
        return;
    }

    // 计算热源包围盒（网格整数范围）
    int32_t xMin = (source.centerX - source.radiusX) >> FP_SHIFT;
    int32_t xMax = ((source.centerX + source.radiusX) >> FP_SHIFT) + 1;
    int32_t yMin = (source.centerY - source.radiusY) >> FP_SHIFT;
    int32_t yMax = ((source.centerY + source.radiusY) >> FP_SHIFT) + 1;

    if (xMin < 0) xMin = 0;
    if (yMin < 0) yMin = 0;
    if (xMax >= static_cast<int32_t>(width_))  xMax = width_ - 1;
    if (yMax >= static_cast<int32_t>(height_)) yMax = height_ - 1;

    const int32_t invRxQ8 = (FP_ONE << 8) / source.radiusX;
    const int32_t invRyQ8 = (FP_ONE << 8) / source.radiusY;

    for (int32_t y = yMin; y <= yMax; ++y) {
        const int32_t dy = ((y << FP_SHIFT) - source.centerY);
        const int32_t ny = (dy * invRyQ8) >> 8; // 归一化至 [-256, +256]
        const int32_t ny2 = (ny * ny) >> 8;
        if (ny2 >= FP_ONE) {
            continue;
        }

        uint16_t* row = front_ + static_cast<uint32_t>(y) * width_;
        for (int32_t x = xMin; x <= xMax; ++x) {
            const int32_t dx = ((x << FP_SHIFT) - source.centerX);
            const int32_t nx = (dx * invRxQ8) >> 8;
            const int32_t r2 = ((nx * nx) >> 8) + ny2;
            if (r2 >= FP_ONE) {
                continue;
            }

            // 更饱满的余弦近似衰减轮廓 (1 - r^2) 与 (1 - r^2)^2 混合，
            // 让多热源底座宽厚连贯、边缘自然衔接，避免出现尖刺状独立火柱
            const int32_t w1 = FP_ONE - r2;
            const int32_t w2 = (w1 * w1) >> 8;
            const int32_t weightQ8 = (w1 + w2) >> 1;

            // 沿热源宽度的连续低频脉动（每个热源独立 seed，避免多热源同步）
            int32_t modQ8 = FP_ONE;
            if (source.flicker > 0) {
                const uint32_t seed = (source.noiseSeed != 0u) ? source.noiseSeed : 131u;
                const int32_t n = VelocityField::sampleSmoothNoise2D(
                    x * 58 + (phaseQ8 >> 2),
                    phaseQ8 * 2,
                    seed
                ); // [-256, +255]
                const int32_t delta = (n * static_cast<int32_t>(source.flicker)) >> 9;
                modQ8 = FP_ONE - (source.flicker >> 2) + delta;
                if (modQ8 < 64)  modQ8 = 64;
                if (modQ8 > 280) modQ8 = 280;
            }

            uint32_t heat = (static_cast<uint32_t>(source.intensity) * weightQ8) >> 8;
            heat = (heat * static_cast<uint32_t>(modQ8)) >> 8;
            if (heat > TEMP_MAX) {
                heat = TEMP_MAX;
            }

            // 多热源软饱和融合：相邻热源重叠区自然叠加升温，融合成一整片起伏火床
            const uint32_t cur = row[x];
            uint32_t merged = (heat >= cur) ? (heat + (cur >> 2)) : (cur + (heat >> 2));
            if (merged > TEMP_MAX) {
                merged = TEMP_MAX;
            }
            row[x] = static_cast<uint16_t>(merged);
        }
    }
}

uint16_t FlameField::sampleBilinear(int32_t xQ8, int32_t yQ8) const {
    const int32_t maxXQ8 = (static_cast<int32_t>(width_) - 1) << FP_SHIFT;
    const int32_t maxYQ8 = (static_cast<int32_t>(height_) - 1) << FP_SHIFT;

    if (xQ8 < 0) xQ8 = 0;
    else if (xQ8 > maxXQ8) xQ8 = maxXQ8;

    if (yQ8 < 0) yQ8 = 0;
    else if (yQ8 > maxYQ8) yQ8 = maxYQ8;

    const int32_t ix = xQ8 >> FP_SHIFT;
    const int32_t iy = yQ8 >> FP_SHIFT;
    const int32_t fx = xQ8 & 0xFF;
    const int32_t fy = yQ8 & 0xFF;

    const int32_t ix1 = (ix + 1 < static_cast<int32_t>(width_))  ? (ix + 1) : ix;
    const int32_t iy1 = (iy + 1 < static_cast<int32_t>(height_)) ? (iy + 1) : iy;

    const uint16_t* row0 = front_ + static_cast<uint32_t>(iy)  * width_;
    const uint16_t* row1 = front_ + static_cast<uint32_t>(iy1) * width_;

    const int32_t t00 = row0[ix];
    const int32_t t10 = row0[ix1];
    const int32_t t01 = row1[ix];
    const int32_t t11 = row1[ix1];

    const int32_t top = t00 + (((t10 - t00) * fx) >> 8);
    const int32_t bot = t01 + (((t11 - t01) * fx) >> 8);
    return static_cast<uint16_t>(top + (((bot - top) * fy) >> 8));
}

void FlameField::step(const VelocityField& vel, const FieldConfig& cfg) {
    if (width_ == 0 || height_ == 0) {
        return;
    }

    const int16_t* vxArr   = vel.vxData();
    const int16_t* vyArr   = vel.vyData();
    const int8_t*  coolMod = vel.coolModData();
    const int32_t  buoyDirX = vel.buoyancyDirXQ8();
    const int32_t  buoyDirY = vel.buoyancyDirYQ8();

    const int32_t decayKeepQ8 = 256 - static_cast<int32_t>(cfg.coolingDecay);
    const int32_t invH_Q8 = (height_ > 1) ? ((FP_ONE << 8) / (height_ - 1)) : FP_ONE;

    uint16_t frameMin = TEMP_MAX;
    uint16_t frameMax = 0;

    uint32_t idx = 0;
    for (uint16_t y = 0; y < height_; ++y) {
        // 顶部高度因子：底部=0，顶部=256，用于附加冷却防止火焰触顶截断
        const int32_t heightFactorQ8 = ((height_ - 1 - y) * invH_Q8) >> 8;
        const int32_t rowExtraCool   = (static_cast<int32_t>(cfg.topCoolingExtra) * heightFactorQ8) >> 8;
        const int32_t rowLinearCool  = static_cast<int32_t>(cfg.coolingLinear) + rowExtraCool;

        const uint16_t yUp   = (y > 0) ? (y - 1) : 0;
        const uint16_t yDown = (y + 1 < height_) ? (y + 1) : (height_ - 1);

        const uint16_t* rowC = front_ + static_cast<uint32_t>(y)     * width_;
        const uint16_t* rowU = front_ + static_cast<uint32_t>(yUp)   * width_;
        const uint16_t* rowD = front_ + static_cast<uint32_t>(yDown) * width_;
        uint16_t* outRow     = back_  + static_cast<uint32_t>(y)     * width_;

        for (uint16_t x = 0; x < width_; ++x) {
            const uint16_t curTemp = rowC[x];

            // 1. 半拉格朗日对流回溯：高温核心沿真实重力反方向获得额外浮力增益
            const int32_t buoyancy = (static_cast<int32_t>(curTemp >> 8) * cfg.buoyancyBoost) >> 8;
            const int32_t vx = static_cast<int32_t>(vxArr[idx]) + ((buoyancy * buoyDirX) >> 8);
            const int32_t vy = static_cast<int32_t>(vyArr[idx]) + ((buoyancy * buoyDirY) >> 8);

            const int32_t srcX = (static_cast<int32_t>(x) << FP_SHIFT) - vx;
            const int32_t srcY = (static_cast<int32_t>(y) << FP_SHIFT) - vy;

            int32_t temp = sampleBilinear(srcX, srcY);

            // 2. 4-邻域温度扩散（在回溯结果与局部邻域均值间定点混合）
            if (cfg.diffusion > 0) {
                const uint16_t xL = (x > 0) ? (x - 1) : 0;
                const uint16_t xR = (x + 1 < width_) ? (x + 1) : (width_ - 1);
                const int32_t avgNeighbor = (static_cast<int32_t>(rowC[xL]) +
                                             static_cast<int32_t>(rowC[xR]) +
                                             static_cast<int32_t>(rowU[x]) +
                                             static_cast<int32_t>(rowD[x])) >> 2;
                temp = temp + (((avgNeighbor - temp) * static_cast<int32_t>(cfg.diffusion)) >> 8);
            }

            // 3. 比例衰减 + 空间连续调制线性冷却（形成自然边缘收缩/扩张与火舌分裂）
            temp = (temp * decayKeepQ8) >> 8;
            int32_t localCool = rowLinearCool;
            if (cfg.edgeCoolModAmp > 0) {
                // 随高度递增调制权重：根部保持饱满，中上部边缘更易不规则收缩扩张与分裂
                const int32_t modWeightQ8 = 48 + ((heightFactorQ8 * 208) >> 8);
                const int32_t modDelta = ((static_cast<int32_t>(coolMod[idx]) *
                                           static_cast<int32_t>(cfg.edgeCoolModAmp)) >> 7);
                localCool += (modDelta * modWeightQ8) >> 8;
                if (localCool < 0) localCool = 0;
            }
            temp -= localCool;

            // 左右边界温和吸热衰减，避免火焰贴边出现硬截断
            if (x == 0 || x == width_ - 1) {
                temp = (temp * 192) >> 8;
            }

            if (temp < 0) temp = 0;
            else if (temp > TEMP_MAX) temp = TEMP_MAX;

            const uint16_t finalT = static_cast<uint16_t>(temp);
            outRow[x] = finalT;

            if (finalT < frameMin) frameMin = finalT;
            if (finalT > frameMax) frameMax = finalT;
            ++idx;
        }
    }

    minTemp_ = frameMin;
    maxTemp_ = frameMax;

    // 交换双缓冲
    uint16_t* tmp = front_;
    front_ = back_;
    back_  = tmp;
}

} // namespace flame
