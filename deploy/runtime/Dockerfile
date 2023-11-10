FROM alpine:3.20.3@sha256:1e42bbe2508154c9126d48c2b8a75420c3544343bf86fd041fb7527e017a4b4a AS build

ARG HTTP_PROXY
ARG HTTPS_PROXY
ARG http_proxy
ARG https_proxy

RUN apk add --no-cache \
        bash \
        clang18-extra-tools=18.1.6-r0 \
        cmake=3.29.3-r0 \
        g++=13.2.1_git20240309-r1 \
        gcc=13.2.1_git20240309-r1 \
        git \
        linux-headers \
        make \
        perl \
        ninja-build=1.12.1-r0 \
        ninja-is-really-ninja=1.12.1-r0 \
        py3-pip \
        python3
COPY requirements-dev.txt /tmp/requirements-dev.txt
RUN python3 -m pip install --break-system-packages --requirement /tmp/requirements-dev.txt
WORKDIR /source
COPY conanfile.py conan.lock CMakeLists.txt ./
COPY conan/ conan/
COPY cmake/ cmake/
COPY src/ src/
COPY tests/ tests/
RUN conan install . --profile:all=conan/profiles/linux-gcc13 --lockfile=conan.lock --build=missing \
    && cmake --preset conan-release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON \
    && cmake --build --preset conan-release --parallel \
    && strip build/Release/jazebeh-gateway

FROM alpine:3.20.3@sha256:1e42bbe2508154c9126d48c2b8a75420c3544343bf86fd041fb7527e017a4b4a
RUN apk add --no-cache ca-certificates libstdc++ \
    && addgroup -S -g 65532 jazebeh \
    && adduser -S -D -H -u 65532 -G jazebeh jazebeh
COPY --from=build /source/build/Release/jazebeh-gateway /usr/local/bin/jazebeh-gateway
WORKDIR /opt/jazebeh
COPY migrations/ migrations/
COPY openapi/ openapi/
RUN mkdir -p uploads && chown jazebeh:jazebeh uploads
USER 65532:65532
ENTRYPOINT ["/usr/local/bin/jazebeh-gateway"]
