#!/usr/bin/env bash
# Starts, stops and crashes Backchannel servers listed in a cluster file.
# Each line of the file is one server, id:group:host:port, the same format as --server.
set -u

REPO="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$REPO/build/bin/server"
LOGS="$REPO/logs"
DATA="/tmp/$USER/backchannel"
BACKUPS="/tmp/$USER/backchannel-backups"  # outside DATA, so start and stop keep them
SERVER_FLAGS="${SERVER_FLAGS:-}"  # extra server flags, e.g. SERVER_FLAGS=--batch; set it for restart too
READY_TIMEOUT=5
STOP_TIMEOUT=2

usage() {
    echo "usage: $0 start|stop|status|args <cluster-file>" >&2
    echo "       $0 kill|restart|log <cluster-file> <id>" >&2
    echo "       $0 backup|restore <cluster-file> <name>" >&2
    echo "       $0 checksum <cluster-file>" >&2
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

backup_dir() { echo "$BACKUPS/$1/server-$2"; }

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
# The server's own host writes its log: a fresh start (>) clears it, a restart (>>) keeps the lines from
# before the crash. Clearing it from another host could miss the file, because of that host's NFS cache.
launch() {
    local id=$1 redirect=$2
    run_on "${HOSTS[$id]}" "mkdir -p '$DATA/server-$id' '$LOGS' && chmod 700 '$DATA' || exit 1
nohup '$BIN' --me $id --data-dir '$DATA/server-$id' $SERVER_FLAGS$ARGS $redirect '$LOGS/server-$id.log' 2>&1 < /dev/null &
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

wipe_data() {
    local host
    for host in $(hosts); do run_on "$host" "rm -rf '$DATA'"; done
}

stop_all() {
    local id
    for id in "${IDS[@]}"; do stop_one "$id"; done
    wipe_data
    echo "stopped ${#IDS[@]} servers"
}

# Stops every server like stop, but first saves all their data directories as one backup.
# The old backup of that name is deleted on every host first, so a failed backup leaves
# an incomplete set, which restore refuses, never a mix of two backups.
backup_all() {
    local name=$1 id host
    for id in "${IDS[@]}"; do stop_one "$id"; done
    for host in $(hosts); do run_on "$host" "rm -rf '$BACKUPS/$name'"; done
    for id in "${IDS[@]}"; do
        run_on "${HOSTS[$id]}" "mkdir -p '$BACKUPS/$name' && chmod 700 '$BACKUPS' &&
cp -a '$DATA/server-$id' '$(backup_dir "$name" "$id")'" || {
            echo "cannot back up server $id; backup $name is incomplete" >&2
            exit 1
        }
    done
    wipe_data
    echo "stopped ${#IDS[@]} servers; their data is saved as backup $name"
}

# A fresh start, or with a backup name, a start from that backup's data directories.
start_all() {
    local backup=${1:-} id failed=0
    [ -x "$BIN" ] || { echo "$BIN not found; run make" >&2; exit 1; }
    for id in "${IDS[@]}"; do
        if alive "$id"; then
            echo "server $id is already running; run stop first" >&2
            exit 1
        fi
        if [ -n "$backup" ] && ! run_on "${HOSTS[$id]}" "[ -d '$(backup_dir "$backup" "$id")' ]"; then
            echo "backup $backup has no data for server $id" >&2
            exit 1
        fi
    done
    wipe_data
    if [ -n "$backup" ]; then
        for id in "${IDS[@]}"; do
            run_on "${HOSTS[$id]}" "mkdir -p '$DATA' && chmod 700 '$DATA' &&
cp -a '$(backup_dir "$backup" "$id")' '$DATA/server-$id'" || {
                wipe_data
                echo "cannot restore server $id from backup $backup" >&2
                exit 1
            }
        done
    fi
    for id in "${IDS[@]}"; do launch "$id" '>' || failed=1; done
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

# One line per server: its id, then the CRC and size of its raft.log, or "missing".
checksum_all() {
    local id sum
    for id in "${IDS[@]}"; do
        sum=$(run_on "${HOSTS[$id]}" "cksum < '$DATA/server-$id/raft.log'" 2>/dev/null) || sum=missing
        echo "server $id $sum"
    done
}

require_name() {
    [ $# -ge 1 ] || usage
    [[ "$1" =~ ^[A-Za-z0-9_-]+$ ]] || { echo "bad backup name: $1" >&2; exit 2; }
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
    backup)
        require_name "${3:-}"
        backup_all "$3"
        ;;
    restore)
        require_name "${3:-}"
        start_all "$3"
        ;;
    checksum) checksum_all ;;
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
        launch "$3" '>>' && wait_ready "$3" || exit 1
        ;;
    log)
        # Read on the server's own host: another host's NFS cache can still hide a new file.
        require_id "${3:-}"
        run_on "${HOSTS[$3]}" "cat '$LOGS/server-$3.log'"
        ;;
    *) usage ;;
esac
