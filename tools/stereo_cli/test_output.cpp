#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

namespace {

bool check_cloud(const std::string& path, const std::string& marker, const std::string& count_prefix,
                 std::size_t expected_count) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        std::cerr << "Cannot open " << path << '\n';
        return false;
    }

    std::string line;
    std::size_t count = 0;
    bool found_count = false;
    bool found_marker = false;
    while (std::getline(input, line)) {
        if (line.rfind(count_prefix, 0) == 0) {
            std::istringstream value(line.substr(count_prefix.size()));
            found_count = static_cast<bool>(value >> count);
        }
        if (line == marker) {
            found_marker = true;
            break;
        }
    }
    if (!found_count || !found_marker || count != expected_count) {
        std::cerr << "Invalid point cloud header or count: " << path << '\n';
        return false;
    }

    const std::streampos payload_start = input.tellg();
    input.seekg(0, std::ios::end);
    const auto payload_size = input.tellg() - payload_start;
    if (payload_size != static_cast<std::streamoff>(count * 3 * sizeof(float))) {
        std::cerr << "Invalid point cloud payload size: " << path << '\n';
        return false;
    }
    return true;
}

bool check_outputs(const std::string& directory) {
    const cv::Mat disparity = cv::imread(directory + "/ovendisparity.png", cv::IMREAD_UNCHANGED);
    const cv::Mat depth = cv::imread(directory + "/ovendepth.png", cv::IMREAD_UNCHANGED);
    if (disparity.type() != CV_16UC1 || depth.type() != CV_16UC1 || disparity.size() != cv::Size(640, 480) ||
        depth.size() != disparity.size()) {
        std::cerr << "Invalid measurement image dimensions or format\n";
        return false;
    }

    for (const char* name : {"ovendisparity_color.png", "ovendepth_color.png"}) {
        const cv::Mat color = cv::imread(directory + "/" + name, cv::IMREAD_UNCHANGED);
        if (color.type() != CV_8UC3 || color.size() != disparity.size()) {
            std::cerr << "Invalid color image: " << name << '\n';
            return false;
        }
    }

    std::vector<std::uint16_t> disparities;
    std::vector<std::uint16_t> depths;
    for (int y = 0; y < disparity.rows; ++y) {
        const auto* disparity_row = disparity.ptr<std::uint16_t>(y);
        const auto* depth_row = depth.ptr<std::uint16_t>(y);
        for (int x = 0; x < disparity.cols; ++x) {
            if (disparity_row[x] != 0) {
                disparities.push_back(disparity_row[x]);
            }
            if (depth_row[x] != 0) {
                depths.push_back(depth_row[x]);
            }
        }
    }
    if (disparities.size() <= disparity.total() / 2 || depths.empty()) {
        std::cerr << "Too few valid measurements\n";
        return false;
    }
    const auto disparity_middle = disparities.begin() + static_cast<std::ptrdiff_t>(disparities.size() / 2);
    const auto depth_middle = depths.begin() + static_cast<std::ptrdiff_t>(depths.size() / 2);
    std::nth_element(disparities.begin(), disparity_middle, disparities.end());
    std::nth_element(depths.begin(), depth_middle, depths.end());
    const double median_disparity = static_cast<double>(*disparity_middle) / 16.0;
    const double median_depth = static_cast<double>(*depth_middle) / 1000.0;
    if (median_disparity < 70.26 || median_disparity > 76.26 || median_depth < 0.10786 || median_depth > 0.11786) {
        std::cerr << "Scene medians outside tolerance: " << median_disparity << " px, " << median_depth << " m\n";
        return false;
    }
    if (!check_cloud(directory + "/ovencloud.pcd", "DATA binary", "POINTS ", depths.size()) ||
        !check_cloud(directory + "/ovencloud.ply", "end_header", "element vertex ", depths.size())) {
        return false;
    }
    std::cout << "Valid points: " << depths.size() << ", disparity median: " << median_disparity
              << " px, depth median: " << median_depth << " m\n";
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Expected an output directory\n";
        return 1;
    }
    return check_outputs(argv[1]) ? 0 : 1;
}
