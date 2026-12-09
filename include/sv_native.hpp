// Conan::ImportStart
#pragma once
#include <string>
#include <vector>
#include "sv_types.hpp"
// Conan::ImportEnd

namespace sv {

/**
 * @brief [en] Native V0.3 stereo matching parameters (penalties are absolute).
 * @brief [zh] 自研 V0.3 双目匹配参数，P1/P2 为绝对值。
 * @exporter
 */
struct NativeParams {
    int census = 5, paths = 4, box = 9;
    int bt_weight = 1, ad_weight = 0, census_weight = 0;
    int p1 = 24, p2 = 256, gradient_scale = 12;
    int uniqueness_pct = 5, min_texture = 0;
    double lr_threshold = 1.0;
    int speckle_size = 20;
    double speckle_diff = 1.0;
    bool subpixel = true, neon = true, photo_refine = false;
    int photo_radius = 2, local_subpixel = 0, median_filter = 1;
    int norm_radius = 0, norm_gain = 2;
    int smooth_radius = 6, smooth_guide = 12, min_confidence = 0;
    double smooth_gate = 1.2;
    int check_radius = 8;
    double check_corr = 0.4, check_var = 0.25;
    int memory_limit_mib = 64;
};

/**
 * @brief [en] Compute native disparity and confidence from rectified stereo images.
 * @brief [zh] 对已极线校正图像计算自主算法视差与置信度。
 * @exporter
 */
bool native_compute(const Image& left, const Image& right, const std::vector<std::uint8_t>& valid_mask,
                    int min_disparity, int num_disparities, const NativeParams& params, DisparityImage& disparity,
                    Image& confidence, std::string* error);

} // namespace sv
