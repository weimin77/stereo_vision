#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "sv_calibration.hpp"
#include "sv_config.hpp"
#include "sv_image_io.hpp"
#include "sv_rectify.hpp"

namespace {

std::uint64_t checksum(const std::vector<std::uint8_t>& data) {
    std::uint64_t value = 14695981039346656037ULL;
    for (const std::uint8_t byte : data) {
        value = (value ^ byte) * 1099511628211ULL;
    }
    return value;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Expected the scene resources directory\n";
        return 1;
    }
    const std::string directory = argv[1];
    std::string error;
    sv::Config config;
    sv::Calibration calibration;
    sv::Image left;
    sv::Image right;
    if (!sv::config_load(directory + "/sgbm_config.json", config, &error) ||
        !sv::calibration_load_stereo(directory + "/stereo.yml", calibration, &error) ||
        !sv::calibration_override_left(directory + "/left_mono.yml", calibration, &error) ||
        !sv::calibration_override_right(directory + "/right_mono.yml", calibration, &error) ||
        !sv::image_load(directory + "/left_on.png", left, &error) ||
        !sv::image_load(directory + "/right_on.png", right, &error)) {
        std::cerr << "Scene load failed: " << error << '\n';
        return 1;
    }

    sv::Rectifier rectifier;
    sv::RectifiedPair pair;
    if (!rectifier.prepare(calibration, left.width, left.height, config.rectify, &error) ||
        !rectifier.apply(left, right, pair, &error)) {
        std::cerr << "Rectification failed: " << error << '\n';
        return 1;
    }
    const auto valid =
        std::count_if(pair.valid_mask.begin(), pair.valid_mask.end(), [](std::uint8_t value) { return value != 0; });
    if (pair.left.width != 640 || pair.left.height != 480 ||
        pair.valid_mask.size() != static_cast<std::size_t>(640 * 480) ||
        static_cast<std::size_t>(valid) <= pair.valid_mask.size() / 2) {
        std::cerr << "Unexpected rectified dimensions or validity mask\n";
        return 1;
    }
    std::cout << "Rectified " << pair.left.width << 'x' << pair.left.height << ", valid mask " << valid
              << ", checksums " << checksum(pair.left.data) << ' ' << checksum(pair.right.data) << ' '
              << checksum(pair.valid_mask) << '\n';
    return 0;
}
