#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "sv_config.hpp"
#include "sv_pipeline.hpp"
#include "sv_types.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <psapi.h>
#if defined(_MSC_VER)
// GetProcessMemoryInfo lives in kernel32 when PSAPI_VERSION >= 2, but psapi.lib is in every SDK,
// so naming it removes the dependency on which version the toolchain defaults to.
#pragma comment(lib, "psapi.lib")
#endif
#else
#include <sys/resource.h>
#endif

#ifndef SV_DEMO_RESOURCES
// Empty means "no built-in scene": --demo then needs an explicit --resources directory.
#define SV_DEMO_RESOURCES ""
#endif

namespace {

constexpr int kExitUsage = 1;
constexpr int kExitConfig = 2;
constexpr int kExitRun = 3;
constexpr int kExitWrite = 4;

/// Medians of the scene's own disparity_gt_left.npy, scaled to the 640x480 pair. Only used to
/// report whether a cross-built binary reproduces the desktop numbers.
constexpr double kSceneDisparityP50 = 73.26;

using Clock = std::chrono::steady_clock;

constexpr double kKib = 1024.0;
constexpr double kMib = kKib * kKib;

struct Options {
    std::string left;
    std::string right;
    std::string config;
    std::string out_dir;
    std::string prefix;
    std::string resources;
    std::string rgb;
    std::string rgb_calib;
    bool want_cloud = true;
    bool demo = false;
};

void usage(const char* program) {
    std::printf("usage: %s <left> <right> <config.json> [--out-dir DIR] [--prefix P] [--no-cloud]\n"
                "       %s --demo [--resources DIR] [--out-dir DIR] [--no-cloud]\n"
                "\n"
                "  <left>, <right>   jpg, jpeg, png or bmp image pair\n"
                "  <config.json>     sgbm_config.json; image paths are never read from it\n"
                "  --demo            run the built-in oven scene instead of a positional pair\n"
                "  --resources DIR   scene directory, overriding the compiled-in default\n"
                "  --out-dir DIR     override output.directory from the config\n"
                "  --prefix P        override output.prefix from the config\n"
                "  --rgb FILE --rgb-calib FILE  optional synchronized RGB image and calibration\n"
                "  --no-cloud        skip the point cloud, which is the expensive artefact\n",
                program, program);
}

std::string join_path(const std::string& directory, const std::string& name) {
    if (directory.empty()) {
        return name;
    }
    const char last = directory.back();
    return (last == '/' || last == '\\') ? directory + name : directory + "/" + name;
}

/// Absolute paths in a config are left alone: only a relative one is re-anchored.
bool is_absolute(const std::string& path) {
    if (path.empty()) {
        return false;
    }
    if (path[0] == '/' || path[0] == '\\') {
        return true;
    }
    return path.size() > 1 && path[1] == ':';
}

std::string anchored(const std::string& base, const std::string& path) {
    return (path.empty() || is_absolute(path)) ? path : join_path(base, path);
}

std::string directory_of(const std::string& path) {
    const std::size_t cut = path.find_last_of("/\\");
    return cut == std::string::npos ? std::string() : path.substr(0, cut);
}

bool readable(const std::string& path) {
    std::error_code code;
    return !path.empty() && std::filesystem::is_regular_file(path, code);
}

/**
 * @brief Resolve a calibration path written inside a config against the config's own directory.
 *
 * `sv::config_load()` keeps the string verbatim, so the library resolves it against the process
 * working directory. That is the wrong anchor for `stereo_cli scene/left.png scene/right.png
 * scene/sgbm_config.json` run from elsewhere: the yml files sit beside the config, not beside the
 * caller. Anchoring only when the anchored file really exists keeps the old working-directory
 * behaviour for configs that rely on it, so nothing that worked before can break.
 */
std::string resolve_against_config(const std::string& config_dir, const std::string& path) {
    const std::string candidate = anchored(config_dir, path);
    return readable(candidate) ? candidate : path;
}

bool parse(int argc, char** argv, Options& options) {
    std::vector<std::string> positional;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--out-dir" && i + 1 < argc) {
            options.out_dir = argv[++i];
        } else if (argument == "--prefix" && i + 1 < argc) {
            options.prefix = argv[++i];
        } else if (argument == "--resources" && i + 1 < argc) {
            options.resources = argv[++i];
        } else if (argument == "--rgb" && i + 1 < argc) {
            options.rgb = argv[++i];
        } else if (argument == "--rgb-calib" && i + 1 < argc) {
            options.rgb_calib = argv[++i];
        } else if (argument == "--demo") {
            options.demo = true;
        } else if (argument == "--no-cloud") {
            options.want_cloud = false;
        } else if (argument == "--help" || argument == "-h") {
            return false;
        } else if (!argument.empty() && argument[0] == '-') {
            std::fprintf(stderr, "unknown option: %s\n", argument.c_str());
            return false;
        } else {
            positional.push_back(argument);
        }
    }
    if (options.demo) {
        if (!positional.empty()) {
            std::fprintf(stderr, "usage: --demo takes no positional arguments\n");
            return false;
        }
        return true;
    }
    if (positional.size() != 3) {
        return false;
    }
    options.left = positional[0];
    options.right = positional[1];
    options.config = positional[2];
    return true;
}

/// Milliseconds between two readings of the monotonic clock.
double elapsed_ms(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<double, std::milli>(to - from).count();
}

/**
 * @brief [en] Peak resident set size of this process in MiB, or a negative value when the platform
 * cannot report it
 * @brief [zh] 本进程的峰值常驻内存（MiB），平台无法报告时返回负值
 *
 * Every platform is read through a mechanism that starts at zero in this process. `getrusage` is
 * deliberately avoided on Linux: its `ru_maxrss` is inherited across `fork` and not reset by
 * `exec`, so a program started from a heavy parent reports the parent's high-water mark as its
 * own. `/proc/self/status` `VmHWM` is reset by `exec`, so it reports this process only.
 */
double peak_resident_mb() {
#if defined(_WIN32)
    // PeakWorkingSetSize belongs to this process object and is created fresh by spawn.
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                             sizeof(counters)) == 0) {
        return -1.0;
    }
    return static_cast<double>(counters.PeakWorkingSetSize) / kMib;
#elif defined(__APPLE__)
    // BSD resets the resource usage on exec, so ru_maxrss here is this process's own peak.
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return -1.0;
    }
    return static_cast<double>(usage.ru_maxrss) / kMib; // bytes on macOS
#else
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmHWM:", 0) != 0) {
            continue;
        }
        const std::size_t first = line.find_first_of("0123456789");
        if (first == std::string::npos) {
            return -1.0;
        }
        return static_cast<double>(std::stol(line.substr(first))) / kKib; // reported in kB
    }
    return -1.0;
#endif
}

/// The scene directory a --demo run reads from, or an empty string when nothing is built in.
///
/// The scene *is* the resource directory: sgbm_config.json, the calibration yml files and the
/// image pair sit side by side, so no extra level has to be named here.
std::string demo_scene(const Options& options) {
    return options.resources.empty() ? std::string(SV_DEMO_RESOURCES) : options.resources;
}

} // namespace

int main(int argc, char** argv) {
    const Clock::time_point start = Clock::now();

    Options options;
    if (!parse(argc, argv, options)) {
        usage(argv[0]);
        return kExitUsage;
    }

    std::string scene;
    if (options.demo) {
        scene = demo_scene(options);
        if (scene.empty()) {
            std::fprintf(stderr, "demo: no built-in resource directory, pass --resources DIR\n");
            return kExitUsage;
        }
        options.left = join_path(scene, "left_on.png");
        options.right = join_path(scene, "right_on.png");
        options.config = join_path(scene, "sgbm_config.json");
        if (options.out_dir.empty()) {
            options.out_dir = "stereo_out";
        }
    }

    sv::Config config;
    std::string error;
    if (!sv::config_load(options.config, config, &error)) {
        std::fprintf(stderr, "config: %s\n", error.c_str());
        return kExitConfig;
    }
    for (const std::string& warning : config.warnings) {
        std::fprintf(stderr, "config: %s\n", warning.c_str());
    }

    // The yml files are named relative to the config, so they are looked up beside it first; a
    // config that relies on working-directory paths keeps working because the anchor is only
    // adopted when the file is really there.
    const std::string config_dir = directory_of(options.config);
    config.stereo_yml = resolve_against_config(config_dir, config.stereo_yml);

    if (config.stereo_yml.empty()) {
        std::fprintf(stderr, "config: calibration.stereo_yml is empty\n");
        return kExitConfig;
    }

    sv::Pipeline pipeline{config};
    if (!pipeline.set_calibration_files(config.stereo_yml)) {
        std::fprintf(stderr, "calibration: %s\n", pipeline.last_error().c_str());
        return kExitConfig;
    }
    if (!pipeline.set_input_image(options.left, options.right)) {
        std::fprintf(stderr, "input: %s\n", pipeline.last_error().c_str());
        return kExitConfig;
    }
    if (options.rgb.empty() != options.rgb_calib.empty() ||
        (options.want_cloud && config.cloud_rgb && options.rgb.empty())) {
        std::fprintf(stderr, "RGB output requires --rgb and --rgb-calib\n");
        return kExitConfig;
    }
    if (!options.rgb.empty() && !pipeline.set_rgb_image(options.rgb, options.rgb_calib)) {
        std::fprintf(stderr, "RGB input: %s\n", pipeline.last_error().c_str());
        return kExitConfig;
    }
    const Clock::time_point loaded = Clock::now();

    if (!pipeline.run()) {
        std::fprintf(stderr, "run: %s\n", pipeline.last_error().c_str());
        return kExitRun;
    }
    const Clock::time_point ran = Clock::now();

    const sv::RunReport& report = pipeline.report();
    std::printf("input    %s + %s\n", options.left.c_str(), options.right.c_str());
    std::printf("rectified %dx%d, window %d + %d\n", report.rectified_width, report.rectified_height,
                report.min_disparity, report.num_disparities);
    std::printf("timing   rectify %.1f ms, match %.1f ms, depth %.1f ms\n", report.rectify_ms, report.match_ms,
                report.depth_ms);
    std::printf("valid    %.1f%% of pixels\n", report.valid_ratio * 100.0);
    std::printf("disparity p05/p50/p95 %.2f / %.2f / %.2f px\n", report.disparity_p05, report.disparity_p50,
                report.disparity_p95);
    std::printf("depth    p05/p50/p95 %.3f / %.3f / %.3f m\n", report.depth_p05, report.depth_p50, report.depth_p95);
    if (options.demo) {
        // Informational only: the CLI is a general tool, so a miss is reported, never enforced.
        std::printf("scene    median disparity %.2f px against ground truth %.2f px (%+.2f px)\n", report.disparity_p50,
                    kSceneDisparityP50, report.disparity_p50 - kSceneDisparityP50);
    }

    const std::string directory = options.out_dir.empty() ? config.output_directory : options.out_dir;
    const std::string prefix = options.prefix.empty() ? config.output_prefix : options.prefix;

    // An explicitly named directory is created here; one that comes from the config is left to
    // fail, so a typo in a deployment config reports instead of silently writing elsewhere.
    if (!options.out_dir.empty()) {
        std::error_code code;
        std::filesystem::create_directories(options.out_dir, code);
        if (code) {
            std::fprintf(stderr, "output: cannot create %s: %s\n", options.out_dir.c_str(), code.message().c_str());
            return kExitWrite;
        }
    }

    const std::string disparity_path = join_path(directory, prefix + "disparity.png");
    const std::string disparity_color_path = join_path(directory, prefix + "disparity_color.png");
    const std::string depth_path = join_path(directory, prefix + "depth.png");
    const std::string depth_color_path = join_path(directory, prefix + "depth_color.png");
    if (!pipeline.save_disparity_image(disparity_path)) {
        std::fprintf(stderr, "save: %s\n", pipeline.last_error().c_str());
        return kExitWrite;
    }
    if (!pipeline.save_depth_image(depth_path)) {
        std::fprintf(stderr, "save: %s\n", pipeline.last_error().c_str());
        return kExitWrite;
    }
    if (!pipeline.save_disparity_image(disparity_color_path, true)) {
        std::fprintf(stderr, "save: %s\n", pipeline.last_error().c_str());
        return kExitWrite;
    }
    if (!pipeline.save_depth_image(depth_color_path, true)) {
        std::fprintf(stderr, "save: %s\n", pipeline.last_error().c_str());
        return kExitWrite;
    }
    std::printf("wrote    %s (16-bit measurement)\n", disparity_path.c_str());
    std::printf("wrote    %s (16-bit measurement)\n", depth_path.c_str());
    std::printf("wrote    %s (colour, near = warm)\n", disparity_color_path.c_str());
    std::printf("wrote    %s (colour, near = warm)\n", depth_color_path.c_str());

    if (options.want_cloud) {
        const std::string pcd_path = join_path(directory, prefix + "cloud.pcd");
        const std::string ply_path = join_path(directory, prefix + "cloud.ply");
        if (!pipeline.save_pointcloud(pcd_path)) {
            std::fprintf(stderr, "save: %s\n", pipeline.last_error().c_str());
            return kExitWrite;
        }
        if (!pipeline.save_pointcloud(ply_path)) {
            std::fprintf(stderr, "save: %s\n", pipeline.last_error().c_str());
            return kExitWrite;
        }
        std::printf("wrote    %s\n", pcd_path.c_str());
        std::printf("wrote    %s\n", ply_path.c_str());
        if (!options.rgb.empty()) {
            const std::string rgb_path = join_path(directory, prefix + "cloud_rgb.ply");
            if (!pipeline.save_rgb_pointcloud(rgb_path)) {
                std::fprintf(stderr, "save: %s\n", pipeline.last_error().c_str());
                return kExitWrite;
            }
            std::printf("wrote    %s\n", rgb_path.c_str());
        }
        const Clock::time_point cloud_start = Clock::now();
        const sv::PointCloud& cloud = pipeline.get_pointcloud();
        const double cloud_ms = elapsed_ms(cloud_start, Clock::now());
        std::printf("cloud    %zu points, build %.1f ms\n", cloud.points.size(), cloud_ms);
    }
    const Clock::time_point written = Clock::now();

    // Printed last so a reader sees the result before the bill: load is I/O, run is the algorithm
    // the benchmarks quote, and write grows with whatever the caller saves.
    std::printf("elapsed  load %.1f ms, run %.1f ms, write %.1f ms, total %.1f ms\n", elapsed_ms(start, loaded),
                elapsed_ms(loaded, ran), elapsed_ms(ran, written), elapsed_ms(start, written));
    const double peak_mb = peak_resident_mb();
    if (peak_mb < 0.0) {
        std::printf("memory   peak unavailable on this platform\n");
    } else {
        std::printf("memory   peak %.1f MB resident\n", peak_mb);
    }
    return 0;
}
