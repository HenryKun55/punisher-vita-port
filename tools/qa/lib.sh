# Shared by the QA scripts (sourced): runs the game off the user's screen and
# drives it through PUN_INPUT_FILE, one action per line (see platform_common.c).
#   qa_start <build dir> <out dir>   start the game in the background
#   qa_wait_log <regex> <seconds>    wait for a log line (returns 1 on timeout)
#   qa_send <action>                 one scripted action (hex DIK tap, shot=, mark=, ...)
#   qa_key <hex DIK>; qa_shot <name> a key tap; a screenshot into the output dir
#   qa_quit                          "quit" input, waits for the exit (kills it after 20 s)
#   qa_finish                        contact sheet, frame-time summary
QA_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
QA_PY=${QA_PY:-$QA_ROOT/.venv/bin/python}
[ -x "$QA_PY" ] || QA_PY=python3

qa_start() {
    QA_BIN=$(cd "${1:-$QA_ROOT/build}" && pwd)/punisher
    QA_OUT=$2
    rm -rf "$QA_OUT"; mkdir -p "$QA_OUT"; QA_OUT=$(cd "$QA_OUT" && pwd)
    QA_GAME=$(cd "$QA_ROOT/gamedata/pc" && pwd -P)
    QA_LOG=$QA_OUT/run.log
    QA_IN=$QA_OUT/input.txt
    : > "$QA_IN"
    QA_T0=$(date +%s)
    # PUN_HIDDEN: background (default) = the window in the middle of the screen, to
    # watch, without taking focus or showing in the Dock; 1 = no window on screen
    # (QA_HIDDEN=1). PUN_NO_HOST_INPUT: the real keyboard is ignored.
    (cd "$QA_GAME" && PUN_HIDDEN=${QA_HIDDEN:-background} PUN_NO_HOST_INPUT=1 PUN_INPUT_FILE="$QA_IN" PUN_LOG="$QA_LOG" \
        exec "$QA_BIN" . > "$QA_OUT/stdout.txt" 2>&1) &
    QA_PID=$!
    trap 'kill $QA_PID 2>/dev/null' EXIT INT TERM
    echo "qa: game pid $QA_PID, output in $QA_OUT"
}

qa_alive() { kill -0 "$QA_PID" 2>/dev/null; }

qa_wait_log() {
    local re=$1 limit=$2 start=$SECONDS
    while [ $((SECONDS - start)) -lt "$limit" ]; do
        grep -Eq -- "$re" "$QA_LOG" 2>/dev/null && return 0
        qa_alive || { echo "qa: the game exited while waiting for '$re'"; return 2; }
        sleep 0.5
    done
    echo "qa: no '$re' in the log after ${limit}s"
    return 1
}

qa_send() { printf '%s\n' "$1" >> "$QA_IN"; }
qa_key() { qa_send "$1"; }
qa_shot() { qa_send "shot=$QA_OUT/$1"; }

qa_quit() {
    qa_send quit
    local i
    for i in $(seq 1 40); do qa_alive || break; sleep 0.5; done
    if qa_alive; then
        echo "qa: still running 20 s after quit: killed"
        kill "$QA_PID" 2>/dev/null; sleep 1; kill -9 "$QA_PID" 2>/dev/null
    fi
    wait "$QA_PID" 2>/dev/null
    trap - EXIT INT TERM
    echo "qa: run took $(( $(date +%s) - QA_T0 )) s"
}

qa_finish() {
    [ -f "$QA_GAME/pun_profile.txt" ] && mv "$QA_GAME"/pun_profile.txt "$QA_GAME"/pun_calls.txt "$QA_OUT/" 2>/dev/null
    "$QA_PY" "$QA_ROOT/tools/qa/contact_sheet.py" "$QA_OUT"
    grep -E "FATAL|missing import" "$QA_LOG" | head -5
    echo "frame times (ms; game = game thread Present to Present, render = render thread swap to swap):"
    local want=${1:-}
    if [ -n "$want" ]; then
        grep -E "frametime segment $want " "$QA_LOG" | sed 's/^\[[ 0-9.]*\] /  /; s/; /\n    /g; s/: game/:\n    game/'
    fi
    grep -E "frametime total" "$QA_LOG" | sed 's/^\[[ 0-9.]*\] /  /; s/; /\n    /g; s/: game/:\n    game/'
}
