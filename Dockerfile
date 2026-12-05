# ---- build stage ----
FROM ubuntu:24.04 AS build

RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        build-essential cmake ca-certificates libasio-dev libsqlite3-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY CMakeLists.txt ./
COPY src ./src

RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    && cmake --build build -j"$(nproc)"

# ---- runtime stage ----
FROM ubuntu:24.04

RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        libsqlite3-0 ca-certificates \
    && rm -rf /var/lib/apt/lists/*

RUN useradd --system --create-home --home-dir /app app
WORKDIR /app
COPY --from=build /src/build/IPInventoryApi /app/IPInventoryApi
COPY static /app/static
RUN mkdir -p /app/data && chown app:app /app/data
USER app

ENV PORT=18080 \
    STATIC_DIR=/app/static \
    DB_PATH=/app/data/ip_inventory.db

EXPOSE 18080
CMD ["/app/IPInventoryApi"]
