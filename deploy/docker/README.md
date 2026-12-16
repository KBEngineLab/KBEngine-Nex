# KBEngine Nex Docker

## 获取镜像

推荐从 Docker Hub 拉取：

```shell
docker pull kbenginelab/kbengine-nex:latest
```

Compose 默认使用这个镜像。也可以从 GitHub Release 下载对应架构的 Docker 镜像归档并用 `docker load` 导入。需要修改镜像内容时，再在引擎仓库根目录自行构建：

```shell
docker build --platform linux/amd64 --tag kbengine-nex:local .
docker run --rm kbengine-nex:local kbcmd --help
```

如果 Docker Hub 无法访问，需要自行解决 Docker Engine 的网络或代理问题。镜像使用 `linux-ninja-servers-release` 构建，默认基于 Ubuntu 24.04，并以 UID/GID `10001` 运行。业务资产、配置和密钥通过运行时挂载提供，不应写入镜像或构建参数。`KBE_BUILD_JOBS` 可设置构建并发数；`KBE_BASE_IMAGE` 可指定构建和运行阶段使用的基础镜像。

镜像已通过 Dockerfile 设置 `KBE_ROOT`、`KBE_BIN_PATH`、`KBE_RES_PATH` 和 `PATH`，可以直接用镜像内的程序名选择启动组件，例如 `docker run -d --name cellapp-1 IMAGE cellapp --cid=8001 --gus=8`。镜像默认命令为 `kbcmd --help`；镜像名后的命令会替换它。这个命令只负责后台启动指定进程，不会自动启动其他 App。要通过 `docker logs -f cellapp-1` 查看组件运行日志，在启动参数中追加 `--log-to-console`。

需要同时把组件日志输出到容器控制台时，在组件启动参数中追加 `--log-to-console`，例如 `docker run -d --name cellapp-1 IMAGE cellapp --cid=8001 --gus=8 --log-to-console`。文件日志和 Logger 转发仍保持开启。Compose 样例中的组件由各自服务独立启动，因此要在需要观察的服务 `command` 中分别添加此参数，再用 `docker compose -f deploy/docker/compose.yaml logs -f <service>` 查看。

## 单容器本地试跑

本地快速验证时，可以用 `run_apps.sh` 在一个容器中启动 Machine、Logger、Interfaces、DBMgr、BaseAppMgr、CellAppMgr，以及一个 BaseApp、CellApp 和 LoginApp。它不替代 Compose 的多容器部署，不适合作为正式环境的进程隔离和扩容方式。运行前仍需挂载项目资源和配置，并准备好可访问的数据库：

```shell
docker run -d --init --stop-timeout=300 --name kbe-all \
  -p 20013-20025:20013-20025/tcp \
  -p 20005-20009:20005-20009/udp \
  -v /srv/kbe/server_assets:/assets \
  -v /etc/kbe/kbengine.xml:/etc/kbe/server/kbengine.xml \
  kbenginelab/kbengine-nex:latest run_apps.sh
```

日志目录挂载是可选的。不挂载时，文件日志写在容器的 `/var/lib/kbe/logs`；需要保留到宿主机时，额外添加 `-v ./logs/kbe-all:/var/lib/kbe/logs`。

正常停服使用 `docker stop kbe-all`，也可以执行 `docker exec -it kbe-all stop_apps.sh` 请求同一套停服流程。默认 Docker 停止等待时间是 300 秒；如果项目需要更久，应同时调大 `--stop-timeout` 和 `KBE_CLUSTER_STOP_TIMEOUT`。若集群控制器超时，脚本会记录失败并改用 SIGINT 请求组件退出，之后要检查日志确认停服结果。`kill_apps.sh` 会强制结束 App，只用于紧急情况；它不会等待 Entity 入库。容器内无法自动识别 Machine 地址时，可以设置 `KBE_MACHINE_IP`。

## 启动集群

`compose.yaml` 提供一个双节点集群样例。管理器、BaseApp 和部分 CellApp 运行在 `machine-1` 所在节点，其余 CellApp 运行在 `machine-2` 所在节点。每个节点内的服务共享网络和 PID 命名空间；集群使用独立 bridge 网络，不挂载 Docker socket。LoginApp 和 BaseApp 共享 `machine-1` 的网络命名空间，Compose 将其客户端 TCP/UDP 端口发布到宿主机。

运行前设置以下环境变量：

- `KBE_ASSETS_DIR`：必填，游戏资产目录。没有默认值；填写相对 `compose.yaml` 的路径，无需填写宿主机绝对路径。
- `KBE_CONFIG_FILE`：`kbengine.xml` 文件。默认使用 demo 资产中的配置；使用自有资源时，应同时指定对应的配置文件。自定义路径可相对 `compose.yaml` 填写。配置中使用容器可访问的数据库地址；容器内访问宿主机数据库时，不要将 `127.0.0.1` 当作宿主机地址。
- `KBE_KEY_DIR`：可选。默认使用 `./keys`，也可以通过此变量指定其他密钥目录。
- `KBE_IMAGE`：可选。默认使用 `kbenginelab/kbengine-nex:latest`；使用 Release 归档或本地构建镜像时，设置为导入或构建后的镜像标签。

镜像以 `/var/lib/kbe` 为工作目录。资产目录可写挂载到 `/assets`；key 与配置文件也挂载到容器对应路径。Compose 示例将每个服务的日志写到独立的相对目录 `./logs/<service>`，该目录位于 `deploy/docker/logs`，不在 assets 里。Compose 会自动创建缺少的日志目录；需要记录网络包的组件会按需创建 `packets` 子目录。删除日志挂载后，日志仍写入容器的 `/var/lib/kbe/logs`。

这些 `KBE_*_DIR` 和 `KBE_CONFIG_FILE` 是 Compose 在宿主机侧解析挂载源路径用的变量，不是容器环境变量。Compose 中的相对路径以 `compose.yaml` 所在目录为基准。直接用 `docker run` 时不必设置这些变量，但必须自己挂载资源和配置，并配置 App 之间的网络、端口和启动顺序。

`machine/addresses/item` 必须与 Compose 中的节点地址一致。默认地址为 `172.30.163.10` 和 `172.30.163.20`，默认网段为 `172.30.163.0/24`；可分别通过 `KBE_NODE_1_IP`、`KBE_NODE_2_IP` 和 `KBE_CLUSTER_SUBNET` 覆盖，且需同步修改引擎配置。

Compose 在启动 LoginApp 和 BaseApp 时通过 `--config` 覆盖端口配置：LoginApp TCP 使用 `20013`，BaseApp TCP 使用 `20015`，BaseApp KCP/UDP 使用 `20005`。Compose 将这三个固定端口映射到相同的宿主机端口。修改启动参数中的端口时，必须同步修改 Compose 的映射。使用不同的宿主机端口时，还需配置正确的 `externalAddress`，确保客户端收到可从外部访问的地址和端口。挂载的资产应包含 Linux 可用的脚本和依赖，不要让 Linux 镜像误用 Windows Python 虚拟环境。

```shell
docker compose -f deploy/docker/compose.yaml config --quiet
docker compose -f deploy/docker/compose.yaml up -d
docker compose -f deploy/docker/compose.yaml ps
docker compose -f deploy/docker/compose.yaml logs cellappmgr
```

**不要直接运行 `docker compose down` 或 `docker compose stop` 关服。** 这些命令不会等待 KBE 实体入库完成。先通过集群控制脚本停止业务组件；脚本会持续查询组件状态，直到业务组件退出后才返回。使用 `stop` 命令以保留 Machine 在线，避免控制脚本在执行过程中停止自身所在容器：

```shell
docker compose -f deploy/docker/compose.yaml exec -T machine-1 \
  python3 /opt/kbe/kbe/tools/server/pycluster/cluster_controller.py stop 10001
```

确认命令显示 `ClusterStopHandler::do: completed!`，并确认各业务组件已退出后，再移除容器和网络：

```shell
docker compose -f deploy/docker/compose.yaml down
```

只有在确认集群业务组件已完成停服后，才能使用 `down` 清理 Compose 资源。此时容器中只剩 Machine，不再有需要等待实体入库的业务组件。不要通过 Docker 的停止宽限期替代 KBE 停服流程。

资产目录可写挂载到 `/assets`。引擎以 `/var/lib/kbe` 为工作目录，文件日志写入 `/var/lib/kbe/logs`；Compose 示例将它挂载到 `deploy/docker/logs/<service>`，单容器示例则默认保留在容器内。日志目录之外的工作区数据（例如 `run_apps.sh` 的运行状态文件）保留在容器文件系统中。

## io_uring 与 seccomp

Compose 使用 `seccomp-io-uring.json`，在保留 seccomp 的同时允许引擎当前使用的 `io_uring_setup`、`io_uring_enter` 和 `IORING_REGISTER_PROBE` 操作。配置基于 Docker Engine 默认 seccomp allowlist，并为相关系统调用增加参数限制。io_uring 会扩大容器可调用的内核接口范围；升级 Docker Engine 或修改引擎的 io_uring 调用方式时，应重新审查此配置。

当宿主机内核或容器运行环境不支持 io_uring，且初始化返回 `EPERM`、`EACCES`、`ENOSYS` 或 `ENOTSUP` 时，引擎会记录警告并回退到 epoll。可检查服务启动日志确认实际使用的网络后端。
