#include "stereo.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <type_traits>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
// Also gates the #if blocks below, so it cannot become a constexpr constant.
#define ST_NEON 1 // NOLINT(cppcoreguidelines-macro-usage)
#else
#define ST_NEON 0 // NOLINT(cppcoreguidelines-macro-usage)
#endif
namespace stereo {
namespace {
using U16 = uint16_t;
constexpr U16 BAD = 4096, INF = 30000;
const float NANV = std::numeric_limits<float>::quiet_NaN();
using Clock = std::chrono::steady_clock;
double elapsed(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
void validate(int w, int h, const Params& p) {
    if (w < 16 || h < 16 || w > 8192 || h > 8192 || p.num_disp < 3 || p.num_disp > 512 || p.min_disp < -4096 ||
        p.min_disp > 4096 || (p.census != 5 && p.census != 7) || (p.paths != 4 && p.paths != 5 && p.paths != 8) ||
        (p.box != 1 && p.box != 3 && p.box != 5 && p.box != 7 && p.box != 9 && p.box != 11 && p.box != 13 &&
         p.box != 15) ||
        p.plane_radius < 0 || p.plane_radius > 12 || p.plane_gray < 0 || p.plane_gray > 255 ||
        !(p.plane_gate > 0 && p.plane_gate <= 4) || !(p.plane_alpha >= 0 && p.plane_alpha <= 1) ||
        p.recover_radius < 0 || p.recover_radius > 12 || !(p.recover_gate > 0 && p.recover_gate <= 1) ||
        (p.recover_radius && (p.lr_threshold < 0 || !p.check_radius)) ||
        (p.right_paths != 0 && p.right_paths != 1 && p.right_paths != 2 && p.right_paths != 4 && p.right_paths != 5) ||
        p.gradient_clip < 7 || p.gradient_clip > 63 || p.lr_fuse < 0 || p.lr_fuse > 4 || p.check_radius < 0 ||
        p.check_radius > 16 || !(p.check_corr >= -1 && p.check_corr <= 1) || !(p.check_var >= 0) ||
        !std::isfinite(p.check_var) || p.smooth_radius < 0 || p.smooth_radius > 8 || p.smooth_guide < 0 ||
        p.smooth_guide > 255 || !(p.smooth_gate > 0) || !std::isfinite(p.smooth_gate) || p.min_confidence < 0 ||
        p.min_confidence > 255 || p.photo_radius < 2 || p.photo_radius > 8 || p.norm_radius < 0 || p.norm_radius > 64 ||
        p.norm_gain < 1 || p.norm_gain > 16 || p.local_subpixel < 0 || p.local_subpixel > 2 || p.median_filter < 0 ||
        p.median_filter > 1 || p.bt_weight < 0 || p.bt_weight > 4 || p.ad_weight < 0 || p.ad_weight > 4 ||
        p.census_weight < 0 || p.census_weight > 4 || p.p1 < 0 || p.p2 < p.p1 || p.p2 > 512 || p.gradient_scale < 1 ||
        p.min_texture < 0 || p.min_texture > 255 || p.uniqueness_pct < 0 || p.uniqueness_pct > 100 ||
        p.speckle_size < 0 || !std::isfinite(p.lr_threshold) || !std::isfinite(p.speckle_diff) || p.speckle_diff < 0 ||
        p.memory_limit_mib == 0)
        throw std::invalid_argument("invalid dimensions or SGM parameters");
    // Box sums are divided by the side length. Keep every valid cost below BAD
    // and the eight-path sum within U16, even when combining descriptors.
    if (p.directional_bt) {
        const int max_cost =
            3 * p.gradient_clip * p.bt_weight + 15 * p.ad_weight + (p.census * p.census - 1) * p.census_weight;
        if (!p.bt_weight || max_cost * p.box >= BAD)
            throw std::invalid_argument("directional BT requires a positive BT weight and a bounded box cost");
    }
}
template <class T> std::vector<T> census(const Image& im, int k, std::vector<uint8_t>& texture) {
    int w = im.width, h = im.height, r = k / 2;
    std::vector<T> out(im.pixels.size());
    texture.assign(im.pixels.size(), 0);
    for (int y = r; y < h - r; y++)
        for (int x = r; x < w - r; x++) {
            T v = 0;
            auto c = im.pixels[y * w + x];
            int low = c, high = c;
            for (int dy = -r; dy <= r; dy++)
                for (int dx = -r; dx <= r; dx++)
                    if (dx || dy) {
                        int n = im.pixels[(y + dy) * w + x + dx];
                        v = (v << 1) | T(n < c);
                        low = std::min(low, n);
                        high = std::max(high, n);
                    }
            out[y * w + x] = v;
            texture[y * w + x] = uint8_t(high - low);
        }
    return out;
}
template <class T> inline int hamming(T x) {
    if constexpr (sizeof(T) == 4)
        return __builtin_popcount(x);
    else
        return __builtin_popcountll(x);
}
// Integer Birchfield-Tomasi distance on clipped gradients and raw intensity.
struct BTFeature {
    uint8_t v, lo, hi;
};
struct Features {
    std::vector<BTFeature> grad, diag_down, diag_up, raw;
};
Features features(const Image& im, const Params& p) {
    Features f;
    int w = im.width, h = im.height;
    size_t n = im.pixels.size();
    std::vector<uint32_t> integral;
    if (p.norm_radius && p.ad_weight) {
        integral.resize(size_t(w + 1) * (h + 1), 0);
        for (int y = 0; y < h; y++) {
            uint32_t sum = 0;
            for (int x = 0; x < w; x++) {
                sum += im.pixels[y * w + x];
                integral[size_t(y + 1) * (w + 1) + x + 1] = sum + integral[size_t(y) * (w + 1) + x + 1];
            }
        }
    }
    enum class Channel : std::uint8_t { Raw, Sobel, Horizontal, Down, Up };
    auto make = [&](Channel channel) {
        std::vector<uint8_t> v(n);
        std::vector<BTFeature> out(n);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int l = std::max(0, x - 1), r = std::min(w - 1, x + 1), u = std::max(0, y - 1),
                    b = std::min(h - 1, y + 1), i = y * w + x;
                if (channel != Channel::Raw) {
                    // Retain the three slopes separately so opposing diagonal
                    // edges cannot cancel. Doubling preserves half-pixel steps
                    // when forming the integer BT intervals below.
                    const int dx = int(im.pixels[y * w + r]) - im.pixels[y * w + l];
                    const int down = int(im.pixels[u * w + l]) - im.pixels[b * w + r];
                    const int up = int(im.pixels[b * w + l]) - im.pixels[u * w + r];
                    int g = 2 * dx;
                    if (channel == Channel::Sobel)
                        g -= down + up;
                    else if (channel == Channel::Down)
                        g = 2 * down;
                    else if (channel == Channel::Up)
                        g = 2 * up;
                    v[i] = uint8_t(std::clamp(g, -p.gradient_clip, p.gradient_clip) + p.gradient_clip);
                } else if (p.norm_radius) {
                    int x0 = std::max(0, x - p.norm_radius), x1 = std::min(w, x + p.norm_radius + 1),
                        y0 = std::max(0, y - p.norm_radius), y1 = std::min(h, y + p.norm_radius + 1);
                    int sum = integral[size_t(y1) * (w + 1) + x1] - integral[size_t(y0) * (w + 1) + x1] -
                              integral[size_t(y1) * (w + 1) + x0] + integral[size_t(y0) * (w + 1) + x0];
                    int count = (x1 - x0) * (y1 - y0), mean = (sum + count / 2) / count;
                    v[i] = uint8_t(std::max(0, std::min(255, 128 + p.norm_gain * (int(im.pixels[i]) - mean))));
                } else {
                    v[i] = im.pixels[i];
                }
            }
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int i = y * w + x, c = v[i], l = (c + v[y * w + std::max(0, x - 1)]) / 2,
                    r = (c + v[y * w + std::min(w - 1, x + 1)]) / 2;
                out[i] = {uint8_t(c), uint8_t(std::min({c, l, r})), uint8_t(std::max({c, l, r}))};
            }
        return out;
    };
    if (p.bt_weight) {
        f.grad = make(p.directional_bt ? Channel::Horizontal : Channel::Sobel);
        if (p.directional_bt) {
            f.diag_down = make(Channel::Down);
            f.diag_up = make(Channel::Up);
        }
    }
    if (p.ad_weight)
        f.raw = make(Channel::Raw);
    return f;
}
inline int bt(const BTFeature& a, const BTFeature& b) {
    int x = std::max({0, int(a.v) - b.hi, int(b.lo) - a.v});
    int y = std::max({0, int(b.v) - a.hi, int(a.lo) - b.v});
    return std::min(x, y);
}
inline int gradient_cost(const Features& a, size_t i, const Features& b, size_t j, const Params& p) {
    int cost = std::min(p.gradient_clip, bt(a.grad[i], b.grad[j]));
    if (p.directional_bt) {
        cost += std::min(p.gradient_clip, bt(a.diag_down[i], b.diag_down[j]));
        cost += std::min(p.gradient_clip, bt(a.diag_up[i], b.diag_up[j]));
    }
    return cost;
}
#if ST_NEON
inline uint8x8_t bt8(const BTFeature& a, const BTFeature* b, int sign) {
    auto v = vld3_u8(reinterpret_cast<const uint8_t*>(b));
    if (sign < 0) {
        for (int k = 0; k < 3; k++)
            v.val[k] = vrev64_u8(v.val[k]);
    }
    auto av = vdup_n_u8(a.v), al = vdup_n_u8(a.lo), ah = vdup_n_u8(a.hi);
    auto x = vmax_u8(vqsub_u8(av, v.val[2]), vqsub_u8(v.val[1], av));
    auto y = vmax_u8(vqsub_u8(v.val[0], ah), vqsub_u8(al, v.val[0]));
    return vmin_u8(x, y);
}
inline uint8x8_t gradient_cost8(const Features& a, size_t i, const Features& b, size_t j, int sign, const Params& p) {
    const auto cap = vdup_n_u8(p.gradient_clip);
    auto cost = vmin_u8(bt8(a.grad[i], b.grad.data() + j, sign), cap);
    if (p.directional_bt) {
        // Three capped distances total at most 3 * 63, so byte addition is exact.
        cost = vadd_u8(cost, vmin_u8(bt8(a.diag_down[i], b.diag_down.data() + j, sign), cap));
        cost = vadd_u8(cost, vmin_u8(bt8(a.diag_up[i], b.diag_up.data() + j, sign), cap));
    }
    return cost;
}
#endif
inline unsigned divide_box(unsigned v, int b) {
    switch (b) {
    case 3:
        return (v + 1) / 3;
    case 5:
        return (v + 2) / 5;
    case 7:
        return (v + 3) / 7;
    case 9:
        return (v + 4) / 9;
    case 11:
        return (v + 5) / 11;
    case 13:
        return (v + 6) / 13;
    case 15:
        return (v + 7) / 15;
    default:
        return v;
    }
}
// valid disparities are contiguous, descriptor borders never treated as
// matches.
template <class T>
void costs(const std::vector<T>& a, const std::vector<T>& b, int w, int h, int x, int y, int sign, const Params& p,
           U16* c, int& lo, int& hi) {
    int D = p.num_disp, r = p.census / 2;
    std::fill(c, c + D, BAD);
    lo = 1;
    hi = 0;
    if (x < r || x >= w - r || y < r || y >= h - r)
        return;
    int minD = sign < 0 ? x - (w - r - 1) : r - x, maxD = sign < 0 ? x - r : w - r - 1 - x;
    lo = std::max(0, minD - p.min_disp);
    hi = std::min(D - 1, maxD - p.min_disp);
    if (lo > hi)
        return;
    if (!p.census_weight) {
        std::fill(c + lo, c + hi + 1, 0);
        return;
    }
    T av = a[y * w + x];
    int j = lo;
    const T* row = b.data() + y * w;
#if ST_NEON
    if (p.neon) {
        if constexpr (sizeof(T) == 4) {
            uint32x4_t aa = vdupq_n_u32(av);
            for (; j + 3 <= hi; j += 4) {
                int q = x + sign * (p.min_disp + j);
                auto bb = vld1q_u32(row + q - (sign < 0 ? 3 : 0));
                if (sign < 0) {
                    bb = vrev64q_u32(bb);
                    bb = vcombine_u32(vget_high_u32(bb), vget_low_u32(bb));
                }
                auto counts = vpaddlq_u16(vpaddlq_u8(vcntq_u8(vreinterpretq_u8_u32(veorq_u32(aa, bb)))));
                vst1_u16(c + j, vmovn_u32(counts));
            }
        } else {
            uint64x2_t aa = vdupq_n_u64(av);
            for (; j + 1 <= hi; j += 2) {
                int q = x + sign * (p.min_disp + j);
                auto bb = vld1q_u64(row + q - (sign < 0 ? 1 : 0));
                if (sign < 0)
                    bb = vextq_u64(bb, bb, 1);
                auto counts = vpaddlq_u32(vpaddlq_u16(vpaddlq_u8(vcntq_u8(vreinterpretq_u8_u64(veorq_u64(aa, bb))))));
                c[j] = static_cast<U16>(vgetq_lane_u64(counts, 0));
                c[j + 1] = static_cast<U16>(vgetq_lane_u64(counts, 1));
            }
        }
    }
#endif
    for (; j <= hi; j++)
        c[j] = static_cast<U16>(hamming(T(av ^ row[x + sign * (p.min_disp + j)])));
}
// Hirschmuller normalized recurrence. prev/out have guard disparities at
// indices 0,D+1.
U16 path_step(const U16* prev, U16 prev_min, const U16* c, U16* out, int D, int p1, int p2, bool neon,
              U16* sum = nullptr) {
    out[0] = out[D + 1] = INF;
    U16 m = INF;
    int j = 0;
    if (!prev) {
        for (; j < D; j++) {
            out[j + 1] = c[j];
            if (sum)
                sum[j] += c[j];
            m = std::min(m, c[j]);
        }
        return m;
    }
#if ST_NEON
    if (neon) {
        auto v1 = vdupq_n_u16(p1), v2 = vdupq_n_u16(prev_min + p2), vm = vdupq_n_u16(prev_min), minv = vdupq_n_u16(INF);
        for (; j + 8 <= D; j += 8) {
            auto v = vminq_u16(vld1q_u16(prev + j + 1), vaddq_u16(vld1q_u16(prev + j), v1));
            v = vminq_u16(v, vaddq_u16(vld1q_u16(prev + j + 2), v1));
            v = vminq_u16(v, v2);
            v = vaddq_u16(vsubq_u16(v, vm), vld1q_u16(c + j));
            vst1q_u16(out + j + 1, v);
            if (sum)
                vst1q_u16(sum + j, vaddq_u16(vld1q_u16(sum + j), v));
            minv = vminq_u16(minv, v);
        }
        auto t = vmin_u16(vget_low_u16(minv), vget_high_u16(minv));
        t = vpmin_u16(t, t);
        t = vpmin_u16(t, t);
        m = vget_lane_u16(t, 0);
    }
#else
    (void)neon;
#endif
    for (; j < D; j++) {
        int a = std::min({int(prev[j + 1]), int(prev[j]) + p1, int(prev[j + 2]) + p1, int(prev_min) + p2});
        U16 v = U16(c[j] + a - prev_min);
        out[j + 1] = v;
        if (sum)
            sum[j] += v;
        m = std::min(m, v);
    }
    return m;
}
// The centre is a local minimum. Equal-slope lines model a V-shaped
// absolute-difference cost, while the original quadratic uses both rises.
float subpixel_offset(float a, float b, float c, const Params& p) {
    const float den = p.equiangular_subpixel ? std::max(a, c) - b : a + c - 2 * b;
    return den > 0 ? std::clamp(0.5f * (a - c) / den, -0.5f, 0.5f) : 0.f;
}
void select(const U16* s, int lo, int hi, const Params& p, float& d, uint8_t& confidence) {
    if (hi - lo < 2)
        return;
    auto range_min = [&](int a, int b) {
        U16 m = 65535;
        int j = a;
#if ST_NEON
        if (p.neon) {
            auto v = vdupq_n_u16(65535);
            for (; j + 7 <= b; j += 8)
                v = vminq_u16(v, vld1q_u16(s + j));
            auto t = vmin_u16(vget_low_u16(v), vget_high_u16(v));
            t = vpmin_u16(t, t);
            t = vpmin_u16(t, t);
            m = vget_lane_u16(t, 0);
        }
#endif
        for (; j <= b; j++)
            m = std::min(m, s[j]);
        return int(m);
    };
    int minimum = range_min(lo, hi), best = lo;
    while (s[best] != minimum)
        ++best;
    int second = std::min(range_min(lo, best - 2), range_min(best + 2, hi));
    if (second == 65535)
        return;
    int gap = second - s[best];
    if (gap < 2 || gap * 100 <= int(s[best]) * p.uniqueness_pct)
        return;
    float delta = 0;
    if (p.subpixel && best > lo && best < hi)
        delta = subpixel_offset(s[best - 1], s[best], s[best + 1], p);
    d = p.min_disp + best + delta;
    confidence = uint8_t(std::min(255, gap * 255 / std::max(1, second)));
}
// Optional symmetric fractional shift, local zero-mean NCC. Never fills invalid
// pixels. Keep the integer SGM winner, refine only inside its +/-0.5-pixel
// basin.
float photo_refinement(const Image& a, const Image& b, int x, int y, int sign, float d, const Params& p) {
    int w = a.width, di = int(std::lround(d));
    int q = x + sign * di, rad = p.photo_radius;
    float N = float((2 * rad + 1) * (2 * rad + 1));
    if (y < rad || y >= a.height - rad || x < rad + 1 || x >= w - rad - 1 || q < rad + 1 || q >= w - rad - 1 ||
        di <= p.min_disp || di >= p.min_disp + p.num_disp - 1)
        return d;
    auto score = [&](float t) {
        float sa = 0, sb = 0, aa = 0, bb = 0, ab = 0;
        float da = -sign * t * 0.5f, db = sign * t * 0.5f;
        auto sample = [](const uint8_t* row, int i, float z) {
            return z < 0 ? row[i] + (-z) * (int(row[i - 1]) - int(row[i]))
                         : row[i] + z * (int(row[i + 1]) - int(row[i]));
        };
        for (int dy = -rad; dy <= rad; dy++) {
            const auto* ra = a.pixels.data() + (y + dy) * w;
            const auto* rb = b.pixels.data() + (y + dy) * w;
            for (int dx = -rad; dx <= rad; dx++) {
                float u = sample(ra, x + dx, da), v = sample(rb, q + dx, db);
                sa += u;
                sb += v;
                aa += u * u;
                bb += v * v;
                ab += u * v;
            }
        }
        float va = aa - sa * sa / N, vb = bb - sb * sb / N;
        if (va < 4 * N || vb < 4 * N)
            return 2.f;
        float corr = (ab - sa * sb / N) / std::sqrt(va * vb);
        return 1.f - std::max(-1.f, std::min(1.f, corr));
    };
    float cm = score(-.5f), c0 = score(0), cp = score(.5f), den = cm + cp - 2 * c0;
    if (den < .001f || std::min({cm, c0, cp}) > .25f)
        return d;
    float t = std::max(-.5f, std::min(.5f, .25f * (cm - cp) / den));
    if (score(t) > score(d - di) + .001f)
        return d;
    return di + t;
}
struct DirectionResult {
    std::vector<float> d;
    std::vector<uint8_t> conf;
};
template <class T>
DirectionResult solve(const Image& ref, const Image& target, const std::vector<T>& a, const std::vector<T>& b,
                      const std::vector<uint8_t>& texture, const Features& fa, const Features& fb, int sign,
                      const Params& p) {
    int w = ref.width, h = ref.height, D = p.num_disp, K = D + 2;
    const int paths = sign > 0 && p.right_paths ? p.right_paths : p.paths;
    int penalty_lut[256];
    for (int i = 0; i < 256; i++)
        penalty_lut[i] = std::max(p.p1, p.p2 / (1 + i / p.gradient_scale));
    size_t n = size_t(w) * h;
    DirectionResult result{std::vector<float>(n, NANV), std::vector<uint8_t>(n, 0)};
    std::vector<U16> vol;
    if (paths == 8)
        vol.resize(n * D);
    // three cross-row paths (up-left, up, up-right); fourth path is horizontal.
    std::vector<U16> prev(3 * size_t(w) * K), curr(prev.size()), pm(3 * w), cm(3 * w), hp(K), hc(K), c(D), sum(D);
    auto raw_cost = [&](int x, int y, U16* dst, int& lo, int& hi) {
        size_t pos = size_t(y) * w + x;
        if (p.bt_weight == 1 && !p.ad_weight && !p.census_weight) {
            const int rad = p.census / 2;
            lo = 1;
            hi = 0;
            if (x >= rad && x < w - rad && y >= rad && y < h - rad) {
                const int mn = sign < 0 ? x - (w - rad - 1) : rad - x;
                const int mx = sign < 0 ? x - rad : w - rad - 1 - x;
                lo = std::max(0, mn - p.min_disp);
                hi = std::min(D - 1, mx - p.min_disp);
            }
            if (lo > hi) {
                std::fill(dst, dst + D, BAD);
                return;
            }
            std::fill(dst, dst + lo, BAD);
            std::fill(dst + hi + 1, dst + D, BAD);
            int j = lo;
#if ST_NEON
            if (p.neon) {
                for (; j + 7 <= hi; j += 8) {
                    int q = x + sign * (p.min_disp + j) - (sign < 0 ? 7 : 0);
                    auto v = gradient_cost8(fa, pos, fb, size_t(y) * w + q, sign, p);
                    vst1q_u16(dst + j, vmovl_u8(v));
                }
            }
#endif
            for (; j <= hi; j++)
                dst[j] = U16(gradient_cost(fa, pos, fb, size_t(y) * w + x + sign * (p.min_disp + j), p));
            return;
        }
        costs(a, b, w, h, x, y, sign, p, dst, lo, hi);
        if (p.bt_weight || p.ad_weight || p.census_weight != 1) {
            int j = lo;
#if ST_NEON
            if (p.neon)
                for (; j + 7 <= hi; j += 8) {
                    int q = x + sign * (p.min_disp + j) - (sign < 0 ? 7 : 0);
                    size_t qi = size_t(y) * w + q;
                    auto v = vmulq_n_u16(vld1q_u16(dst + j), p.census_weight);
                    if (p.bt_weight) {
                        auto b8 = gradient_cost8(fa, pos, fb, qi, sign, p);
                        v = vaddq_u16(v, vmulq_n_u16(vmovl_u8(b8), p.bt_weight));
                    }
                    if (p.ad_weight) {
                        auto b8 = vshr_n_u8(vmin_u8(bt8(fa.raw[pos], fb.raw.data() + qi, sign), vdup_n_u8(63)), 2);
                        v = vaddq_u16(v, vmulq_n_u16(vmovl_u8(b8), p.ad_weight));
                    }
                    vst1q_u16(dst + j, v);
                }
#endif
            for (; j <= hi; j++) {
                size_t q = size_t(y) * w + x + sign * (p.min_disp + j);
                int v = p.census_weight * dst[j];
                if (p.bt_weight)
                    v += p.bt_weight * gradient_cost(fa, pos, fb, q, p);
                if (p.ad_weight)
                    v += p.ad_weight * (std::min(63, bt(fa.raw[pos], fb.raw[q])) / 4);
                dst[j] = U16(v);
            }
        }
    };
    int br = p.box / 2;
    std::vector<U16> boxrows(p.box > 1 ? size_t(p.box) * w * D : 0), rawrow(p.box > 1 ? size_t(w) * D : 0);
    std::vector<int> tags(p.box, -1);
    std::vector<uint32_t> vertical(p.box > 1 ? size_t(w) * D : 0);
    auto prepare_row = [&](int y) {
        if (y < 0 || y >= h)
            return;
        int slot = y % p.box;
        if (tags[slot] == y)
            return;
        U16* old = boxrows.data() + size_t(slot) * w * D;
        auto update_vertical = [&](const U16* row, bool subtract) {
            size_t i = 0;
#if ST_NEON
            if (p.neon)
                for (; i + 8 <= vertical.size(); i += 8) {
                    auto v = vld1q_u16(row + i);
                    auto a = vld1q_u32(vertical.data() + i), b = vld1q_u32(vertical.data() + i + 4);
                    auto lo = vmovl_u16(vget_low_u16(v)), hi = vmovl_u16(vget_high_u16(v));
                    vst1q_u32(vertical.data() + i, subtract ? vsubq_u32(a, lo) : vaddq_u32(a, lo));
                    vst1q_u32(vertical.data() + i + 4, subtract ? vsubq_u32(b, hi) : vaddq_u32(b, hi));
                }
#endif
            for (; i < vertical.size(); i++)
                if (subtract)
                    vertical[i] -= row[i];
                else
                    vertical[i] += row[i];
        };
        if (tags[slot] >= 0)
            update_vertical(old, true);
        tags[slot] = y;
        for (int x = 0; x < w; x++) {
            int lo, hi;
            raw_cost(x, y, rawrow.data() + size_t(x) * D, lo, hi);
        }
        U16* dst = boxrows.data() + size_t(slot) * w * D;
        for (int j = 0; j < D; j++) {
            unsigned v = 0;
            for (int dx = 0; dx < p.box; dx++)
                v += rawrow[size_t(dx) * D + j];
            dst[size_t(br) * D + j] = U16(v);
        }
        for (int x = br + 1; x < w - br; x++) {
            const U16* a = dst + size_t(x - 1) * D;
            const U16* l = rawrow.data() + size_t(x - br - 1) * D;
            const U16* r = rawrow.data() + size_t(x + br) * D;
            U16* z = dst + size_t(x) * D;
            int j = 0;
#if ST_NEON
            if (p.neon)
                for (; j + 8 <= D; j += 8)
                    vst1q_u16(z + j, vaddq_u16(vsubq_u16(vld1q_u16(a + j), vld1q_u16(l + j)), vld1q_u16(r + j)));
#endif
            for (; j < D; j++)
                z[j] = U16(a[j] - l[j] + r[j]);
        }
        update_vertical(dst, false);
    };
    // Fifth path: cache just one row, then scan it in the opposite horizontal
    // direction.
    std::vector<U16> rowcost((paths == 5 || paths == 2) ? size_t(w) * D : 0), rowsum(rowcost.size());
    std::vector<int> rowlo((paths == 5 || paths == 2) ? w : 0), rowhi(rowlo.size());
    auto choose = [&](int x, int y, size_t pos, int lo, int hi) {
        if (texture[pos] >= p.min_texture) {
            select(sum.data(), lo, hi, p, result.d[pos], result.conf[pos]);
            if (p.subpixel && p.local_subpixel && std::isfinite(result.d[pos])) {
                float v = result.d[pos];
                int j = int(v >= 0 ? v + .5f : v - .5f) - p.min_disp;
                if (j > lo && j < hi) {
                    float aa = c[j - 1], bb = c[j], cc = c[j + 1], den = aa + cc - 2 * bb;
                    if (den > 0 && bb <= aa && bb <= cc) {
                        float local = subpixel_offset(aa, bb, cc, p);
                        float d = p.min_disp + j + local;
                        result.d[pos] = p.local_subpixel == 2 ? d : .5f * (d + result.d[pos]);
                    }
                }
            }
            if (p.subpixel && p.photo_refine && std::isfinite(result.d[pos]))
                result.d[pos] = photo_refinement(ref, target, x, y, sign, result.d[pos], p);
        }
    };
    for (int pass = 0; pass < (paths == 8 ? 2 : 1); pass++) {
        std::fill(tags.begin(), tags.end(), -1);
        std::fill(vertical.begin(), vertical.end(), 0);
        int step = pass ? -1 : 1;
        int y0 = pass ? h - 1 : 0, x0 = pass ? w - 1 : 0;
        for (int yi = 0; yi < h; yi++) {
            int y = y0 + step * yi;
            U16 hm = 0;
            if (p.box > 1)
                for (int dy = -br; dy <= br; dy++)
                    prepare_row(y + dy);
            for (int xi = 0; xi < w; xi++) {
                int x = x0 + step * xi;
                size_t pos = size_t(y) * w + x;
                int lo, hi;
                if (p.box == 1)
                    raw_cost(x, y, c.data(), lo, hi);
                else {
                    int rad = p.census / 2 + br;
                    lo = 1;
                    hi = 0;
                    std::fill(c.begin(), c.end(), BAD);
                    if (x >= rad && x < w - rad && y >= rad && y < h - rad) {
                        int mn = sign < 0 ? x - (w - rad - 1) : rad - x, mx = sign < 0 ? x - rad : w - rad - 1 - x;
                        lo = std::max(0, mn - p.min_disp);
                        hi = std::min(D - 1, mx - p.min_disp);
                        int j = lo;
#if ST_NEON
                        if (p.neon && p.box == 5)
                            for (; j + 7 <= hi; j += 8) {
                                const auto* v = vertical.data() + size_t(x) * D + j;
                                auto a = vaddq_u32(vld1q_u32(v), vdupq_n_u32(2));
                                auto b = vaddq_u32(vld1q_u32(v + 4), vdupq_n_u32(2));
                                auto aa = vmull_n_u16(vmovn_u32(a), 52429), bb = vmull_n_u16(vmovn_u32(b), 52429);
                                vst1q_u16(c.data() + j, vcombine_u16(vshrn_n_u32(vshrq_n_u32(aa, 16), 2),
                                                                     vshrn_n_u32(vshrq_n_u32(bb, 16), 2)));
                            }
#endif
                        for (; j <= hi; j++)
                            c[j] = U16(divide_box(vertical[size_t(x) * D + j], p.box));
                    }
                }
                std::fill(sum.begin(), sum.end(), 0);
                auto p2_for = [&](size_t q) {
                    int diff = std::abs(int(ref.pixels[pos]) - int(ref.pixels[q]));
                    return penalty_lut[diff];
                };
                hm = path_step(xi ? hp.data() : nullptr, hm, c.data(), hc.data(), D, p.p1,
                               xi ? p2_for(size_t(y) * w + x - step) : p.p2, p.neon, sum.data());
                hp.swap(hc);
                for (int k = 0; k < (paths >= 4 ? 3 : 0); k++) {
                    int px = x + (k - 1) * step;
                    size_t idx = size_t(k) * w + x;
                    bool ok = yi && px >= 0 && px < w;
                    size_t pi = size_t(k) * w + (ok ? px : 0);
                    U16* out = curr.data() + idx * K;
                    cm[idx] = path_step(ok ? prev.data() + pi * K : nullptr, ok ? pm[pi] : 0, c.data(), out, D, p.p1,
                                        ok ? p2_for(size_t(y - step) * w + px) : p.p2, p.neon, sum.data());
                }
                if (paths == 8 && !pass) {
                    std::copy(sum.begin(), sum.end(), vol.data() + pos * D);
                    continue;
                }
                if (pass) {
                    const U16* v = vol.data() + pos * D;
                    for (int j = 0; j < D; j++)
                        sum[j] += v[j];
                }
                if ((paths == 5 || paths == 2)) {
                    std::copy(c.begin(), c.end(), rowcost.data() + size_t(x) * D);
                    std::copy(sum.begin(), sum.end(), rowsum.data() + size_t(x) * D);
                    rowlo[x] = lo;
                    rowhi[x] = hi;
                } else {
                    choose(x, y, pos, lo, hi);
                }
            }
            if ((paths == 5 || paths == 2)) {
                U16 m = 0;
                for (int xi = 0; xi < w; xi++) {
                    int x = x0 + step * (w - 1 - xi);
                    size_t pos = size_t(y) * w + x;
                    const U16* raw = rowcost.data() + size_t(x) * D;
                    const U16* acc = rowsum.data() + size_t(x) * D;
                    int penalty = p.p2;
                    if (xi) {
                        int diff = std::abs(int(ref.pixels[pos]) - int(ref.pixels[size_t(y) * w + x + step]));
                        penalty = penalty_lut[diff];
                    }
                    m = path_step(xi ? hp.data() : nullptr, m, raw, hc.data(), D, p.p1, penalty, p.neon);
                    int j = 0;
#if ST_NEON
                    if (p.neon)
                        for (; j + 8 <= D; j += 8)
                            vst1q_u16(sum.data() + j, vaddq_u16(vld1q_u16(acc + j), vld1q_u16(hc.data() + j + 1)));
#endif
                    for (; j < D; j++)
                        sum[j] = acc[j] + hc[j + 1];
                    hp.swap(hc);
                    std::copy(raw, raw + D, c.begin());
                    choose(x, y, pos, rowlo[x], rowhi[x]);
                }
            }
            prev.swap(curr);
            pm.swap(cm);
        }
    }
    return result;
}
void speckles(DirectionResult& v, int w, int h, const Params& p) {
    if (p.speckle_size <= 1)
        return;
    size_t n = v.d.size();
    std::vector<uint8_t> seen(n, 0);
    std::vector<int> queue;
    queue.reserve(n);
    for (size_t i = 0; i < n; i++)
        if (!seen[i] && std::isfinite(v.d[i])) {
            queue.clear();
            queue.push_back(int(i));
            seen[i] = 1;
            for (size_t q = 0; q < queue.size(); q++) {
                int j = queue[q], x = j % w, y = j / w;
                int nb[] = {x ? j - 1 : -1, x + 1 < w ? j + 1 : -1, y ? j - w : -1, y + 1 < h ? j + w : -1};
                for (int k : nb)
                    if (k >= 0 && !seen[k] && std::isfinite(v.d[k]) && std::abs(v.d[j] - v.d[k]) <= p.speckle_diff) {
                        seen[k] = 1;
                        queue.push_back(k);
                    }
            }
            if (queue.size() < size_t(p.speckle_size))
                for (int j : queue) {
                    v.d[j] = NANV;
                    v.conf[j] = 0;
                }
        }
}
// Local photometric validation using disparity-warped right image; no reference
// depth.
void photometric_check(DirectionResult& l, const Image& left, const Image& right, const Params& p) {
    int w = left.width, h = left.height, r = p.check_radius;
    if (!r)
        return;
    std::vector<uint8_t> warped(l.d.size()), ok(l.d.size());
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            size_t i = size_t(y) * w + x;
            float d = l.d[i], q = x - d;
            if (!std::isfinite(d) || q < 0 || q >= w - 1)
                continue;
            int j = int(q);
            float a = right.pixels[size_t(y) * w + j], b = right.pixels[size_t(y) * w + j + 1];
            warped[i] = uint8_t(a + (q - j) * (b - a) + .5f);
            ok[i] = 1;
        }
    struct S {
        int n = 0, a = 0, b = 0, aa = 0, bb = 0, ab = 0;
        void add(const S& x, int k) {
            n += k * x.n;
            a += k * x.a;
            b += k * x.b;
            aa += k * x.aa;
            bb += k * x.bb;
            ab += k * x.ab;
        }
    };
    std::vector<S> cols(w);
    auto row = [&](int y, int k) {
        if (y < 0 || y >= h)
            return;
        for (int x = 0; x < w; x++) {
            size_t i = size_t(y) * w + x;
            if (!ok[i])
                continue;
            int a = left.pixels[i], b = warped[i];
            cols[x].add(S{1, a, b, a * a, b * b, a * b}, k);
        }
    };
    for (int y = 0; y <= r; y++)
        row(y, 1);
    for (int y = 0; y < h; y++) {
        S s;
        for (int x = 0; x <= r && x < w; x++)
            s.add(cols[x], 1);
        for (int x = 0; x < w; x++) {
            size_t i = size_t(y) * w + x;
            if (ok[i] && s.n >= 5) {
                double aa = double(s.n) * s.aa - double(s.a) * s.a, bb = double(s.n) * s.bb - double(s.b) * s.b,
                       ab = double(s.n) * s.ab - double(s.a) * s.b;
                double vmin = double(p.check_var) * s.n * s.n;
                if (aa < vmin || bb < vmin || ab < p.check_corr * std::sqrt(std::max(0.0, aa * bb))) {
                    l.d[i] = NANV;
                    l.conf[i] = 0;
                }
            }
            if (x - r >= 0)
                s.add(cols[x - r], -1);
            if (x + r + 1 < w)
                s.add(cols[x + r + 1], 1);
        }
        row(y - r, -1);
        row(y + r + 1, 1);
    }
}
void local_plane(DirectionResult& l, const Image& im, const Params& p) {
    int w = im.width, h = im.height, r = p.plane_radius;
    if (!r)
        return;
    auto out = l.d;
    int step = r >= 4 ? 2 : 1;
    for (int y = r; y < h - r; y++)
        for (int x = r; x < w - r; x++) {
            size_t i = size_t(y) * w + x;
            float center = l.d[i];
            if (!std::isfinite(center))
                continue;
            float n = 0, sx = 0, sy = 0, sz = 0, xx = 0, yy = 0, xy = 0, xz = 0, yz = 0, zz = 0;
            int count = 0;
            for (int dy = -r; dy <= r; dy += step)
                for (int dx = -r; dx <= r; dx += step) {
                    size_t j = size_t(y + dy) * w + x + dx;
                    float v = l.d[j] - center;
                    if (!std::isfinite(v) || std::abs(v) > p.plane_gate ||
                        std::abs(int(im.pixels[j]) - int(im.pixels[i])) > p.plane_gray)
                        continue;
                    float a = 1.f + l.conf[j] / 128.f;
                    n += a;
                    sx += a * dx;
                    sy += a * dy;
                    sz += a * v;
                    xx += a * dx * dx;
                    yy += a * dy * dy;
                    xy += a * dx * dy;
                    xz += a * dx * v;
                    yz += a * dy * v;
                    zz += a * v * v;
                    count++;
                }
            if (count < 12)
                continue;
            float inv = 1.f / n, mx = sx * inv, my = sy * inv, mz = sz * inv;
            xx -= sx * mx;
            yy -= sy * my;
            xy -= sx * my;
            xz -= sx * mz;
            yz -= sy * mz;
            float det = xx * yy - xy * xy;
            if (det < 1)
                continue;
            float a = (yy * xz - xy * yz) / det, b = (xx * yz - xy * xz) / det, c = mz - a * mx - b * my;
            float residual = std::max(0.f, (zz - sz * mz - a * xz - b * yz) * inv);
            if (std::abs(a) > .15f || std::abs(b) > .15f || std::abs(c) > p.plane_gate || residual > .12f)
                continue;
            const float updated = center + p.plane_alpha * c;
            if (updated >= p.min_disp && updated <= p.min_disp + p.num_disp - 1)
                out[i] = updated;
        }
    l.d.swap(out);
}
// Recover only LR-validated candidates discarded by photometric_check, never
// invent new depth.
void recover_seeds(DirectionResult& l, const DirectionResult& before, const Image& im, const Params& p) {
    int r = p.recover_radius, w = im.width, h = im.height;
    if (!r)
        return;
    auto out = l.d;
    auto conf = l.conf;
    for (int y = r; y < h - r; y++)
        for (int x = r; x < w - r; x++) {
            size_t i = size_t(y) * w + x;
            float center = before.d[i];
            if (std::isfinite(l.d[i]) || !std::isfinite(center))
                continue;
            int n = 0, agree = 0, quadrants = 0;
            float sum = 0;
            for (int dy = -r; dy <= r; dy++)
                for (int dx = -r; dx <= r; dx++) {
                    size_t j = size_t(y + dy) * w + x + dx;
                    float v = l.d[j];
                    if (!std::isfinite(v) || std::abs(int(im.pixels[j]) - int(im.pixels[i])) > p.plane_gray)
                        continue;
                    n++;
                    if (std::abs(v - center) > p.recover_gate)
                        continue;
                    agree++;
                    sum += v;
                    quadrants |= 1 << ((dy >= 0 ? 2 : 0) + (dx >= 0 ? 1 : 0));
                }
            if (agree >= std::max(8, r * r / 2) && agree * 5 >= n * 4 && __builtin_popcount(unsigned(quadrants)) >= 3) {
                out[i] = .5f * (center + sum / agree);
                conf[i] = before.conf[i] / 2;
            }
        }
    l.d.swap(out);
    l.conf.swap(conf);
}
template <class T> Result run(const Image& left, const Image& right, const Params& p) {
    Result out;
    int w = left.width, h = left.height;
    out.width = w;
    out.height = h;
    out.workspace_estimate = estimate_workspace(w, h, p);
    out.neon_used = ST_NEON && p.neon;
    auto t = Clock::now();
    std::vector<uint8_t> ta, tb;
    std::vector<T> a, b;
    if (p.census_weight || p.min_texture) {
        a = census<T>(left, p.census, ta);
        b = census<T>(right, p.census, tb);
    } else {
        ta.assign(left.pixels.size(), 0);
        tb.assign(right.pixels.size(), 0);
    }
    auto fa = features(left, p), fb = features(right, p);
    out.timing.census_ms = elapsed(t);
    t = Clock::now();
    auto l = solve(left, right, a, b, ta, fa, fb, -1, p);
    out.timing.left_ms = elapsed(t);
    if (p.lr_threshold >= 0) {
        t = Clock::now();
        auto r = solve(right, left, b, a, tb, fb, fa, 1, p);
        out.timing.right_ms = elapsed(t);
        t = Clock::now();
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                size_t i = size_t(y) * w + x;
                float d = l.d[i];
                if (!std::isfinite(d))
                    continue;
                float xr = x - d;
                bool ok = false;
                if (xr >= 0 && xr <= w - 1) {
                    int j = int(xr), k = std::min(w - 1, j + 1);
                    float u = r.d[size_t(y) * w + j], v = r.d[size_t(y) * w + k];
                    float rr = NANV;
                    if (std::isfinite(u) && std::isfinite(v) && std::abs(u - v) <= std::max(1.0f, p.lr_threshold))
                        rr = u + (xr - j) * (v - u);
                    else
                        rr = r.d[size_t(y) * w + int(xr + .5f)];
                    ok = std::isfinite(rr) && std::abs(rr - d) <= p.lr_threshold;
                    // Fuse only mutually consistent subpixel estimates, not occlusions.
                    if (ok && p.lr_fuse && std::abs(rr - d) <= .75f)
                        l.d[i] = d + (rr - d) * (p.lr_fuse * .25f);
                }
                if (!ok) {
                    l.d[i] = NANV;
                    l.conf[i] = 0;
                }
            }
        out.timing.filter_ms = elapsed(t);
    }
    t = Clock::now();
    if (p.median_filter) {
        auto filtered = l.d;
        for (int y = 1; y < h - 1; y++)
            for (int x = 1; x < w - 1; x++) {
                size_t i = size_t(y) * w + x;
                if (!std::isfinite(l.d[i]))
                    continue;
                float v[9];
                int n = 0;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        float d = l.d[size_t(y + dy) * w + x + dx];
                        if (std::isfinite(d) && std::abs(d - l.d[i]) <= 1.5f)
                            v[n++] = d;
                    }
                if (n >= 5) {
                    std::sort(v, v + n);
                    filtered[i] = v[n / 2];
                }
            }
        l.d.swap(filtered);
    }
    if (p.smooth_radius) {
        auto filtered = l.d;
        int rad = p.smooth_radius;
        for (int y = rad; y < h - rad; y++)
            for (int x = rad; x < w - rad; x++) {
                size_t i = size_t(y) * w + x;
                float center = l.d[i];
                if (!std::isfinite(center))
                    continue;
                float sum = 0, weight = 0;
                int count = 0;
#if ST_NEON
                float32x4_t sv = vdupq_n_f32(0), wv = vdupq_n_f32(0);
                uint32x4_t nv = vdupq_n_u32(0);
                const auto mid = vdupq_n_f32(center), gate = vdupq_n_f32(p.smooth_gate);
                const auto gray = vdup_n_u8(left.pixels[i]), glim = vdup_n_u8(p.smooth_guide);
#endif
                for (int dy = -rad; dy <= rad; dy++) {
                    int dx = -rad;
#if ST_NEON
                    if (p.neon)
                        for (; dx + 7 <= rad; dx += 8) {
                            size_t j = size_t(y + dy) * w + x + dx;
                            auto gm = vmovl_u8(vcle_u8(vabd_u8(vld1_u8(left.pixels.data() + j), gray), glim));
                            auto cw = vmovl_u8(vld1_u8(l.conf.data() + j));
                            for (int half = 0; half < 2; half++) {
                                auto d = vld1q_f32(l.d.data() + j + 4 * half);
                                auto g = vmovl_u16(half ? vget_high_u16(gm) : vget_low_u16(gm));
                                auto valid = vandq_u32(vceqq_u32(g, vdupq_n_u32(255)),
                                                       vcleq_f32(vabsq_f32(vsubq_f32(d, mid)), gate));
                                auto c = vmovl_u16(half ? vget_high_u16(cw) : vget_low_u16(cw));
                                auto a = vaddq_f32(vdupq_n_f32(1), vmulq_n_f32(vcvtq_f32_u32(c), 1.f / 32.f));
                                a = vbslq_f32(valid, a, vdupq_n_f32(0));
                                d = vbslq_f32(valid, d, vdupq_n_f32(0));
                                sv = vaddq_f32(sv, vmulq_f32(a, d));
                                wv = vaddq_f32(wv, a);
                                nv = vaddq_u32(nv, vshrq_n_u32(valid, 31));
                            }
                        }
#endif
                    for (; dx <= rad; dx++) {
                        size_t j = size_t(y + dy) * w + x + dx;
                        float d = l.d[j];
                        if (!std::isfinite(d) || std::abs(d - center) > p.smooth_gate ||
                            std::abs(int(left.pixels[i]) - int(left.pixels[j])) > p.smooth_guide)
                            continue;
                        float a = 1.f + float(l.conf[j]) / 32.f;
                        sum += a * d;
                        weight += a;
                        count++;
                    }
                }
#if ST_NEON
                auto s2 = vadd_f32(vget_low_f32(sv), vget_high_f32(sv));
                auto w2 = vadd_f32(vget_low_f32(wv), vget_high_f32(wv));
                auto n2 = vadd_u32(vget_low_u32(nv), vget_high_u32(nv));
                sum += vget_lane_f32(s2, 0) + vget_lane_f32(s2, 1);
                weight += vget_lane_f32(w2, 0) + vget_lane_f32(w2, 1);
                count += vget_lane_u32(n2, 0) + vget_lane_u32(n2, 1);
#endif
                if (count >= 5)
                    filtered[i] = sum / weight;
            }
        l.d.swap(filtered);
    }
    if (p.min_confidence)
        for (size_t i = 0; i < l.d.size(); i++)
            if (l.conf[i] < p.min_confidence) {
                l.d[i] = NANV;
                l.conf[i] = 0;
            }
    DirectionResult before;
    if (p.recover_radius)
        before = l;
    photometric_check(l, left, right, p);
    if (p.recover_radius)
        recover_seeds(l, before, left, p);
    local_plane(l, left, p);
    speckles(l, w, h, p);
    out.timing.filter_ms += elapsed(t);
    out.disparity = std::move(l.d);
    out.confidence = std::move(l.conf);
    return out;
}
} // namespace
size_t estimate_workspace(int w, int h, const Params& p) {
    validate(w, h, p);
    uint64_t n = uint64_t(w) * h, D = p.num_disp;
    // conservative sum of inputs, descriptors, both results, row states, optional
    // forward aggregate, speckle BFS and output depth.
    uint64_t m = (p.directional_bt ? 4 * sizeof(BTFeature) * n : 0) + (p.plane_radius ? 4 * n : 0) +
                 (p.recover_radius ? 10 * n : 0) + (p.check_radius ? 2 * n + 24ULL * w : 0) +
                 (p.norm_radius && p.ad_weight ? 4ULL * (w + 1) * (h + 1) : 0) +
                 n * (4ULL * (p.median_filter != 0 || p.smooth_radius != 0) + 8ULL * (p.bt_weight != 0) +
                      8ULL * (p.ad_weight != 0) + 4 +
                      2 * ((p.census_weight || p.min_texture) ? (p.census == 5 ? 4 : 8) : 0) + 10 + 5 + 4) +
                 12ULL * w * (D + 2) + 12ULL * w + 8ULL * (D + 2) + (p.box > 1 ? 2ULL * (p.box + 3) * w * D : 0) +
                 (p.paths == 8 ? 2 * n * D : 0) +
                 ((p.paths == 5 || p.right_paths == 5 || p.right_paths == 2) ? 4ULL * w * D + 8ULL * w : 0) + 4096;
    if (m > std::numeric_limits<size_t>::max())
        throw std::runtime_error("workspace size overflow");
    return size_t(m);
}
Result match(const Image& l, const Image& r, const Params& p) {
    auto m = estimate_workspace(l.width, l.height, p);
    size_t n = size_t(l.width) * l.height;
    if (l.width != r.width || l.height != r.height || l.pixels.size() != n || r.pixels.size() != n)
        throw std::invalid_argument("image size mismatch");
    if (uint64_t(m) > uint64_t(p.memory_limit_mib) * 1048576)
        throw std::runtime_error("estimated workspace exceeds memory limit; reduce "
                                 "D/resolution or use 4 paths");
    return p.census == 5 ? run<uint32_t>(l, r, p) : run<uint64_t>(l, r, p);
}
std::vector<float> depth_mm(const Result& r, const Calibration& c) {
    if (c.width != r.width || c.height != r.height || !(c.fx > 0) || !(c.baseline_mm > 0) || !std::isfinite(c.fx) ||
        !std::isfinite(c.baseline_mm) || !std::isfinite(c.cx_left) || !std::isfinite(c.cx_right) ||
        !std::isfinite(c.z_min_mm) || !std::isfinite(c.z_max_mm) || c.z_min_mm < 0 || c.z_max_mm < 0 ||
        (c.z_max_mm > 0 && c.z_max_mm < c.z_min_mm))
        throw std::invalid_argument("invalid calibration or resolution mismatch");
    std::vector<float> z(r.disparity.size(), NANV);
    double offset = c.cx_left - c.cx_right;
    for (size_t i = 0; i < z.size(); i++) {
        double d = r.disparity[i] - offset;
        if (d > 0 && std::isfinite(d)) {
            double v = c.fx * c.baseline_mm / d;
            if (v >= c.z_min_mm && (!c.z_max_mm || v <= c.z_max_mm) && std::isfinite(v))
                z[i] = float(v);
        }
    }
    return z;
}
} // namespace stereo
