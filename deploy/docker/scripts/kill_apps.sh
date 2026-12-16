#!/usr/bin/env bash
set -Eeuo pipefail

source /usr/local/lib/kbe-docker/apps-common.sh

manager_pid=
if read_manager_pid=$(kbe_read_manager_pid); then
  manager_pid=$read_manager_pid
fi

if [[ -n $manager_pid ]] && kbe_is_manager_pid "$manager_pid"; then
  printf 'Force-killing KBE Apps and run_apps.sh (pid=%s).\n' "$manager_pid" >&2
  kbe_write_status forcing
  kbe_kill_remaining_apps
  kill -KILL "$manager_pid" 2>/dev/null || true
  exit 0
fi

printf 'No active run_apps.sh supervisor was found; no processes were killed.\n' >&2
exit 1
