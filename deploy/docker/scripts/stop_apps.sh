#!/usr/bin/env bash
set -Eeuo pipefail

source /usr/local/lib/kbe-docker/apps-common.sh

if ! manager_pid=$(kbe_read_manager_pid) || ! kbe_is_manager_pid "$manager_pid"; then
  if [[ -r $KBE_APPS_STATUS_FILE && $(<"$KBE_APPS_STATUS_FILE") == stopped ]]; then
    printf 'KBE Apps are already stopped.\n'
    exit 0
  fi
  printf 'No active run_apps.sh supervisor was found in this container.\n' >&2
  exit 1
fi

printf 'Requesting graceful shutdown from run_apps.sh (pid=%s).\n' "$manager_pid"
kill -TERM "$manager_pid"

deadline=$((SECONDS + KBE_STOP_WAIT_TIMEOUT))
while (( SECONDS < deadline )); do
  status=unknown
  if [[ -r $KBE_APPS_STATUS_FILE ]]; then
    IFS= read -r status < "$KBE_APPS_STATUS_FILE" || true
  fi

  case "$status" in
    stopped)
      printf 'KBE Apps stopped cleanly.\n'
      exit 0
      ;;
    failed)
      printf 'KBE Apps stopped, but the supervisor reported an error.\n' >&2
      exit 1
      ;;
  esac

  if ! kbe_is_manager_pid "$manager_pid"; then
    if [[ $status == stopped ]]; then
      exit 0
    fi
    printf 'The run_apps.sh supervisor exited before reporting a clean stop (status=%s).\n' "$status" >&2
    exit 1
  fi

  sleep 1
done

printf 'Timed out waiting for KBE Apps to stop; use kill_apps.sh only as a last resort.\n' >&2
exit 1
