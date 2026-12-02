#include <cmath>
#include <iostream>

#include "sv_config.hpp"
#include "sv_pipeline.hpp"
#include "synthetic.hpp"

int main() {
    constexpr int shift = 20;
    constexpr int num_disparities = 64;
    constexpr double disparity_tolerance = 0.5;
    constexpr double depth_tolerance = 0.02;
    constexpr double minimum_valid_ratio = 0.2;

    sv::Config config = sv::config_default();
    config.matcher.num_disparities = num_disparities;
    config.matcher.mode = sv::SgbmMode::Sgbm;
    config.rectify.crop_to_common_roi = false;

    const sv::Image left = synthetic::blocky_texture(synthetic::kTestWidth, synthetic::kTestHeight, 23U);
    const sv::Image right = synthetic::shift_horizontal(left, shift);
    sv::Pipeline pipeline(config);
    if (!pipeline.set_calibration(synthetic::pinhole_rig()) || !pipeline.set_input_image(left, right) ||
        !pipeline.run()) {
        std::cerr << "Synthetic pipeline failed: " << pipeline.last_error() << '\n';
        return 1;
    }

    const double disparity = synthetic::median_of_finite(pipeline.get_disparity_image().data);
    const double depth = synthetic::median_of_finite(pipeline.get_depth_image().data);
    const double expected_depth = synthetic::kTestFocal * synthetic::kTestBaseline / shift;
    const double valid_ratio = pipeline.report().valid_ratio;
    std::cout << "Synthetic disparity: " << disparity << " px, depth: " << depth << " m, valid ratio: " << valid_ratio
              << '\n';
    if (!std::isfinite(disparity) || !std::isfinite(depth) || std::abs(disparity - shift) > disparity_tolerance ||
        std::abs(depth - expected_depth) > depth_tolerance || valid_ratio <= minimum_valid_ratio) {
        std::cerr << "Synthetic result is outside the expected range\n";
        return 1;
    }

    config.matcher.match_filter_window = 9;
    sv::Pipeline filtered(config);
    if (!filtered.set_calibration(synthetic::pinhole_rig()) || !filtered.set_input_image(left, right) ||
        !filtered.run()) {
        std::cerr << "Filtered synthetic pipeline failed: " << filtered.last_error() << '\n';
        return 1;
    }
    const double filtered_disparity = synthetic::median_of_finite(filtered.get_disparity_image().data);
    if (!std::isfinite(filtered_disparity) || std::abs(filtered_disparity - shift) > disparity_tolerance ||
        filtered.report().valid_ratio <= minimum_valid_ratio || filtered.report().valid_ratio > valid_ratio) {
        std::cerr << "Photometric filtering did not preserve the known shift\n";
        return 1;
    }

    // Standard deviation of an 8-bit patch cannot reach 255.
    config.matcher.match_min_texture = 255.0;
    sv::Pipeline rejected(config);
    if (!rejected.set_calibration(synthetic::pinhole_rig()) || !rejected.set_input_image(left, right) ||
        !rejected.run() || rejected.report().valid_ratio != 0.0 || !rejected.get_pointcloud().points.empty()) {
        std::cerr << "Photometric rejection did not propagate to the point cloud\n";
        return 1;
    }

    config.matcher.match_min_texture = 1.0;
    config.depth_min_component_pixels = synthetic::kTestWidth * synthetic::kTestHeight + 1;
    sv::Pipeline small_regions(config);
    if (!small_regions.set_calibration(synthetic::pinhole_rig()) || !small_regions.set_input_image(left, right) ||
        !small_regions.run() || small_regions.report().valid_ratio != 0.0 ||
        !small_regions.get_pointcloud().points.empty()) {
        std::cerr << "Small region rejection did not propagate to the point cloud\n";
        return 1;
    }
    return 0;
}
