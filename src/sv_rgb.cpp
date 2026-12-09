// Conan::ImportStart
#include "sv_rgb.hpp"
#include <algorithm>
#include <cmath>
#include <exception>
#include <stdexcept>
#include <utility>
// Conan::ImportEnd
#include "detail/stereo/output.hpp"

namespace sv {
namespace {
stereo::RGBCalibration to_rgb_calibration(const RgbCalibration& c) {
    stereo::RGBCalibration n;
    n.width = c.width;
    n.height = c.height;
    n.fx = c.fx;
    n.fy = c.fy;
    n.cx = c.cx;
    n.cy = c.cy;
    n.model = c.model;
    n.d = c.distortion;
    n.R = c.rotation;
    n.t = c.translation;
    return n;
}
std::vector<float> mm(const DepthImage& depth) {
    std::vector<float> out = depth.data;
    for (auto& z : out)
        z = static_cast<float>(static_cast<double>(z) * 1000.0);
    return out;
}
bool fail(std::string* error, const std::string& message) {
    if (error)
        *error = message;
    return false;
}
} // namespace
bool rgb_calibration_load(const std::string& path, RgbCalibration& c, std::string* error) {
    try {
        const auto n = stereo::read_rgb_calibration(path);
        c = {n.width, n.height, n.fx, n.fy, n.cx, n.cy, n.model, n.d, n.R, n.t};
        if (error)
            error->clear();
        return true;
    } catch (const std::exception& e) {
        return fail(error, e.what());
    }
}
bool rgb_validate(const Image& rgb, const RgbCalibration& c, std::string* error) {
    if (!image_valid(rgb) || rgb.channels != 3 || rgb.width != c.width || rgb.height != c.height ||
        !(c.fx > 0 && c.fy > 0) || !std::isfinite(c.fx) || !std::isfinite(c.fy) || !std::isfinite(c.cx) ||
        !std::isfinite(c.cy) || c.model < 0 || c.model > 2)
        return fail(error, "invalid RGB image or calibration");
    for (double v : c.distortion)
        if (!std::isfinite(v))
            return fail(error, "invalid RGB distortion");
    for (double v : c.translation)
        if (!std::isfinite(v))
            return fail(error, "invalid RGB translation");
    for (double v : c.rotation)
        if (!std::isfinite(v))
            return fail(error, "invalid RGB rotation");
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            double dot = 0;
            for (int k = 0; k < 3; ++k)
                dot += c.rotation[i * 3 + k] * c.rotation[j * 3 + k];
            if (std::abs(dot - (i == j ? 1.0 : 0.0)) > 1e-3)
                return fail(error, "RGB rotation is not orthonormal");
        }
    const auto& r = c.rotation;
    if (std::abs(r[0] * (r[4] * r[8] - r[5] * r[7]) - r[1] * (r[3] * r[8] - r[5] * r[6]) +
                 r[2] * (r[3] * r[7] - r[4] * r[6]) - 1) > 1e-3)
        return fail(error, "RGB rotation determinant is not +1");
    if (error)
        error->clear();
    return true;
}
bool rgb_pointcloud_save(const std::string& path, const DepthImage& depth, const RectifyGeometry& g, const Image& rgb,
                         const RgbCalibration& c, double occlusion_m, std::string* error) {
    if (!rgb_validate(rgb, c, error))
        return false;
    if (!depth_valid(depth) || depth.width != g.width || depth.height != g.height || path.size() < 4 ||
        path.substr(path.size() - 4) != ".ply")
        return fail(error, "RGB output requires valid depth and .ply");
    try {
        stereo::RGBImage image{rgb.width, rgb.height, rgb.data};
        // sv::Image is BGR; stereo output expects RGB.
        for (std::size_t i = 0; i < image.pixels.size(); i += 3)
            std::swap(image.pixels[i], image.pixels[i + 2]);
        stereo::Calibration nc;
        nc.width = g.width;
        nc.height = g.height;
        nc.fx = g.fx;
        nc.fy = g.fy;
        nc.cx_left = g.cx;
        nc.cy = g.cy;
        auto rc = to_rgb_calibration(c);
        stereo::write_cloud(path, nc, mm(depth), &image, &rc, occlusion_m * 1000.0);
        if (error)
            error->clear();
        return true;
    } catch (const std::exception& e) {
        return fail(error, e.what());
    }
}
bool depth_render_save(const std::string& path, const DepthImage& depth, double near_m, double far_m,
                       std::string* error) {
    if (!depth_valid(depth) || path.size() < 4 || path.substr(path.size() - 4) != ".png")
        return fail(error, "render requires valid depth and .png");
    try {
        stereo::write_depth_render(path, depth.width, depth.height, mm(depth), near_m * 1000.0, far_m * 1000.0);
        if (error)
            error->clear();
        return true;
    } catch (const std::exception& e) {
        return fail(error, e.what());
    }
}
} // namespace sv
