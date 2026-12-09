// Conan::ImportStart
#include "sv_native.hpp"
#include <cmath>
#include <exception>
#include <limits>
#include <stdexcept>
#include <utility>
// Conan::ImportEnd
#include "detail/v03/stereo.hpp"

namespace sv {

bool native_compute(const Image& left, const Image& right, const std::vector<std::uint8_t>& mask, int min_disparity,
                    int num_disparities, const NativeParams& params, DisparityImage& disparity, Image& confidence,
                    std::string* error) {
    try {
        if (!image_valid(left) || !image_valid(right) || left.width != right.width || left.height != right.height ||
            (!mask.empty() && mask.size() != static_cast<std::size_t>(left.width) * left.height) ||
            params.memory_limit_mib <= 0) {
            throw std::invalid_argument("invalid native input or memory limit");
        }
        Image lg, rg;
        image_to_gray(left, lg);
        image_to_gray(right, rg);
        stereo::Params p;
        p.min_disp = min_disparity;
        p.num_disp = num_disparities;
        p.census = params.census;
        p.paths = params.paths;
        p.box = params.box;
        p.bt_weight = params.bt_weight;
        p.ad_weight = params.ad_weight;
        p.census_weight = params.census_weight;
        p.p1 = params.p1;
        p.p2 = params.p2;
        p.gradient_scale = params.gradient_scale;
        p.uniqueness_pct = params.uniqueness_pct;
        p.min_texture = params.min_texture;
        p.lr_threshold = params.lr_threshold;
        p.speckle_size = params.speckle_size;
        p.speckle_diff = params.speckle_diff;
        p.subpixel = params.subpixel;
        p.neon = params.neon;
        p.photo_refine = params.photo_refine;
        p.photo_radius = params.photo_radius;
        p.local_subpixel = params.local_subpixel;
        p.median_filter = params.median_filter;
        p.norm_radius = params.norm_radius;
        p.norm_gain = params.norm_gain;
        p.smooth_radius = params.smooth_radius;
        p.smooth_guide = params.smooth_guide;
        p.min_confidence = params.min_confidence;
        p.smooth_gate = params.smooth_gate;
        p.check_radius = params.check_radius;
        p.check_corr = params.check_corr;
        p.check_var = params.check_var;
        p.memory_limit_mib = params.memory_limit_mib;
        auto result =
            stereo::match({lg.width, lg.height, std::move(lg.data)}, {rg.width, rg.height, std::move(rg.data)}, p);
        for (std::size_t i = 0; i < result.disparity.size(); ++i) {
            if (!mask.empty() && mask[i] != kChannelMax) {
                result.disparity[i] = std::numeric_limits<float>::quiet_NaN();
                result.confidence[i] = 0;
            }
        }
        disparity = {result.width, result.height, std::move(result.disparity)};
        confidence = {result.width, result.height, 1, std::move(result.confidence)};
        if (error)
            error->clear();
        return true;
    } catch (const std::exception& e) {
        if (error)
            *error = e.what();
        return false;
    }
}

} // namespace sv
