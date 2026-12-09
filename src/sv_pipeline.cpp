// Conan::ImportStart
#include "sv_pipeline.hpp"

#include <chrono>
#include <cmath>
#include <limits>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>

#include <opencv2/calib3d.hpp>
// Conan::ImportEnd

namespace sv {

namespace {

namespace fs = std::filesystem;

constexpr double kZero = 0.0;
constexpr int kDisparityScale = 16;
constexpr auto kRejectedDisparity = std::numeric_limits<std::int16_t>::min();
constexpr auto kInvalidDepth = std::numeric_limits<float>::quiet_NaN();

std::string directory_of(const std::string& path) {
    const fs::path parent = fs::path(path).parent_path();
    return parent.empty() ? fs::current_path().string() : parent.string();
}

void remove_small_depth_regions(const Config& config, DisparityImage& disparity, DepthImage& depth) {
    cv::Mat fixed(disparity.height, disparity.width, CV_16SC1);
    auto* values = fixed.ptr<std::int16_t>();
    for (std::size_t i = 0; i < depth.data.size(); ++i) {
        // Use only points that passed the working depth bounds to connect each region.
        values[i] = std::isfinite(depth.data[i]) ? static_cast<std::int16_t>(disparity.data[i] * kDisparityScale)
                                                 : kRejectedDisparity;
    }

    const int max_delta =
        static_cast<int>(std::lround(config.depth_component_max_disparity_delta_px * kDisparityScale));
    cv::filterSpeckles(fixed, kRejectedDisparity, config.depth_min_component_pixels - 1, max_delta);
    for (std::size_t i = 0; i < depth.data.size(); ++i) {
        if (values[i] == kRejectedDisparity) {
            disparity.data[i] = kInvalidDepth;
            depth.data[i] = kInvalidDepth;
        }
    }
}

} // namespace


struct Pipeline::Impl {
    Config config;
    Calibration calibration;
    bool has_calibration = false;
    Image left;
    Image right;
    std::string left_path;
    bool has_input = false;

    Rectifier rectifier;
    RectifiedPair rectified;
    DisparityImage disparity;
    DepthImage depth;
    Image confidence;
    Image rgb;
    RgbCalibration rgb_calibration;
    mutable PointCloud cloud;
    mutable bool cloud_dirty = true;
    RunReport report;
    bool has_result = false;
    std::string error;

    const Image& require_result() const {
        if (!has_result) {
            throw std::logic_error(error.empty() ? "run() has not succeeded yet" : error);
        }
        return left;
    }
};


Pipeline::Pipeline(const Config& config) : impl_(std::make_unique<Impl>()) { impl_->config = config; }

Pipeline::~Pipeline() = default;

Pipeline::Pipeline(Pipeline&& other) noexcept = default;

Pipeline& Pipeline::operator=(Pipeline&& other) noexcept = default;

const Config& Pipeline::config() const { return impl_->config; }

const std::string& Pipeline::last_error() const { return impl_->error; }

const RunReport& Pipeline::report() const { return impl_->report; }

bool Pipeline::set_calibration(const Calibration& calibration) {
    Impl& impl = *impl_;
    std::string error;
    if (!calibration_valid(calibration, &error)) {
        impl.error = "calibration rejected: " + error;
        return false;
    }
    impl.calibration = calibration;
    impl.has_calibration = true;
    impl.has_result = false;
    impl.cloud_dirty = true;
    impl.error.clear();
    return true;
}

bool Pipeline::set_calibration_files(const std::string& stereo_yml) {
    Impl& impl = *impl_;
    Calibration calibration;
    std::string error;
    if (!calibration_load_stereo(stereo_yml, calibration, &error)) {
        impl.error = error;
        return false;
    }
    return set_calibration(calibration);
}

bool Pipeline::set_input_image(const std::string& left_path, const std::string& right_path) { // NOLINT
    Impl& impl = *impl_;
    Image left;
    Image right;
    std::string error;
    if (!image_load(left_path, left, &error)) {
        impl.error = error;
        return false;
    }
    if (!image_load(right_path, right, &error)) {
        impl.error = error;
        return false;
    }
    if (!set_input_image(left, right)) {
        return false;
    }
    impl.left_path = left_path;
    return true;
}

bool Pipeline::set_input_image(const Image& left, const Image& right) { // NOLINT
    Impl& impl = *impl_;
    if (!image_valid(left) || !image_valid(right)) {
        impl.error = "input images are empty or inconsistent";
        return false;
    }
    if (left.width != right.width || left.height != right.height) {
        impl.error = "left and right images must have the same size";
        return false;
    }
    if (left.channels != right.channels) {
        impl.error = "left and right images must share one channel count";
        return false;
    }
    impl.rgb = Image(); // a new stereo capture must explicitly receive its RGB image
    impl.left = left;
    impl.right = right;
    impl.left_path.clear();
    impl.has_input = true;
    impl.has_result = false;
    impl.cloud_dirty = true;
    impl.error.clear();
    return true;
}

bool Pipeline::run() {
    using clock = std::chrono::steady_clock;
    Impl& impl = *impl_;
    impl.has_result = false;
    impl.cloud_dirty = true;

    if (!impl.has_input) {
        impl.error = "no input images: call set_input_image() first";
        return false;
    }
    if (!impl.has_calibration) {
        impl.error = "no calibration: call set_calibration() or set_calibration_files() first";
        return false;
    }
    if (!image_valid(impl.left)) {
        impl.error = "left image is empty or inconsistent";
        return false;
    }
    const auto& config = impl.config;
    const double component_delta = config.depth_component_max_disparity_delta_px;
    if (config.depth_min_component_pixels < 0 ||
        !(component_delta >= 0 && component_delta <= std::numeric_limits<std::int16_t>::max() / kDisparityScale)) {
        impl.error =
            "depth component settings need a non-negative pixel count and disparity tolerance between 0 and 2047";
        return false;
    }

    const auto rectify_start = clock::now();
    std::string error;
    if (!impl.rectifier.prepare(impl.calibration, impl.left.width, impl.left.height, impl.config.rectify, &error)) {
        impl.error = "rectification failed: " + error;
        return false;
    }
    if (!impl.rectifier.apply(impl.left, impl.right, impl.rectified, &error)) {
        impl.error = "rectification failed: " + error;
        return false;
    }
    const double rectify_ms = std::chrono::duration<double, std::milli>(clock::now() - rectify_start).count();

    const auto match_start = clock::now();
    SgbmParams params;
    if (!config_resolve_window(impl.rectifier.geometry(), impl.config, params, &error)) {
        impl.error = "matcher parameters rejected: " + error;
        return false;
    }
    impl.confidence = Image();
    bool matched = false;
    if (config.matcher_backend == "native_v03") {
        matched =
            native_compute(impl.rectified.left, impl.rectified.right, impl.rectified.valid_mask, params.min_disparity,
                           params.num_disparities, config.native, impl.disparity, impl.confidence, &error);
    } else if (config.matcher_backend == "sgbm") {
        matched = sgbm_compute(impl.rectified.left, impl.rectified.right, impl.rectified.valid_mask, params,
                               impl.disparity, &error);
    } else {
        impl.error = "unknown matcher_backend: " + config.matcher_backend;
        return false;
    }
    if (!matched) {
        impl.error = "matching failed: " + error;
        return false;
    }
    const double match_ms = std::chrono::duration<double, std::milli>(clock::now() - match_start).count();

    const auto depth_start = clock::now();
    if (!depth_from_disparity(impl.disparity, impl.rectifier.geometry(), impl.config.depth_min_m,
                              impl.config.depth_max_m, impl.depth, &error)) {
        impl.error = "depth conversion failed: " + error;
        return false;
    }
    if (config.depth_min_component_pixels > 0) {
        remove_small_depth_regions(config, impl.disparity, impl.depth);
    }
    const double depth_ms = std::chrono::duration<double, std::milli>(clock::now() - depth_start).count();

    const std::size_t total = impl.disparity.data.size();
    std::size_t valid = 0;
    for (const float value : impl.disparity.data) {
        if (std::isfinite(value)) {
            ++valid;
        }
    }

    RunReport& report = impl.report;
    report = RunReport();
    report.rectify_ms = rectify_ms;
    report.match_ms = match_ms;
    report.depth_ms = depth_ms;
    report.rectified_width = impl.rectifier.geometry().width;
    report.rectified_height = impl.rectifier.geometry().height;
    report.min_disparity = params.min_disparity;
    report.num_disparities = params.num_disparities;
    report.valid_ratio = total == 0 ? kZero : static_cast<double>(valid) / static_cast<double>(total);
    double disparity_percentiles[3] = {0.0, 0.0, 0.0};
    percentiles(impl.disparity.data, disparity_percentiles);
    report.disparity_p05 = disparity_percentiles[0];
    report.disparity_p50 = disparity_percentiles[1];
    report.disparity_p95 = disparity_percentiles[2];
    double depth_percentiles[3] = {0.0, 0.0, 0.0};
    percentiles(impl.depth.data, depth_percentiles);
    report.depth_p05 = depth_percentiles[0];
    report.depth_p50 = depth_percentiles[1];
    report.depth_p95 = depth_percentiles[2];
    report.output_directory_resolved =
        impl.config.output_directory.empty() ? directory_of(impl.left_path) : impl.config.output_directory;

    impl.has_result = true;
    impl.error.clear();
    return true;
}

const DisparityImage& Pipeline::get_disparity_image() const {
    impl_->require_result();
    return impl_->disparity;
}

const DepthImage& Pipeline::get_depth_image() const {
    impl_->require_result();
    return impl_->depth;
}

const PointCloud& Pipeline::get_pointcloud() const {
    Impl& impl = *impl_;
    impl.require_result();
    if (impl.cloud_dirty) {
        std::string error;
        PointCloud cloud;
        if (!pointcloud_from_depth(impl.depth, impl.rectifier.geometry(), false, cloud, &error)) {
            throw std::logic_error("point cloud build failed: " + error);
        }
        impl.cloud = std::move(cloud);
        impl.cloud_dirty = false;
    }
    return impl.cloud;
}

bool Pipeline::save_disparity_image(const std::string& path, bool colorize) const {
    Impl& impl = *impl_;
    impl.require_result();
    std::string error;
    if (!disparity_save(path, impl.disparity, &error, colorize)) {
        impl.error = error;
        return false;
    }
    impl.error.clear();
    return true;
}

bool Pipeline::save_depth_image(const std::string& path, bool colorize) const {
    Impl& impl = *impl_;
    impl.require_result();
    std::string error;
    const bool fixed = colorize && impl.config.render_far_m > impl.config.render_near_m;
    const bool saved =
        fixed ? depth_render_save(path, impl.depth, impl.config.render_near_m, impl.config.render_far_m, &error)
              : depth_save(path, impl.depth, &error, colorize);
    if (!saved) {
        impl.error = error;
        return false;
    }
    impl.error.clear();
    return true;
}

bool Pipeline::save_pointcloud(const std::string& path) const {
    Impl& impl = *impl_;
    impl.require_result();
    std::string error;
    PointCloud cloud;
    if (!pointcloud_from_depth(impl.depth, impl.rectifier.geometry(), impl.config.cloud_keep_invalid, cloud, &error)) {
        impl.error = error;
        return false;
    }
    if (!pointcloud_save(path, cloud, impl.config.cloud_binary, &error)) {
        impl.error = error;
        return false;
    }
    impl.error.clear();
    return true;
}

bool Pipeline::set_rgb_image(const Image& rgb, const RgbCalibration& calibration) {
    if (!rgb_validate(rgb, calibration, &impl_->error))
        return false;
    impl_->rgb = rgb;
    impl_->rgb_calibration = calibration;
    impl_->error.clear();
    return true;
}

bool Pipeline::set_rgb_image(const std::string& path, const std::string& calibration_path) {
    Image rgb;
    RgbCalibration calibration;
    if (!image_load(path, rgb, &impl_->error) || !rgb_calibration_load(calibration_path, calibration, &impl_->error))
        return false;
    return set_rgb_image(rgb, calibration);
}

void Pipeline::clear_rgb_image() { impl_->rgb = Image(); }

bool Pipeline::save_rgb_pointcloud(const std::string& path) const {
    impl_->require_result();
    return rgb_pointcloud_save(path, impl_->depth, impl_->rectifier.geometry(), impl_->rgb, impl_->rgb_calibration,
                               impl_->config.rgb_occlusion_m, &impl_->error);
}

const Image& Pipeline::get_confidence_image() const {
    impl_->require_result();
    return impl_->confidence;
}

const RectifiedPair& Pipeline::rectified() const {
    impl_->require_result();
    return impl_->rectified;
}

} // namespace sv
