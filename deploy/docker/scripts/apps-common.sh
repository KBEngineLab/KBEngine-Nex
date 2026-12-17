#!/usr/bin/env bash

KBE_ROOT=${KBE_ROOT:-/opt/kbe}
KBE_BIN_PATH=${KBE_BIN_PATH:-"$KBE_ROOT/kbe/bin/server"}
KBE_RUN_DIR=${KBE_RUN_DIR:-/var/lib/kbe/run}
KBE_APPS_PID_FILE="$KBE_RUN_DIR/apps.pids"
KBE_MANAGER_PID_FILE="$KBE_RUN_DIR/run_apps.pid"
KBE_APPS_STATUS_FILE="$KBE_RUN_DIR/apps.status"
KBE_APP_UID=${KBE_APP_UID:-$(id -u)}
KBE_CLUSTER_STOP_TIMEOUT=${KBE_CLUSTER_STOP_TIMEOUT:-240}
KBE_STOP_WAIT_TIMEOUT=${KBE_STOP_WAIT_TIMEOUT:-$((KBE_CLUSTER_STOP_TIMEOUT + 60))}

if [[ ! $KBE_APP_UID =~ ^[0-9]+$ ]]; then
  printf 'KBE_APP_UID must be a numeric UID: %s\n' "$KBE_APP_UID" >&2
  exit 2
fi

if [[ ! $KBE_CLUSTER_STOP_TIMEOUT =~ ^[1-9][0-9]*$ ]]; then
  printf 'KBE_CLUSTER_STOP_TIMEOUT must be a positive number of seconds.\n' >&2
  exit 2
fi

if [[ ! $KBE_STOP_WAIT_TIMEOUT =~ ^[1-9][0-9]*$ ]]; then
  printf 'KBE_STOP_WAIT_TIMEOUT must be a positive number of seconds.\n' >&2
  exit 2
fi

kbe_write_status() {
  printf '%s\n' "$1" > "$KBE_APPS_STATUS_FILE"
}

kbe_read_manager_pid() {
  [[ -r $KBE_MANAGER_PID_FILE ]] || return 1
  local pid=
  IFS= read -r pid < "$KBE_MANAGER_PID_FILE" || true
  [[ $pid =~ ^[0-9]+$ ]] || return 1
  printf '%s\n' "$pid"
}

kbe_is_manager_pid() {
  local pid=$1
  [[ $pid =~ ^[0-9]+$ && -r /proc/$pid/cmdline ]] || return 1
  tr '\0' '\n' < "/proc/$pid/cmdline" | grep -Fxq /usr/local/bin/run_apps.sh
}

# 容器复启会保留旧 PID 文件，而新 supervisor 会再次拿到 PID 1；当前进程匹配到自己时只是陈旧标记。
kbe_is_other_manager_pid() {
  local pid=$1
  [[ $pid =~ ^[0-9]+$ && $pid != "$$" ]] || return 1
  kbe_is_manager_pid "$pid"
}

kbe_clear_stale_manager_pid() {
  local pid
  if pid=$(kbe_read_manager_pid) && kbe_is_other_manager_pid "$pid"; then
    return 1
  fi
  rm -f "$KBE_MANAGER_PID_FILE"
}

kbe_is_app_pid() {
  local pid=$1
  local expected_name=$2
  local actual_name=
  [[ $pid =~ ^[0-9]+$ && -r /proc/$pid/comm ]] || return 1
  IFS= read -r actual_name < "/proc/$pid/comm"
  [[ $actual_name == "$expected_name" ]]
}

kbe_signal_remaining_apps() {
  local signal=$1
  local name recorded_name pid
  [[ -r $KBE_APPS_PID_FILE ]] || return 0
  for name in loginapp cellapp baseapp cellappmgr baseappmgr dbmgr interfaces logger machine; do
    while read -r recorded_name pid; do
      [[ $recorded_name == "$name" ]] || continue
      if kbe_is_app_pid "$pid" "$name"; then
        kill "-$signal" "$pid" 2>/dev/null || true
      fi
    done < "$KBE_APPS_PID_FILE"
  done
}

kbe_kill_remaining_apps() {
  local recorded_name pid
  [[ -r $KBE_APPS_PID_FILE ]] || return 0
  while read -r recorded_name pid; do
    if kbe_is_app_pid "$pid" "$recorded_name"; then
      kill -KILL "$pid" 2>/dev/null || true
    fi
  done < "$KBE_APPS_PID_FILE"
}
