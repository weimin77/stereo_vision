#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

#include <opencv2/imgcodecs.hpp>
#include "sv_pipeline.hpp"

namespace {

sv::DepthImage run(const std::string& dir, const std::string& file) {
    sv::Config config;
    std::string error;
    if (!sv::config_load(file, config, &error))
        throw std::runtime_error(error);
    sv::Pipeline pipeline(config);
    if (!pipeline.set_calibration_files(dir + config.stereo_yml) ||
        !pipeline.set_input_image(dir + "ir_left_20261208-161449.png", dir + "ir_right_20261208-161449.png") ||
        !pipeline.run())
        throw std::runtime_error(pipeline.last_error());
    return pipeline.get_depth_image();
}

struct Metrics {
    double near_mae, all_mae, common_mae;
    int near_count, within5, false_near;
};

Metrics evaluate(const char* name, const cv::Mat& reference, const sv::DepthImage& result,
                 const sv::DepthImage& other) {
    std::vector<double> errors;
    int near_ref = 0, within5 = 0, false_near = 0, common = 0, all = 0, far_ref = 0, extra = 0;
    double sum = 0, squares = 0, common_sum = 0, all_sum = 0;
    for (int y = 0; y < reference.rows; ++y) {
        const auto* row = reference.ptr<std::uint16_t>(y);
        for (int x = 0; x < reference.cols; ++x) {
            const auto i = static_cast<std::size_t>(y) * reference.cols + x;
            const double mm = result.data[i] * 1000.0;
            if (row[x] == 0 || row[x] == 65535) {
                extra += std::isfinite(mm);
                continue;
            }
            const double ref = row[x] * 0.1;
            const bool near = ref >= 70 && ref <= 500;
            near_ref += near;
            far_ref += ref > 500;
            if (!std::isfinite(mm))
                continue;
            const double error = std::abs(mm - ref);
            ++all;
            all_sum += error;
            false_near += ref > 500 && mm <= 500;
            if (!near)
                continue;
            errors.push_back(error);
            within5 += error <= 5;
            sum += error;
            squares += error * error;
            if (std::isfinite(other.data[i])) {
                ++common;
                common_sum += error;
            }
        }
    }
    if (!common || !far_ref)
        throw std::runtime_error("missing D405 comparison pixels");
    std::sort(errors.begin(), errors.end());
    const int count = static_cast<int>(errors.size());
    std::printf("%s near %d/%d (%.2f%%), MAE %.4f mm, RMSE %.4f mm, p95 %.4f mm, within 5 mm %.2f%% of reference, "
                "common MAE %.4f mm (n=%d), false near %d/%d, all MAE %.4f mm (n=%d), extra %d\n",
                name, count, near_ref, 100.0 * count / near_ref, sum / count, std::sqrt(squares / count),
                errors[static_cast<int>(std::ceil(0.95 * count)) - 1], 100.0 * within5 / near_ref,
                common_sum / common, common, false_near, far_ref, all_sum / all, all, extra);
    return {sum / count, all_sum / all, common_sum / common, count, within5, false_near};
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 3)
            throw std::runtime_error("usage: stereo_cli_d405_test D405_DIR FULL_CONFIG");
        const std::string dir = std::string(argv[1]) + "/";
        const auto full = run(dir, argv[2]);
        const auto accuracy = run(dir, dir + "stereo_config.json");
        // Only the evaluator reads the Z16 reference, after both matches have finished.
        const auto ref = cv::imread(dir + "depth_20261208-161449.png", cv::IMREAD_UNCHANGED);
        if (ref.empty() || ref.type() != CV_16UC1 || ref.cols != full.width || ref.rows != full.height ||
            ref.cols != accuracy.width || ref.rows != accuracy.height)
            throw std::runtime_error("expected a matching 16-bit D405 depth image");
        const auto a = evaluate("full", ref, full, accuracy);
        const auto b = evaluate("accuracy", ref, accuracy, full);
        if (b.near_mae >= a.near_mae || b.common_mae >= a.common_mae || b.all_mae >= a.all_mae ||
            b.near_count < a.near_count || b.within5 <= a.within5 || b.false_near > a.false_near)
            throw std::runtime_error("D405 accuracy or coverage regression against full");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
