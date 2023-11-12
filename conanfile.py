from conan import ConanFile
from conan.tools.cmake import cmake_layout


class JazebehGatewayConan(ConanFile):
    name = "jazebeh-messaging-gateway"
    version = "0.2.0"
    package_type = "application"
    settings = "os", "arch", "compiler", "build_type"
    generators = "CMakeDeps", "CMakeToolchain"
    default_options = {
        "drogon/*:with_boost": False,
        "drogon/*:with_orm": True,
        "drogon/*:with_postgres": True,
        "hiredis/*:with_ssl": True,
        "opentelemetry-cpp/*:with_otlp_http": True,
        "opentelemetry-cpp/*:with_zipkin": False,
        "redis-plus-plus/*:with_tls": True,
    }

    def requirements(self):
        self.requires("drogon/1.9.14")
        self.requires("libpq/16.15")
        self.requires("libcurl/8.23.0")
        self.requires("librdkafka/2.11.1")
        self.requires("nlohmann_json/3.11.3")
        self.requires("opentelemetry-cpp/1.22.0")
        self.requires("openssl/3.6.5")
        self.requires("redis-plus-plus/1.3.15")
        self.requires("spdlog/1.17.0")
        self.requires("tomlplusplus/3.4.0")
        self.test_requires("gtest/1.17.0")

    def layout(self):
        cmake_layout(self)
