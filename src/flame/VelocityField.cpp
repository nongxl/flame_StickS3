#include "VelocityField.h"
#include <string.h>

namespace flame {

namespace {

// 64 项四分之一周期正弦表（Q8.8，0..256），对称还原完整 256 级正弦，仅占 128 字节 Flash
static constexpr uint16_t kQuarterSinQ8[65] = {
      0,   6,  13,  19,  25,  31,  38,  44,
     50,  56,  62,  68,  74,  80,  86,  92,
     98, 104, 109, 115, 121, 126, 132, 137,
    142, 147, 152, 157, 162, 167, 172, 177,
    181, 185, 190, 194, 198, 202, 206, 209,
    213, 216, 220, 223, 226, 229, 231, 234,
    237, 239, 241, 243, 245, 247, 248, 250,
    251, 252, 253, 254, 255, 255, 256, 256,
    256
};

} // namespace

VelocityField::VelocityField()
    : width_(0),
      height_(0),
      buoyancyDirXQ8_(0),
      buoyancyDirYQ8_(-FP_ONE),
      phaseSwayQ8_(0),
      phaseLowQ8_(0),
      phaseHighQ8_(0) {
    memset(coarseLowX_, 0, sizeof(coarseLowX_));
    memset(coarseLowY_, 0, sizeof(coarseLowY_));
    memset(coarseCool_, 0, sizeof(coarseCool_));
    memset(vx_, 0, sizeof(vx_));
    memset(vy_, 0, sizeof(vy_));
    memset(coolMod_, 0, sizeof(coolMod_));
}

bool VelocityField::init(uint16_t width, uint16_t height) {
    if (width == 0 || height == 0 ||
        width > MAX_SIM_WIDTH || height > MAX_SIM_HEIGHT ||
        static_cast<uint32_t>(width) * height > MAX_SIM_CELLS) {
        return false;
    }
    width_  = width;
    height_ = height;
    const size_t cells = static_cast<size_t>(width_) * height_;
    memset(vx_, 0, cells * sizeof(int16_t));
    memset(vy_, 0, cells * sizeof(int16_t));
    memset(coolMod_, 0, cells * sizeof(int8_t));
    return true;
}

int16_t VelocityField::fastSinQ8(int32_t phase) {
    const uint32_t p = static_cast<uint32_t>(phase) & 0xFFu;
    if (p < 64u) {
        return static_cast<int16_t>(kQuarterSinQ8[p]);
    } else if (p < 128u) {
        return static_cast<int16_t>(kQuarterSinQ8[128u - p]);
    } else if (p < 192u) {
        return -static_cast<int16_t>(kQuarterSinQ8[p - 128u]);
    } else {
        return -static_cast<int16_t>(kQuarterSinQ8[256u - p]);
    }
}

// 整数网格点哈希：返回 [-256, +255]，无分支、无浮点、确定性连续
int16_t VelocityField::hashLattice(int32_t ix, int32_t iy, uint32_t seed) {
    uint32_t h = static_cast<uint32_t>(ix) * 374761393u
               ^ static_cast<uint32_t>(iy) * 668265263u
               ^ (seed * 1442695041u);
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= (h >> 16);
    return static_cast<int16_t>(static_cast<int32_t>(h & 0x1FFu) - 256);
}

// 二维平滑值噪声：使用三次 Hermite 平滑曲线 3t^2 - 2t^3 做定点双线性插值
int16_t VelocityField::sampleSmoothNoise2D(int32_t xQ8, int32_t yQ8, uint32_t seed) {
    const int32_t ix = xQ8 >> FP_SHIFT;
    const int32_t iy = yQ8 >> FP_SHIFT;
    const int32_t fx = xQ8 & 0xFF;
    const int32_t fy = yQ8 & 0xFF;

    const int32_t ux = (fx * fx * (768 - (fx << 1))) >> 16;
    const int32_t uy = (fy * fy * (768 - (fy << 1))) >> 16;

    const int32_t v00 = hashLattice(ix,     iy,     seed);
    const int32_t v10 = hashLattice(ix + 1, iy,     seed);
    const int32_t v01 = hashLattice(ix,     iy + 1, seed);
    const int32_t v11 = hashLattice(ix + 1, iy + 1, seed);

    const int32_t top = v00 + (((v10 - v00) * ux) >> 8);
    const int32_t bot = v01 + (((v11 - v01) * ux) >> 8);
    return static_cast<int16_t>(top + (((bot - top) * uy) >> 8));
}

void VelocityField::update(uint32_t dtMs, const VelocityConfig& cfg) {
    if (width_ == 0 || height_ == 0) {
        return;
    }

    if (dtMs > 100u) {
        dtMs = 100u;
    }

    // 记录当前重力反方向浮力矢量（若全零则默认竖直向上）
    if (cfg.buoyancyDirXQ8 == 0 && cfg.buoyancyDirYQ8 == 0) {
        buoyancyDirXQ8_ = 0;
        buoyancyDirYQ8_ = -FP_ONE;
    } else {
        buoyancyDirXQ8_ = cfg.buoyancyDirXQ8;
        buoyancyDirYQ8_ = cfg.buoyancyDirYQ8;
    }
    const int32_t buoyBaseVx = (static_cast<int32_t>(cfg.upwardSpeed) * buoyancyDirXQ8_) >> 8;
    const int32_t buoyBaseVy = (static_cast<int32_t>(cfg.upwardSpeed) * buoyancyDirYQ8_) >> 8;

    // 三个尺度的相位随时间独立、连续推进
    phaseSwayQ8_ += static_cast<int32_t>((static_cast<uint64_t>(cfg.swaySpeed)     * dtMs) / 1000u);
    phaseLowQ8_  += static_cast<int32_t>((static_cast<uint64_t>(cfg.lowFreqSpeed)  * dtMs) / 1000u);
    phaseHighQ8_ += static_cast<int32_t>((static_cast<uint64_t>(cfg.highFreqSpeed) * dtMs) / 1000u);

    constexpr int32_t PHASE_WRAP = (1 << 20);
    if (phaseSwayQ8_ >= PHASE_WRAP) phaseSwayQ8_ -= PHASE_WRAP;
    if (phaseLowQ8_  >= PHASE_WRAP) phaseLowQ8_  -= PHASE_WRAP;
    if (phaseHighQ8_ >= PHASE_WRAP) phaseHighQ8_ -= PHASE_WRAP;

    // ─────────────────────────────────────────────────────────────
    // Pass 1：在半分辨率粗网格上预计算中低频 2D 平滑噪声（计算量降至 1/4）
    // ─────────────────────────────────────────────────────────────
    const uint16_t cw = (width_  >> 1) + 2;
    const uint16_t ch = (height_ >> 1) + 2;

    const int32_t driftLowX = phaseLowQ8_ >> 3;
    const int32_t driftCoolX = -(phaseLowQ8_ >> 2);
    const int32_t scaleLow2 = static_cast<int32_t>(cfg.lowFreqScale) << 1;
    // 冷却调制场使用略偏横向拉伸的频率，更容易在相邻火舌之间形成自然分裂沟槽
    const int32_t scaleCoolX2 = (scaleLow2 * 5) >> 2;
    const int32_t scaleCoolY2 = (scaleLow2 * 3) >> 2;

    uint32_t cIdx = 0;
    for (uint16_t cy = 0; cy < ch; ++cy) {
        const int32_t nyLow  = static_cast<int32_t>(cy) * scaleLow2   + phaseLowQ8_;
        const int32_t nyCool = static_cast<int32_t>(cy) * scaleCoolY2 + ((phaseLowQ8_ * 5) >> 2);
        for (uint16_t cx = 0; cx < cw; ++cx) {
            const int32_t nxLow  = static_cast<int32_t>(cx) * scaleLow2   + driftLowX;
            const int32_t nxCool = static_cast<int32_t>(cx) * scaleCoolX2 + driftCoolX;

            coarseLowX_[cIdx] = sampleSmoothNoise2D(nxLow,  nyLow,  11u);
            coarseLowY_[cIdx] = sampleSmoothNoise2D(nxLow,  nyLow,  29u);
            coarseCool_[cIdx] = sampleSmoothNoise2D(nxCool, nyCool, 71u);
            ++cIdx;
        }
    }

    // ─────────────────────────────────────────────────────────────
    // Pass 2：全网格合成（超低频行波摇曳 + 粗网格双线性中频 + LUT 高频边缘扰动）
    // ─────────────────────────────────────────────────────────────
    const int32_t invH_Q8   = (height_ > 1) ? ((FP_ONE << 8) / (height_ - 1)) : FP_ONE;
    const int32_t swayBaseP = phaseSwayQ8_ >> 4;
    const int32_t highTimeA = phaseHighQ8_ >> 3;
    const int32_t highTimeB = (phaseHighQ8_ * 5) >> 5;
    const int32_t hfStep    = (cfg.highFreqScale >> 3) + 1;

    uint32_t idx = 0;
    for (uint16_t y = 0; y < height_; ++y) {
        // 高度因子：底部=0，顶部=256
        const int32_t heightFactorQ8 = ((height_ - 1 - y) * invH_Q8) >> 8;

        // 不同高度的横向扰动曲线：
        // - 底部（热源锚定区）仅保留约 22% 扰动，保证多股火焰根部清晰稳定
        // - 中上部逐渐放大至 100%，并在顶部加入额外自由摆动
        const int32_t turbWeightQ8 = 56 + ((heightFactorQ8 * 200) >> 8);
        const int32_t windAtRow    = (cfg.windX * (48 + ((heightFactorQ8 * 208) >> 8))) >> 8;

        // 超低频大尺度左右摇曳（双谐波行波，随高度带相位延迟，形成自然 S 形摇摆）
        const int32_t rowDelay = (heightFactorQ8 * 76) >> 8;
        const int32_t swayWave = (fastSinQ8(swayBaseP - rowDelay) * 3 +
                                  fastSinQ8(((swayBaseP * 7) >> 2) - (rowDelay << 1) + 43)) >> 2;
        const int32_t swayAtRow = (((swayWave * cfg.swayAmpX) >> 8) * (40 + ((heightFactorQ8 * 216) >> 8))) >> 8;

        const uint16_t cy  = y >> 1;
        const uint8_t  fy  = y & 1u;
        const uint32_t r0  = static_cast<uint32_t>(cy) * cw;
        const uint32_t r1  = r0 + cw;

        const int32_t yPhaseA = static_cast<int32_t>(y) * hfStep * 2 + highTimeA;
        const int32_t yPhaseB = static_cast<int32_t>(y) * hfStep * 3 + highTimeB;

        // 烟囱抽吸向心汇聚（中下段向火堆中心轻微聚拢，促使多股火焰合并成饱满火团）
        // 在底部为 0，中段达到峰值，顶部减弱以便火舌自由分叉
        const int32_t midBellQ8 = (heightFactorQ8 * (256 - heightFactorQ8)) >> 6; // [0..256] 抛物线
        const int32_t halfW     = static_cast<int32_t>(width_ >> 1);

        for (uint16_t x = 0; x < width_; ++x) {
            const uint16_t cx = x >> 1;
            const uint8_t  fx = x & 1u;

            // 从半分辨率缓存快速双线性展开中低频噪声（仅移位和加减，无乘法）
            int32_t lowX, lowY, coolN;
            if (fx == 0u && fy == 0u) {
                lowX  = coarseLowX_[r0 + cx];
                lowY  = coarseLowY_[r0 + cx];
                coolN = coarseCool_[r0 + cx];
            } else if (fx == 1u && fy == 0u) {
                lowX  = (coarseLowX_[r0 + cx] + coarseLowX_[r0 + cx + 1]) >> 1;
                lowY  = (coarseLowY_[r0 + cx] + coarseLowY_[r0 + cx + 1]) >> 1;
                coolN = (coarseCool_[r0 + cx] + coarseCool_[r0 + cx + 1]) >> 1;
            } else if (fx == 0u && fy == 1u) {
                lowX  = (coarseLowX_[r0 + cx] + coarseLowX_[r1 + cx]) >> 1;
                lowY  = (coarseLowY_[r0 + cx] + coarseLowY_[r1 + cx]) >> 1;
                coolN = (coarseCool_[r0 + cx] + coarseCool_[r1 + cx]) >> 1;
            } else {
                lowX  = (coarseLowX_[r0 + cx] + coarseLowX_[r0 + cx + 1] +
                         coarseLowX_[r1 + cx] + coarseLowX_[r1 + cx + 1]) >> 2;
                lowY  = (coarseLowY_[r0 + cx] + coarseLowY_[r0 + cx + 1] +
                         coarseLowY_[r1 + cx] + coarseLowY_[r1 + cx + 1]) >> 2;
                coolN = (coarseCool_[r0 + cx] + coarseCool_[r0 + cx + 1] +
                         coarseCool_[r1 + cx] + coarseCool_[r1 + cx + 1]) >> 2;
            }

            // 高频边缘扰动：双斜交正弦行波干涉（完全连续、极低 CPU 开销）
            const int32_t xA = static_cast<int32_t>(x) * hfStep * 3;
            const int32_t xB = static_cast<int32_t>(x) * hfStep * 2;
            const int32_t highX = (fastSinQ8(xA + yPhaseA) + fastSinQ8(-xB + yPhaseB + 64)) >> 1;
            const int32_t highY = (fastSinQ8(xB + yPhaseB + 32) - fastSinQ8(xA - yPhaseA + 96)) >> 1;

            // 向心抽吸横向分量：左侧(x < halfW)向右拉(+)，右侧(x > halfW)向左拉(-)
            const int32_t dxFromCenter = halfW - static_cast<int32_t>(x);
            const int32_t inwardPull   = (dxFromCenter * midBellQ8) >> 7;

            // 合成横向速度 vx（Q8.8：叠加真实重力反方向浮力 X 分量）
            int32_t turbX = ((lowX * cfg.lowFreqAmpX) + (highX * cfg.highFreqAmpX)) >> 8;
            turbX = (turbX * turbWeightQ8) >> 8;
            const int32_t vx = buoyBaseVx + windAtRow + swayAtRow + inwardPull + turbX;

            // 合成纵向速度 vy（Q8.8：沿真实重力反方向浮力 Y 分量，竖直正向时为负值向上）
            const int32_t turbY = ((lowY * cfg.lowFreqAmpY) + (highY * cfg.highFreqAmpY)) >> 8;
            int32_t vy = buoyBaseVy + turbY;
            if (buoyancyDirYQ8_ < -200 && vy > -32) {
                vy = -32;
            }

            // 冷却调制场：结合中频分裂噪声与少量高频边缘波纹，映射到 [-128, +127]
            int32_t cm = (coolN * 3 + highY) >> 3;
            if (cm < -128) cm = -128;
            else if (cm > 127) cm = 127;

            vx_[idx]      = static_cast<int16_t>(vx);
            vy_[idx]      = static_cast<int16_t>(vy);
            coolMod_[idx] = static_cast<int8_t>(cm);
            ++idx;
        }
    }
}

} // namespace flame
