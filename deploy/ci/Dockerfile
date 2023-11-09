FROM alpine:3.20.3@sha256:1e42bbe2508154c9126d48c2b8a75420c3544343bf86fd041fb7527e017a4b4a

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
RUN python3 -m pip install --break-system-packages --requirement /tmp/requirements-dev.txt \
    && rm /tmp/requirements-dev.txt

ENV CC=gcc \
    CXX=g++ \
    CLANG_FORMAT=/usr/lib/llvm18/bin/clang-format \
    CLANG_TIDY=/usr/lib/llvm18/bin/clang-tidy \
    CONAN_PROFILE=conan/profiles/linux-gcc13

WORKDIR /workspace
