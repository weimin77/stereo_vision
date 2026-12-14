// Conan::ImportStart
#pragma once
#include <string>
#include <vector>
#include "sv_types.hpp"
// Conan::ImportEnd

namespace sv {

/**
 * @brief [en] Stereo matching parameters (penalties are absolute).
 * @brief [zh] 自研双目匹配参数，P1/P2 为绝对值。
 * @exporter
 */
struct StereoParams {
    int census = 5, paths = 4, box = 9; ///< paths: 4, 5 (row-buffer), or 8.
    int right_paths = 0;                ///< 0: same as left; 1/2: horizontal; 4/5: spatial.
    int lr_fuse = 0;                    ///< 0..4: right-view fusion weight / 4, within 0.75 px agreement.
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
    // Optional edge-aware plane refinement and validated-candidate recovery.
    int gradient_clip = 31;
    int plane_radius = 0;
    int plane_gray = 20;
    double plane_gate = 1.0;
    double plane_alpha = 1.0;
    int recover_radius = 0;
    double recover_gate = 0.35;
    int check_radius = 8;
    double check_corr = 0.4, check_var = 0.25;
    int memory_limit_mib = 64;
    bool directional_bt = false;       ///< Sum BT costs of horizontal and both diagonal differences.
    bool equiangular_subpixel = false; ///< Fit a V-shaped minimum to the three adjacent costs.
};

/**
 * @brief [en] Compute stereo disparity and confidence from rectified stereo images.
 * @brief [zh] 对已极线校正图像计算自主算法视差与置信度。
 * @exporter
 */
bool stereo_compute(const Image& left, const Image& right, const std::vector<std::uint8_t>& valid_mask,
                    int min_disparity, int num_disparities, const StereoParams& params, DisparityImage& disparity,
                    Image& confidence, std::string* error);

} // namespace sv
