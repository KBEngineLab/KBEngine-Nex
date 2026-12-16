ARG KBE_BASE_IMAGE=ubuntu:24.04
FROM ${KBE_BASE_IMAGE} AS build
ARG KBE_BUILD_JOBS=4
ENV VCPKG_ROOT=/opt/vcpkg \
    VCPKG_MAX_CONCURRENCY=${KBE_BUILD_JOBS}
WORKDIR /src

RUN apt-get -o Acquire::Retries=3 update \
    && apt-get -o Acquire::Retries=3 install -y --no-install-recommends \
    autoconf autoconf-archive automake bison build-essential ca-certificates cmake \
    curl file flex git libbz2-dev libcurl4-openssl-dev libffi-dev libtirpc-dev \
    libtool-bin ninja-build patch perl pkg-config python3 unzip uuid-dev zip zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*

# 使用 vcpkg.json 记录的提交，避免上游更新改变构建结果。
COPY kbe/src/vcpkg.json /src/kbe/src/vcpkg.json
RUN set -eu; \
    baseline="$(python3 -c 'import json, sys; print(json.load(sys.stdin)["builtin-baseline"])' < kbe/src/vcpkg.json)"; \
    git init "$VCPKG_ROOT"; \
    git -C "$VCPKG_ROOT" fetch --filter=blob:none https://github.com/microsoft/vcpkg.git "$baseline"; \
    git -C "$VCPKG_ROOT" checkout --detach FETCH_HEAD; \
    "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics

COPY kbe/src/ /src/kbe/src/
COPY kbe/res/ /src/kbe/res/
COPY kbe/bin/server/log4j.properties /src/kbe/bin/server/log4j.properties
WORKDIR /src/kbe/src
RUN --mount=type=cache,id=kbe-vcpkg-archives,target=/root/.cache/vcpkg/archives \
    cmake --preset linux-ninja -DBUILD_TESTING=OFF \
    && cmake --build --preset linux-ninja-servers-release --parallel "${KBE_BUILD_JOBS}"

FROM ${KBE_BASE_IMAGE} AS runtime
RUN apt-get -o Acquire::Retries=3 update \
    && DEBIAN_FRONTEND=noninteractive apt-get -o Acquire::Retries=3 install -y --no-install-recommends \
    ca-certificates libtirpc3t64 python3 \
    && rm -rf /var/lib/apt/lists/* \
    && groupadd --system --gid 10001 kbe \
    && useradd --system --uid 10001 --gid kbe --no-create-home --home-dir /var/lib/kbe kbe \
    && install -d -o kbe -g kbe /var/lib/kbe /var/lib/kbe/run \
    && install -d -o kbe -g kbe /var/lib/kbe/logs /var/lib/kbe/logs/packets /assets \
    && install -d /usr/local/lib/kbe-docker

COPY --from=build /src/kbe/bin/server/ /opt/kbe/kbe/bin/server/
COPY --from=build /src/kbe/res/ /opt/kbe/kbe/res/
COPY kbe/tools/server/pycluster/ /opt/kbe/kbe/tools/server/pycluster/
COPY kbe/tools/server/pycommon/ /opt/kbe/kbe/tools/server/pycommon/
COPY --chmod=644 deploy/docker/scripts/apps-common.sh /usr/local/lib/kbe-docker/apps-common.sh
COPY --chmod=755 deploy/docker/scripts/run_apps.sh deploy/docker/scripts/stop_apps.sh deploy/docker/scripts/kill_apps.sh /usr/local/bin/
COPY GPL-LICENSE.txt LGPL-LICENSE.txt /opt/kbe/
ENV KBE_ROOT=/opt/kbe \
    KBE_BIN_PATH=/opt/kbe/kbe/bin/server/ \
    KBE_RES_PATH=/opt/kbe/kbe/res/:/etc/kbe/:/assets/:/assets/res/ \
    PATH=/opt/kbe/kbe/bin/server:${PATH}
WORKDIR /var/lib/kbe
USER 10001:10001

# Python 扩展按需加载，因此不能仅检查服务端程序的链接依赖。
RUN set -eu; \
    cd "$KBE_BIN_PATH"; \
    for file in machine baseappmgr cellappmgr dbmgr loginapp baseapp cellapp bots logger interfaces kbcmd \
        /opt/kbe/kbe/res/scripts/common/lib-dynload/*.so; do \
        deps="$(ldd "$file")"; \
        if printf '%s\n' "$deps" | grep -q 'not found'; then printf '%s:\n%s\n' "$file" "$deps" >&2; exit 1; fi; \
    done; \
    python3 "$KBE_ROOT/kbe/tools/server/pycluster/cluster_controller.py" space --help > /dev/null
CMD ["kbcmd", "--help"]
