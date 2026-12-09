// Conan::ImportStart
#pragma once
#include <array>
#include <string>
#include "sv_types.hpp"
// Conan::ImportEnd

namespace sv {

/**
 * @brief [en] RGB calibration relative to the rectified left camera frame.
 * @brief [zh] RGB 相机标定，外参从校正后左目坐标系变换至 RGB 坐标系。
 * @exporter
 */
struct RgbCalibration {
    int width = 0, height = 0;
    double fx = 0, fy = 0, cx = 0, cy = 0;
    int model = 0; ///< 0 none, 1 Brown-Conrady, 2 RealSense modified/inverse projection.
    std::array<double, 5> distortion{};
    std::array<double, 9> rotation{1, 0, 0, 0, 1, 0, 0, 0, 1}; ///< Row-major.
    std::array<double, 3> translation{};                       ///< Metres.
};

/// Load the V0.3 RGB calibration text file (row-major R, metric t).
bool rgb_calibration_load(const std::string& path, RgbCalibration& calibration, std::string* error);
/// Validate RGB input and calibration.
bool rgb_validate(const Image& rgb, const RgbCalibration& calibration, std::string* error);
/// Save binary XYZRGB PLY; geometry remains in the rectified left frame.
bool rgb_pointcloud_save(const std::string& path, const DepthImage& depth, const RectifyGeometry& geometry,
                         const Image& rgb, const RgbCalibration& calibration, double occlusion_m, std::string* error);
/// Save fixed-scale pseudocolor PNG; invalid depths are black.
bool depth_render_save(const std::string& path, const DepthImage& depth, double near_m, double far_m,
                       std::string* error);

} // namespace sv
