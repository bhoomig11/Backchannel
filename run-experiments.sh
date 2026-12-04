#!/usr/bin/env bash
# Deploys Backchannel on the machines in experiments/hosts.conf and reruns the experiments of
# the report. For each experiment it runs the driver, the analysis and the report.
#
#   ./run-experiments.sh [--full] [--out DIR] all | exp1 ... exp6
#
# Quick mode (the default) runs every variant once, and Experiment 5 at 1, 4, 16 and 64
# clients. --full runs 5 runs of each and Experiment 5 at 1, 2, 4, ..., 128 clients, as in our
# report. Results go to reruns/ (or DIR), with the same layout as experiments/. Run it on a
# machine that is not in SERVERS; that machine also runs the clients.
set -u

REPO="$(cd "$(dirname "$0")" && pwd)"
HOSTS_FILE="${HOSTS_FILE:-$REPO/experiments/hosts.conf}"
CLUSTERS="$REPO/build/clusters"
VENV="$REPO/.venv"
OUT="$REPO/reruns"
MODE=quick
ALL=(exp1 exp2 exp3 exp4 exp5 exp6)
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new)

usage() {
    echo "usage: $0 [--full] [--out DIR] all | exp1 ... exp6" >&2
    exit 2
}

say() { printf '\n== %s\n' "$*"; }
fail() { echo "error: $*" >&2; exit 1; }

EXPS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --full) MODE=full ;;
        --out) [ $# -ge 2 ] || usage; OUT="$2"; shift ;;
        all) EXPS=("${ALL[@]}") ;;
        exp[1-6]) EXPS+=("$1") ;;
        *) usage ;;
    esac
    shift
done
[ ${#EXPS[@]} -gt 0 ] || usage
mkdir -p "$OUT" || fail "cannot create $OUT"
OUT="$(cd "$OUT" && pwd)"
[ "$OUT" != "$REPO/experiments" ] || fail "--out must not be experiments/: it holds the data of our report"

if [ "$MODE" = full ]; then
    RUNS=5; SWEEP=1,2,4,8,16,32,64,128
else
    RUNS=1; SWEEP=1,4,16,64
fi
needs() { case " ${EXPS[*]} " in *" $1 "*) return 0 ;; esac; return 1; }

# hosts.conf sets SERVERS, CLIENTS and PORT_BASE.
[ -f "$HOSTS_FILE" ] || fail "no $HOSTS_FILE"
SERVERS=""; CLIENTS=""; PORT_BASE=17000
# shellcheck source=/dev/null
. "$HOSTS_FILE"
# shellcheck disable=SC2206
SERVER_LIST=($SERVERS)
# shellcheck disable=SC2206
CLIENT_LIST=($CLIENTS)
GROUPS_NEEDED=1
needs exp5 && GROUPS_NEEDED=3
SERVERS_NEEDED=$((GROUPS_NEEDED * 3))
[ ${#SERVER_LIST[@]} -ge $SERVERS_NEEDED ] ||
    fail "hosts.conf lists ${#SERVER_LIST[@]} servers; these experiments need $SERVERS_NEEDED"
# Experiment 5 runs at most 32 clients on each machine: this one, then the CLIENTS.
CLIENTS_NEEDED=0
if needs exp5; then
    if [ "$MODE" = full ]; then CLIENTS_NEEDED=3; else CLIENTS_NEEDED=1; fi
fi
[ ${#CLIENT_LIST[@]} -ge $CLIENTS_NEEDED ] ||
    fail "hosts.conf lists ${#CLIENT_LIST[@]} client machines; Experiment 5 needs $CLIENTS_NEEDED"

say "1. Check"
command -v python3 > /dev/null || fail "python3 not found"
python3 -c 'import sys; sys.exit(sys.version_info < (3, 6))' || fail "python3 is older than 3.6"
ME_LONG="$(hostname)"; ME="$(hostname -s)"
for host in "${SERVER_LIST[@]:0:$SERVERS_NEEDED}"; do
    case "$host" in
        "$ME" | "$ME_LONG" | "${ME}."*) fail "this machine ($ME) is in SERVERS; run the script on another machine" ;;
    esac
done
HOSTS_TO_CHECK=("${SERVER_LIST[@]:0:$SERVERS_NEEDED}" "${CLIENT_LIST[@]:0:$CLIENTS_NEEDED}")
bad=0
for host in "${HOSTS_TO_CHECK[@]}"; do
    case "$host" in 127.0.0.1 | localhost) continue ;; esac
    if "${SSH[@]}" "$host" true < /dev/null > /dev/null 2>&1; then
        echo "  ssh $host: ok"
    else
        echo "  ssh $host: FAILED (set up passwordless ssh, or replace the host in hosts.conf)"
        bad=1
    fi
done
for i in $(seq 0 $((SERVERS_NEEDED - 1))); do
    host="${SERVER_LIST[$i]}"; port=$((PORT_BASE + i))
    if timeout 2 bash -c "exec 3<>/dev/tcp/$host/$port" 2> /dev/null; then
        echo "  port $host:$port: IN USE (stop that server, or change PORT_BASE in hosts.conf)"
        bad=1
    fi
done
[ $bad -eq 0 ] || fail "a check failed; fix it in $HOSTS_FILE and run again"
echo "  ports $PORT_BASE-$((PORT_BASE + SERVERS_NEEDED - 1)): free"

say "2. Build"
make -C "$REPO" || fail "make failed"

say "3. Setup"
mkdir -p "$CLUSTERS"
for g in 1 2 3; do
    [ $((g * 3)) -le ${#SERVER_LIST[@]} ] || continue
    {
        echo "# $g group(s), written by run-experiments.sh from experiments/hosts.conf"
        for i in $(seq 0 $((g * 3 - 1))); do
            echo "$i:$((i / 3)):${SERVER_LIST[$i]}:$((PORT_BASE + i))"
        done
    } > "$CLUSTERS/g$g.txt"
done
echo "  cluster files: $CLUSTERS/g1.txt ..."
REPORT_PY=python3
if [ -x "$VENV/bin/python" ] && "$VENV/bin/python" -c 'import matplotlib' 2> /dev/null; then
    REPORT_PY="$VENV/bin/python"
    echo "  python venv: $VENV (ready)"
else
    echo "  python venv: installing matplotlib into $VENV (about 1 minute, once)"
    rm -rf "$VENV"
    # requirements.txt fixes the versions for Khoury's Python 3.6, whose pip 9 cannot read
    # newer wheels. A newer Python takes the current matplotlib.
    if python3 -c 'import sys; sys.exit(sys.version_info[:2] != (3, 6))'; then
        PACKAGES=(-r "$REPO/requirements.txt"); PIP='pip<22'
    else
        PACKAGES=(matplotlib); PIP=pip
    fi
    if python3 -m venv "$VENV" &&
        "$VENV/bin/pip" install -q --upgrade "$PIP" &&
        "$VENV/bin/pip" install -q "${PACKAGES[@]}"; then
        REPORT_PY="$VENV/bin/python"
    else
        echo "  WARNING: the venv setup failed. The experiments still run and write summary.txt"
        echo "  and the CSV files, but no report.pdf (see README, Troubleshooting)."
    fi
fi

cleanup() {
    for g in 3 2 1; do
        if [ -f "$CLUSTERS/g$g.txt" ]; then
            "$REPO/scripts/cluster.sh" stop "$CLUSTERS/g$g.txt" > /dev/null 2>&1
            break
        fi
    done
}
trap cleanup EXIT
trap 'exit 130' INT TERM

say "4. Run ($MODE mode, $RUNS run(s) of each variant, results in $OUT)"
CLIENT_HOSTS="$(IFS=,; echo "${CLIENT_LIST[*]:0:$CLIENTS_NEEDED}")"
DRIVER=(python3 "$REPO/scripts/experiment.py")
for exp in "${EXPS[@]}"; do
    say "$exp"
    start=$(date +%s)
    rm -rf "${OUT:?}/$exp"
    case "$exp" in
        exp5)
            for g in 1 2 3; do
                "${DRIVER[@]}" exp5 --cluster "$CLUSTERS/g$g.txt" --runs $RUNS --clients $SWEEP \
                    --client-hosts "$CLIENT_HOSTS" --out "$OUT"
            done ;;
        *)
            "${DRIVER[@]}" "$exp" --cluster "$CLUSTERS/g1.txt" --runs $RUNS --out "$OUT" ;;
    esac
    python3 "$REPO/scripts/analyze.py" "$exp" --dir "$OUT/$exp" > "$OUT/$exp/analyze.log" 2>&1
    "$REPORT_PY" "$REPO/scripts/report.py" "$exp" --dir "$OUT" > /dev/null
    cat "$OUT/$exp/summary.txt"
    took=$(($(date +%s) - start))
    echo "($exp took $((took / 60)) min $((took % 60)) s; analysis output in $OUT/$exp/analyze.log)"
done

say "5. Summary"
cat "$OUT/summary.txt"
echo
echo "Results: $OUT. Copy the report.pdf files to a laptop to see the graphs."
