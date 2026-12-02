#!/usr/bin/env bash
# Starts, stops and crashes Backchannel servers listed in a cluster file.
# Each line of the file is one server, id:group:host:port, the same format as --server.
set -u

REPO="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$REPO/build/bin/server"
LOGS="$REPO/logs"
DATA="/tmp/$USER/backchannel"
SERVER_FLAGS="${SERVER_FLAGS:-}"  # extra server flags, e.g. SERVER_FLAGS=--batch; set it for restart too
READY_TIMEOUT=5
STOP_TIMEOUT=2

usage() {
    echo "usage: $0 start|stop|status|args <cluster-file>" >&2
    echo "       $0 kill|restart <cluster-file> <id>" >&2
    exit 2
}

[ $# -ge 2 ] || usage
CMD=$1
FILE=$2
[ -f "$FILE" ] || { echo "no such cluster file: $FILE" >&2; exit 2; }

IDS=()
GRPS=()
HOSTS=()
PORTS=()
ARGS=""
while IFS= read -r line || [ -n "$line" ]; do
    line="${line%%#*}"
    line="$(printf '%s' "$line" | tr -d '[:space:]')"
    [ -n "$line" ] || continue
    IFS=: read -r id group host port <<< "$line"
    IDS+=("$id")
    GRPS[$id]=$group
    HOSTS[$id]=$host
    PORTS[$id]=$port
    ARGS="$ARGS --server $line"
done < "$FILE"
[ ${#IDS[@]} -gt 0 ] || { echo "no servers in $FILE" >&2; exit 2; }

is_local() {
    case "$1" in
        127.0.0.1 | localhost | "$(hostname)" | "$(hostname -s)") return 0 ;;
    esac
    return 1
}

run_on() {
    if is_local "$1"; then
        bash -c "$2"
    else
        ssh -o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new "$1" "$2"
    fi
}

pidfile() { echo "$DATA/server-$1.pid"; }

alive() {
    run_on "${HOSTS[$1]}" "kill -0 \$(cat '$(pidfile "$1")' 2>/dev/null) 2>/dev/null"
}

probe() {
    local connect="exec 3<>/dev/tcp/$1/$2"
    if command -v timeout > /dev/null; then
        timeout 1 bash -c "$connect" 2>/dev/null
    else
        bash -c "$connect" 2>/dev/null
    fi
}

hosts() { printf '%s\n' "${HOSTS[@]}" | sort -u; }

# A background job's $! must be the server itself, so the launch is its own command, not part of an && chain.
launch() {
    local id=$1
    run_on "${HOSTS[$id]}" "mkdir -p '$DATA/server-$id' '$LOGS' && chmod 700 '$DATA' || exit 1
nohup '$BIN' --me $id --data-dir '$DATA/server-$id' $SERVER_FLAGS$ARGS > '$LOGS/server-$id.log' 2>&1 < /dev/null &
echo \$! > '$(pidfile "$id")'"
}

wait_ready() {
    local id=$1
    local deadline=$((SECONDS + READY_TIMEOUT))
    while [ $SECONDS -lt $deadline ]; do
        alive "$id" || break
        if probe "${HOSTS[$id]}" "${PORTS[$id]}"; then
            echo "server $id up (group ${GRPS[$id]}, ${HOSTS[$id]}:${PORTS[$id]})"
            return 0
        fi
        sleep 0.2
    done
    echo "server $id failed to start; end of $LOGS/server-$id.log:" >&2
    run_on "${HOSTS[$id]}" "tail -n 5 '$LOGS/server-$id.log'" >&2
    return 1
}

stop_one() {
    local f
    f="$(pidfile "$1")"
    run_on "${HOSTS[$1]}" "p=\$(cat '$f' 2>/dev/null) || exit 0
kill \$p 2>/dev/null
for i in \$(seq $((STOP_TIMEOUT * 10))); do kill -0 \$p 2>/dev/null || break; sleep 0.1; done
kill -9 \$p 2>/dev/null
rm -f '$f'"
}

stop_all() {
    local id host
    for id in "${IDS[@]}"; do stop_one "$id"; done
    for host in $(hosts); do run_on "$host" "rm -rf '$DATA'"; done
    echo "stopped ${#IDS[@]} servers"
}

start_all() {
    local id host failed=0
    [ -x "$BIN" ] || { echo "$BIN not found; run make" >&2; exit 1; }
    for id in "${IDS[@]}"; do
        if alive "$id"; then
            echo "server $id is already running; run stop first" >&2
            exit 1
        fi
    done
    for host in $(hosts); do run_on "$host" "rm -rf '$DATA'"; done
    for id in "${IDS[@]}"; do launch "$id" || failed=1; done
    for id in "${IDS[@]}"; do wait_ready "$id" || failed=1; done
    if [ $failed -ne 0 ]; then
        stop_all > /dev/null
        echo "start failed; all servers stopped" >&2
        exit 1
    fi
}

status_all() {
    local id state
    for id in "${IDS[@]}"; do
        if ! alive "$id"; then
            state=down
        elif probe "${HOSTS[$id]}" "${PORTS[$id]}"; then
            state=up
        else
            state="running, not accepting"
        fi
        echo "server $id (group ${GRPS[$id]}, ${HOSTS[$id]}:${PORTS[$id]}): $state"
    done
}

require_id() {
    [ $# -ge 1 ] || usage
    [[ "$1" =~ ^[0-9]+$ ]] && [ -n "${HOSTS[$1]:-}" ] || { echo "server $1 is not in $FILE" >&2; exit 2; }
}

case "$CMD" in
    start) start_all ;;
    stop) stop_all ;;
    status) status_all ;;
    args) echo "${ARGS# }" ;;
    kill)
        require_id "${3:-}"
        alive "$3" || { echo "server $3 is not running" >&2; exit 1; }
        run_on "${HOSTS[$3]}" "kill -9 \$(cat '$(pidfile "$3")') && rm -f '$(pidfile "$3")'"
        echo "server $3 killed"
        ;;
    restart)
        require_id "${3:-}"
        if alive "$3"; then
            echo "server $3 is already running" >&2
            exit 1
        fi
        launch "$3" && wait_ready "$3" || exit 1
        ;;
    *) usage ;;
esac
