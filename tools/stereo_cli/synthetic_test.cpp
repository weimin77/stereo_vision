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
    return 0;
}
