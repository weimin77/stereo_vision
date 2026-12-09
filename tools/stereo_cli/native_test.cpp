#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include "sv_pipeline.hpp"
#include "synthetic.hpp"

namespace {
void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
}

int main(int argc, char** argv) {
    try {
        require(argc == 2, "test output directory required");
        sv::Config config = sv::config_default();
        config.matcher_backend = "native_v03";
        config.matcher.num_disparities = 64;
        config.rectify.enabled = false;
        config.render_near_m = 0.1;
        config.render_far_m = 1.0;
        const auto left = synthetic::blocky_texture(synthetic::kTestWidth, synthetic::kTestHeight, 23U);
        const auto right = synthetic::shift_horizontal(left, 20);
        const auto calibration = synthetic::pinhole_rig();
        sv::Pipeline pipeline(config);
        require(pipeline.set_calibration(calibration), pipeline.last_error());
        require(pipeline.set_input_image(left, right), pipeline.last_error());
        require(pipeline.run(), pipeline.last_error());
        const auto& d = pipeline.get_disparity_image();
        require(std::abs(synthetic::median_of_finite(d.data) - 20.0) < 0.5, "native disparity mismatch");
        require(pipeline.report().valid_ratio > 0.2, "native coverage too low");
        const auto& conf = pipeline.get_confidence_image();
        require(sv::image_valid(conf) && conf.channels == 1, "invalid confidence");
        const auto dir = std::filesystem::path(argv[1]);
        std::filesystem::create_directories(dir);
        require(!pipeline.save_rgb_pointcloud((dir / "missing.ply").string()), "missing RGB should fail");
        sv::RgbCalibration c;
        c.width=left.width; c.height=left.height;
        c.fx=calibration.m1[0]; c.fy=calibration.m1[4]; c.cx=calibration.m1[2]; c.cy=calibration.m1[5];
        sv::Image color{left.width,left.height,3,std::vector<std::uint8_t>(left.data.size()*3,127)};
        require(pipeline.set_rgb_image(color,c), pipeline.last_error());
        require(pipeline.save_rgb_pointcloud((dir / "rgb.ply").string()), pipeline.last_error());
        require(pipeline.save_depth_image((dir / "render.png").string(),true), pipeline.last_error());
        sv::Image render;
        std::string error;
        require(sv::image_load((dir / "render.png").string(),render,&error),error);
        require(render.width==left.width&&render.height==left.height&&render.channels==3,"invalid depth render");
        pipeline.clear_rgb_image();
        require(!pipeline.save_rgb_pointcloud((dir / "cleared.ply").string()),"cleared RGB should fail");
        require(pipeline.save_pointcloud((dir / "xyz.ply").string()),pipeline.last_error());
        std::cout << "native backend, confidence, optional RGB and PNG passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
