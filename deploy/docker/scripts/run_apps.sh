#!/usr/bin/env bash
set -Eeuo pipefail

source /usr/local/lib/kbe-docker/apps-common.sh

if [[ -z ${KBE_MACHINES_ADDRESS:-} ]]; then
  if [[ -z ${KBE_MACHINE_IP:-} ]]; then
    KBE_MACHINE_IP=$(python3 -c 'import socket; print(socket.gethostbyname(socket.gethostname()))')
  fi
  if [[ -z $KBE_MACHINE_IP ]]; then
    printf 'Could not determine the container address; set KBE_MACHINE_IP explicitly.\n' >&2
    exit 2
  fi
  export KBE_MACHINES_ADDRESS=$KBE_MACHINE_IP
fi

mkdir -p "$KBE_RUN_DIR"
chmod 700 "$KBE_RUN_DIR"

if ! kbe_clear_stale_manager_pid; then
  if ! previous_pid=$(kbe_read_manager_pid); then
    previous_pid=unknown
  fi
  printf 'run_apps.sh is already running with PID %s.\n' "$previous_pid" >&2
  exit 1
fi

if [[ -r $KBE_APPS_PID_FILE ]]; then
  while read -r name pid; do
    if kbe_is_app_pid "$pid" "$name"; then
      printf 'Found an App from a previous run (name=%s, pid=%s); refusing to start a second set.\n' "$name" "$pid" >&2
      exit 1
    fi
  done < "$KBE_APPS_PID_FILE"
fi

: > "$KBE_APPS_PID_FILE"
printf '%s\n' "$$" > "$KBE_MANAGER_PID_FILE"
kbe_write_status starting

APP_PIDS=()
STOP_REQUESTED=0
FAILURE_STATUS=0

# The signal trap invokes this function indirectly.
# shellcheck disable=SC2329
request_stop() {
  STOP_REQUESTED=1
}

trap request_stop TERM INT

start_app() {
  local name=$1
  local cid=$2
  local gus=$3
  local binary="$KBE_BIN_PATH/$name"

  if [[ ! -x $binary ]]; then
    printf 'App binary is missing or not executable: %s\n' "$binary" >&2
    FAILURE_STATUS=1
    STOP_REQUESTED=1
    return
  fi

  local -a args=("--cid=$cid" "--gus=$gus")

  "$binary" "${args[@]}" &
  local pid=$!
  APP_PIDS+=("$pid")
  printf '%s %s\n' "$name" "$pid" >> "$KBE_APPS_PID_FILE"
  printf 'Started %s (pid=%s).\n' "$name" "$pid"
}

for app in \
  'machine 1001 1' \
  'logger 2001 2' \
  'interfaces 3001 3' \
  'dbmgr 4001 4' \
  'baseappmgr 5001 5' \
  'cellappmgr 6001 6' \
  'baseapp 7001 7' \
  'cellapp 8001 8' \
  'loginapp 9001 9'; do
  if (( STOP_REQUESTED != 0 )); then
    break
  fi
  read -r name cid gus <<< "$app"
  start_app "$name" "$cid" "$gus"
done

if (( STOP_REQUESTED == 0 )); then
  kbe_write_status running
  printf 'All default KBE components have been started. Waiting for shutdown.\n'
fi

while (( STOP_REQUESTED == 0 )); do
  set +e
  wait -n -p EXITED_PID "${APP_PIDS[@]}"
  wait_status=$?
  set -e

  if (( STOP_REQUESTED != 0 )); then
    break
  fi

  if [[ $(<"$KBE_APPS_STATUS_FILE") == forcing ]]; then
    break
  fi

  printf 'App exited unexpectedly (pid=%s, status=%s); stopping the remaining components.\n' \
    "${EXITED_PID:-unknown}" "$wait_status" >&2
  FAILURE_STATUS=1
  STOP_REQUESTED=1
done

if [[ $(<"$KBE_APPS_STATUS_FILE") == forcing ]]; then
  exit 137
fi

kbe_write_status stopping
printf 'Stopping application components through the KBE cluster controller.\n'

if ! timeout --signal=TERM --kill-after=5s "${KBE_CLUSTER_STOP_TIMEOUT}s" \
  python3 "$KBE_ROOT/kbe/tools/server/pycluster/cluster_controller.py" stop "$KBE_APP_UID"; then
  printf 'Cluster stop did not complete successfully; sending SIGINT to remaining Apps.\n' >&2
  FAILURE_STATUS=1
fi

kbe_signal_remaining_apps INT

for pid in "${APP_PIDS[@]}"; do
  set +e
  wait "$pid"
  set -e
done

if (( FAILURE_STATUS == 0 )); then
  kbe_write_status stopped
  printf 'All KBE components have stopped.\n'
else
  kbe_write_status failed
  printf 'KBE components stopped with errors; inspect the container logs.\n' >&2
fi

exit "$FAILURE_STATUS"
