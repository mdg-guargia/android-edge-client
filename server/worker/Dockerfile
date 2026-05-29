# ───────── Stage 1 : build ─────────
FROM ubuntu:22.04 AS builder

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential \
        cmake \
        libhiredis-dev \
        libopencv-dev \
        ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /build
COPY CMakeLists.txt .
COPY src/ ./src/

RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && \
    cmake --build build -j$(nproc)

# ───────── Stage 2 : runtime ─────────
FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        libhiredis0.14 \
        libopencv-core4.5d libopencv-imgproc4.5d libopencv-imgcodecs4.5d \
    && rm -rf /var/lib/apt/lists/*

COPY --from=builder /build/build/worker /usr/local/bin/worker

# Volume monté par docker-compose
RUN mkdir -p /data

ENTRYPOINT ["/usr/local/bin/worker"]
