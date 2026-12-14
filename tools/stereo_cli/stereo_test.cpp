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

// Sample the same continuous texture at two offsets, independently of the D405 frame.
void test_directional_bt() {
    constexpr int w = 192, h = 96;
    auto texture = [](double shift, int offset) {
        sv::Image image{w, h, 1, std::vector<std::uint8_t>(w * h)};
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const double u = x + shift;
                const double v = 90 + offset + 7 * std::sin(.41 * u + .19 * y) +
                                 5 * std::cos(.63 * u - .51 * y) + 6 * std::sin(.23 * u + .014 * u * y);
                image.data[y * w + x] = static_cast<std::uint8_t>(std::lround(v));
            }
        return image;
    };
    const auto left = texture(0, 0);
    sv::StereoParams p;
    p.directional_bt = true;
    p.equiangular_subpixel = true;
    p.box = 5;
    p.paths = 5;
    p.gradient_clip = 8;
    p.local_subpixel = 1;
    p.lr_fuse = 2;
    sv::DisparityImage disparity;
    sv::Image confidence;
    std::string error;
    for (double shift : {7.25, 14.625}) {
        const auto right = texture(shift, 4);
        require(sv::stereo_compute(left, right, {}, 0, 32, p, disparity, confidence, &error), error);
        int count = 0;
        double sum = 0;
        for (float value : disparity.data) {
            if (std::isfinite(value)) {
                sum += std::abs(value - shift);
                ++count;
            }
        }
        require(count > w * h * 0.7 && sum / count < 0.2, "fractional disparity or coverage regression");
    }
    p.box = 15;
    p.bt_weight = 4;
    p.gradient_clip = 63;
    require(!sv::stereo_compute(left, left, {}, 0, 32, p, disparity, confidence, &error),
            "unsafe directional BT cost range accepted");
}
}

int main(int argc, char** argv) {
    try {
        require(argc == 2, "test output directory required");
        test_directional_bt();
        sv::Config config = sv::config_default();
        config.matcher_backend = "stereo";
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
        require(std::abs(synthetic::median_of_finite(d.data) - 20.0) < 0.5, "stereo disparity mismatch");
        require(pipeline.report().valid_ratio > 0.2, "stereo coverage too low");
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
        for (int paths : {5, 8}) {
            auto cfg = config;
            cfg.stereo.paths = paths;
            cfg.stereo.lr_fuse = 3;
            cfg.stereo.local_subpixel = 1;
            cfg.stereo.box = 5;
            cfg.stereo.gradient_clip = 23;
            cfg.stereo.plane_radius = 3;
            cfg.stereo.recover_radius = 5;
            sv::Pipeline optimized(cfg);
            require(optimized.set_calibration(calibration), optimized.last_error());
            require(optimized.set_input_image(left, right), optimized.last_error());
            require(optimized.run(), optimized.last_error());
            require(std::abs(synthetic::median_of_finite(optimized.get_disparity_image().data) - 20.0) < 0.5,
                    "optimized disparity mismatch");
            require(optimized.report().valid_ratio > 0.2, "optimized coverage too low");
        }
        for (int rp : {1, 2, 4, 5}) {
            auto cfg = config;
            cfg.stereo.paths = 5;
            cfg.stereo.right_paths = rp;
            cfg.stereo.box = 5;
            sv::Pipeline optimized(cfg);
            require(optimized.set_calibration(calibration), optimized.last_error());
            require(optimized.set_input_image(left, right), optimized.last_error());
            require(optimized.run(), optimized.last_error());
            require(std::abs(synthetic::median_of_finite(optimized.get_disparity_image().data) - 20.0) < 0.5,
                    "asymmetric right matcher disparity mismatch");
            require(optimized.report().valid_ratio > 0.2, "asymmetric right matcher coverage too low");
        }
        std::cout << "stereo backend (4/5/8 paths, asymmetric right paths), confidence, RGB and PNG passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
