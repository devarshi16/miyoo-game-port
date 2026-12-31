#!/bin/sh
# Runs a test on a Miyoo Mini and always puts the device back. Copy it to the device and run it there:
#
#   ssh root@miyoo 'cat > /tmp/device_run.sh' < scripts/device_run.sh
#   ssh root@miyoo 'sh /tmp/device_run.sh start 1500 /tmp/mytest ./bench.sh --frames 300'
#   ssh root@miyoo 'sh /tmp/device_run.sh result /tmp/mytest'
#
#   start  CLOCK DIR COMMAND...   detached, so a dropped connection can't skip the clean-up
#   run    CLOCK DIR COMMAND...   the same in the foreground
#   result DIR                    prints the log; exit code 0 = finished well, 1 = failed, 2 = still running
#
# CLOCK is MHz for Onion's cpuclock, or "stock" to leave it alone. DIR is your test folder: use /tmp or a
# folder of its own on the card, with its own saves, never the installed game. DIR gets run.log and run.done.
#
# It pauses MainUI (never kills it), saves the visible screen, clock limits and governor, runs COMMAND in DIR,
# and restores everything on exit, error or signal. A kill -9 or power cut can't be cleaned up: power-cycle then.
set -u
MIYOO_ROOT="${MIYOO_ROOT:-}" # tests only: a fake device tree
FREQ="$MIYOO_ROOT/sys/devices/system/cpu/cpu0/cpufreq"
FB="$MIYOO_ROOT/dev/fb0"
CPUCLOCK="$MIYOO_ROOT/mnt/SDCARD/.tmp_update/bin/cpuclock"

usage() { sed -n '2,/^set -u/{/^#/s/^# \{0,1\}//p;}' "$0"; exit 64; }

restore() {
    code=$?
    trap - EXIT HUP INT TERM
    [ -n "$child" ] && kill "$child" 2>/dev/null && sleep 1
    if [ -n "$gov" ]; then
        # cpuclock leaves the "userspace" governor and its own limits behind. Lower the clock through it first,
        # or the old maximum can be refused for being below the current minimum.
        "$CPUCLOCK" $((max / 1000)) >/dev/null 2>&1
        echo "$max" > "$FREQ/scaling_max_freq"
        echo "$min" > "$FREQ/scaling_min_freq"
        echo "$gov" > "$FREQ/scaling_governor"
        echo "clock restored: $(cat "$FREQ/scaling_governor") $(cat "$FREQ/scaling_min_freq")-$(cat "$FREQ/scaling_max_freq")"
    fi
    if [ -s "$DIR/screen.save" ]; then cat "$DIR/screen.save" > "$FB"; fi
    rm -f "$DIR/screen.save"
    [ -z "$paused" ] || { killall -CONT MainUI && echo "MainUI resumed"; }
    exit "$code"
}

run() {
    clock=$1 DIR=$2; shift 2
    case "$clock" in stock) ;; ''|*[!0-9]*) usage ;; esac
    cd "$DIR" || exit 1
    DIR=$(pwd)
    child='' gov='' paused=''
    for other in retroarch drastic; do
        if pidof "$other" >/dev/null; then echo "busy: $other is running" >&2; exit 3; fi
    done
    if [ "$clock" != stock ]; then
        [ -x "$CPUCLOCK" ] || { echo "no cpuclock at $CPUCLOCK; use stock" >&2; exit 1; }
        max=$(cat "$FREQ/scaling_max_freq") && min=$(cat "$FREQ/scaling_min_freq") || exit 1
    fi
    trap restore EXIT
    trap 'exit 130' HUP INT TERM
    if pidof MainUI >/dev/null; then paused=1; killall -STOP MainUI; fi
    cat "$FB" > "$DIR/screen.save" 2>/dev/null || rm -f "$DIR/screen.save"
    if [ "$clock" != stock ]; then
        gov=$(cat "$FREQ/scaling_governor")
        "$CPUCLOCK" "$clock" >/dev/null || { echo "cpuclock $clock failed" >&2; exit 1; }
    fi
    # Ask cpuclock: scaling_cur_freq never shows more than 1200 MHz, even when overclocked.
    echo "running at $("$CPUCLOCK" 2>/dev/null || echo '?') MHz: $*"
    "$@" &
    child=$!
    wait "$child"; code=$?
    child=''
    return "$code"
}

[ $# -ge 2 ] || usage
mode=$1; shift
case "$mode" in
    run)
        [ $# -ge 3 ] || usage
        run "$@"
        exit $? ;;
    start)
        [ $# -ge 3 ] || usage
        dir=$(CDPATH='' cd -- "$2" && pwd) || exit 1
        if [ -f "$dir/run.log" ] && [ ! -f "$dir/run.done" ]; then echo "a run in $dir hasn't finished (or was killed: delete run.log)" >&2; exit 3; fi
        rm -f "$dir/run.done"; : > "$dir/run.log"
        self=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)/$(basename -- "$0")
        # setsid: the run survives the end of the SSH session.
        setsid sh -c 'd=$1; s=$2; shift 2; sh "$s" run "$@" > "$d/run.log" 2>&1; echo $? > "$d/run.done"' \
            device_run "$dir" "$self" "$@" </dev/null >/dev/null 2>&1 &
        echo "started; read it with: sh $self result $dir" ;;
    result)
        [ -f "$1/run.log" ] || { echo "no run in $1" >&2; exit 1; }
        cat "$1/run.log"
        [ -f "$1/run.done" ] || { echo "STILL RUNNING"; exit 2; }
        [ "$(cat "$1/run.done")" = 0 ] || { echo "FAILED with exit code $(cat "$1/run.done")"; exit 1; } ;;
    *) usage ;;
esac
