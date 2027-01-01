import os

from conan import ConanFile
from conan.tools.build import check_min_cppstd
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import copy, get, rm, rmdir

required_conan_version = ">=2.0"


class MpmcConan(ConanFile):
    name = "mpmc"
    description = "C++23 multi-producer multi-consumer queues: bounded, lock-free, sharded and elastic"
    license = "MIT"
    url = "https://github.com/developerz-ai/mpmc-optim"
    homepage = url
    topics = ("queue", "mpmc", "concurrency", "multithreading", "header-only")
    package_type = "library"
    settings = "os", "arch", "compiler", "build_type"
    # header_only=False adds the C library: mpmc::c_static, or mpmc::c_shared with shared=True. Either is
    # mpmc::c too.
    options = {"header_only": [True, False], "shared": [True, False]}
    default_options = {"header_only": True, "shared": False}
    implements = ["auto_header_only", "auto_shared_fpic"]

    def set_version(self):
        self.version = self.version or next(iter(self.conan_data["sources"]))

    def layout(self):
        cmake_layout(self, src_folder="src")

    def validate(self):
        check_min_cppstd(self, 23)

    def source(self):
        get(self, **self.conan_data["sources"][self.version], strip_root=True)

    def generate(self):
        tc = CMakeToolchain(self)
        tc.cache_variables["MPMC_BUILD_C_API"] = not self.options.header_only
        for part in ("TESTS", "BENCHMARKS", "EXAMPLES"):
            tc.cache_variables[f"MPMC_BUILD_{part}"] = False
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        copy(self, "LICENSE", self.source_folder, os.path.join(self.package_folder, "licenses"))
        CMake(self).install()
        # Conan writes its own CMake and pkg-config files.
        rmdir(self, os.path.join(self.package_folder, "lib", "cmake"))
        rmdir(self, os.path.join(self.package_folder, "lib", "pkgconfig"))
        rmdir(self, os.path.join(self.package_folder, "share"))
        if self.options.header_only:
            return
        # The build makes both libraries. Keep the one the package id promises.
        unwanted = (
            ("libmpmc.a", "mpmc_static.lib")
            if self.options.shared
            else ("libmpmc.so*", "libmpmc*.dylib", "mpmc.lib", "mpmc.dll")
        )
        for pattern in unwanted:
            rm(self, pattern, self.package_folder, recursive=True)

    def package_info(self):
        # Its default name is mpmc::mpmc, which here means the headers alone.
        self.cpp_info.set_property("cmake_target_name", "mpmc::all")
        headers = self.cpp_info.components["mpmc"]
        headers.set_property("cmake_target_name", "mpmc::mpmc")
        headers.set_property("pkg_config_name", "mpmc")
        headers.bindirs = []
        headers.libdirs = []
        if self.settings.os == "Windows":
            headers.system_libs = ["synchronization"]
        if self.options.header_only:
            return
        shared = self.options.shared
        library = self.cpp_info.components["c"]
        library.set_property("cmake_target_name", "mpmc::c_shared" if shared else "mpmc::c_static")
        library.set_property("cmake_target_aliases", ["mpmc::c"])
        library.set_property("pkg_config_name", "mpmc-c")
        library.libs = ["mpmc_static" if self.settings.os == "Windows" and not shared else "mpmc"]
        if self.settings.os == "Windows":
            library.system_libs = ["synchronization"]
