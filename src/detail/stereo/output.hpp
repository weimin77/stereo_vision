#pragma once
#include "stereo.hpp"
#include <array>
namespace stereo {
struct RGBImage {
    int width = 0, height = 0;
    std::vector<uint8_t> pixels;
};
struct RGBCalibration {
    int width = 0, height = 0;
    double fx = 0, fy = 0, cx = 0, cy = 0;
    int model = 0; // 0 none, 1 Brown-Conrady, 2 RealSense modified/inverse projection
    std::array<double, 5> d{};
    std::array<double, 9> R{1, 0, 0, 0, 1, 0, 0, 0, 1}; // row-major depth-to-RGB
    std::array<double, 3> t{};                          // metres
};
struct CloudStats {
    size_t vertices = 0, colored = 0;
};
RGBImage read_ppm(const std::string& path);
RGBCalibration read_rgb_calibration(const std::string& path);
bool project_rgb(const RGBCalibration& c, double X, double Y, double Z, double& u, double& v, double& zc);
CloudStats write_cloud(const std::string& path, const Calibration& c, const std::vector<float>& depth,
                       const RGBImage* rgb = nullptr, const RGBCalibration* rc = nullptr, double occlusion_mm = 0);
void write_depth_render(const std::string& path, int w, int h, const std::vector<float>& depth, double lo, double hi);
} // namespace stereo
