#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
namespace stereo {
struct Image {
    int width = 0, height = 0;
    std::vector<uint8_t> pixels;
};
struct Params {
    int min_disp = 0, num_disp = 32, census = 5, paths = 4;
    int right_paths = 0; // 0: same as left; 1/2: horizontal only; 4/5: full paths
    int lr_fuse = 0;     // 0..4: right-view fusion weight divided by four
    // Optional edge-aware plane refinement and validated-candidate recovery.
    int gradient_clip = 31;
    int plane_radius = 0;
    int plane_gray = 20;
    float plane_gate = 1.0f;
    float plane_alpha = 1.0f;
    int recover_radius = 0;
    float recover_gate = 0.35f;
    int check_radius = 0;
    float check_corr = 0.3f, check_var = 0.5f;
    int smooth_radius = 0, smooth_guide = 12, min_confidence = 0, photo_radius = 2;
    float smooth_gate = 1.0f;
    int norm_radius = 0, norm_gain = 2;
    int box = 1, local_subpixel = 0, median_filter = 0;
    int bt_weight = 0, ad_weight = 0, census_weight = 1;
    int p1 = 8, p2 = 64, gradient_scale = 12, uniqueness_pct = 10, min_texture = 6;
    float lr_threshold = 1.0f; // negative disables LR check
    int speckle_size = 20;
    float speckle_diff = 1.0f;
    bool subpixel = true, neon = true, photo_refine = false;
    unsigned memory_limit_mib = 64; // workspace allocation guard, not RSS
    bool directional_bt = false, equiangular_subpixel = false;
};
struct Timing {
    double census_ms = 0, left_ms = 0, right_ms = 0, filter_ms = 0;
};
struct Result {
    int width = 0, height = 0;
    std::vector<float> disparity;
    std::vector<uint8_t> confidence;
    Timing timing;
    size_t workspace_estimate = 0;
    bool neon_used = false;
};
struct Calibration {
    double fx = 0, fy = 0, cx_left = 0, cx_right = 0, cy = 0, baseline_mm = 0, z_min_mm = 0, z_max_mm = 0;
    int width = 0, height = 0;
};
// Inputs MUST be synchronized, rectified grayscale, identical size.
// d=x_left-x_right. Invalid disparities and depths are NaN; zero is not a
// generic invalid disparity.
Result match(const Image& left, const Image& right, const Params& p);
std::vector<float> depth_mm(const Result& r, const Calibration& c);
size_t estimate_workspace(int w, int h, const Params& p);
Image read_pgm(const std::string& path);
void write_pgm8(const std::string& path, int w, int h, const std::vector<uint8_t>& data);
void write_pgm16(const std::string& path, int w, int h, const std::vector<float>& data);
void write_pfm(const std::string& path, int w, int h, const std::vector<float>& data);
Calibration read_calibration(const std::string& path);
} // namespace stereo
