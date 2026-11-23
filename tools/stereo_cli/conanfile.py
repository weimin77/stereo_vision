import json
import os
from pathlib import Path

import yaml

from conan import ConanFile
from conan.tools.build import cross_building
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout


class StereoCliRecipe(ConanFile):
    settings = "os", "compiler", "build_type", "arch"
    generators = "CMakeDeps"

    root = Path(__file__).resolve().parents[2]
    metadata = json.loads((root / "metadata.json").read_text(encoding="utf-8"))
    dependency_refs = yaml.safe_load((root / "conandata.yml").read_text(encoding="utf-8"))["requirements"]
    opencv = next(requirement for requirement in dependency_refs if requirement.split("/")[0].lower() == "opencv")
    requires = (f"stereo_vision/{metadata['version']}", opencv)

    def layout(self):
        if cross_building(self):
            cmake_layout(self, build_folder=os.path.join("build", str(self.settings.arch)))
        else:
            cmake_layout(self, build_folder=os.path.join("build", "host"))

    def generate(self):
        CMakeToolchain(self).generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()
