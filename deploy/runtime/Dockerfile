# This base image is supplied externally. Never build it on the local device.
# Load the provided image before building the gateway.
FROM jazebeh-gateway-build-base:0.2.0-musl1 AS build
WORKDIR /source
COPY conanfile.py conan.lock CMakeLists.txt ./
COPY conan/ conan/
COPY cmake/ cmake/
COPY src/ src/
COPY tests/ tests/
RUN conan install . --profile:all=conan/profiles/linux-gcc13 --lockfile=conan.lock --no-remote \
    && cmake --preset conan-release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON \
    && cmake --build --preset conan-release --parallel \
    && strip build/Release/jazebeh-gateway

FROM scratch
COPY --from=build /opt/jazebeh-runtime/ /
COPY --from=build /source/build/Release/jazebeh-gateway /usr/local/bin/jazebeh-gateway
WORKDIR /opt/jazebeh
COPY migrations/ migrations/
COPY openapi/ openapi/
RUN mkdir -p uploads && chown jazebeh:jazebeh uploads
USER 65532:65532
ENTRYPOINT ["/usr/local/bin/jazebeh-gateway"]
