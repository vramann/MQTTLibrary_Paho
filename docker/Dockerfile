# Stage 1: Build
FROM ubuntu:22.04 AS builder

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    git \
    libssl-dev \
    ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /build
COPY . .

RUN cmake --preset debug -DMQTT_BUILD_TESTS=OFF && \
    cmake --build build --parallel "$(nproc)"

# Stage 2: Runtime image (minimal)
FROM ubuntu:22.04 AS runtime

RUN apt-get update && apt-get install -y --no-install-recommends \
    libssl3 \
    ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY --from=builder /build/build/examples/ ./examples/
COPY --from=builder /build/configs/         ./configs/

# Default: run the single_publisher example
CMD ["./examples/single_publisher", "configs/default.yaml"]
