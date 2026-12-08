#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "sv_calibration.hpp"

namespace {

namespace fs = std::filesystem;

std::string resource(const std::string& name) { return std::string(RESOURCES_PATH) + "/" + name; }

}  // namespace

TEST(Calibration, LoadsStereoFile) {
    sv::Calibration calibration;
    std::string error;
    ASSERT_TRUE(sv::calibration_load_stereo(resource("stereo.yml"), calibration, &error)) << error;

    EXPECT_TRUE(calibration.has_extrinsics);
    EXPECT_FALSE(calibration.has_rectification);
    // The shipped scene: 140 px focal length, 60 mm baseline, no distortion.
    EXPECT_NEAR(calibration.m1[0], 140.0, 1e-9);
    EXPECT_NEAR(calibration.m2[4], 140.0, 1e-9);
    EXPECT_NEAR(calibration.m1[2], 319.5, 1e-9);
    EXPECT_NEAR(calibration.t[0], -0.06, 1e-9);
    ASSERT_EQ(calibration.d1.size(), 5U);
}

TEST(Calibration, MissingFileIsReported) {
    sv::Calibration calibration;
    std::string error;
    EXPECT_FALSE(sv::calibration_load_stereo(resource("does-not-exist.yml"), calibration, &error));
    EXPECT_FALSE(error.empty());
}

TEST(Calibration, StereoFileMissingCameraIntrinsicsIsRejected) {
    const fs::path path = fs::temp_directory_path() / "sv_calibration_incomplete.yml";
    std::ofstream out(path);
    out << "%YAML:1.0\n---\nM1: !!opencv-matrix\n"
        << "   rows: 3\n   cols: 3\n   dt: d\n"
        << "   data: [ 140., 0., 319.5, 0., 140., 239.5, 0., 0., 1. ]\n";
    out.close();

    sv::Calibration calibration;
    std::string error;
    EXPECT_FALSE(sv::calibration_load_stereo(path.string(), calibration, &error));
    EXPECT_NE(error.find("M1 and M2"), std::string::npos) << error;
    fs::remove(path);
}

TEST(Calibration, ValidationRejectsNonPositiveFocalLength) {
    sv::Calibration calibration;
    std::string error;
    ASSERT_TRUE(sv::calibration_load_stereo(resource("stereo.yml"), calibration, &error)) << error;
    EXPECT_TRUE(sv::calibration_valid(calibration, &error)) << error;

    calibration.m1[0] = 0.0;
    EXPECT_FALSE(sv::calibration_valid(calibration, &error));
    EXPECT_NE(error.find("focal length"), std::string::npos) << error;
}
