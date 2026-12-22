#!/bin/bash
# The intro movie, off the user's screen: screenshots at 3, 10 and 20 s, the mixed
# sound in <out>/mix.wav (PUN_WAV_DUMP), then the profile screen and the Bink lines
# of the log (BinkOpen/BinkClose statistics: stalls, copy time, dropped frames).
# With "mission" as third argument it goes on to the briefing panel movie and the
# first mission's cutscene (same path as to_mission.sh).
# usage: tools/qa/movies.sh [build dir] [output dir] [mission]
set -u
. "$(dirname "$0")/lib.sh"
OUT=${2:-$QA_ROOT/build/qa_movies}
export PUN_WAV_DUMP="$(mkdir -p "$OUT" && cd "$OUT" && pwd)/mix.wav"
qa_start "${1:-$QA_ROOT/build}" "$OUT"
export -n PUN_WAV_DUMP
qa_wait_log "BinkOpen" 30 || { [ $? = 2 ] && exit 1; }
for t in 3 10 20; do
    sleep $((t - ${prev:-0})); prev=$t
    qa_shot "intro_${t}s"
done
qa_wait_log "str_interface\.bpc" 60 || { [ $? = 2 ] && exit 1; }
sleep 3
qa_send "mark=menu"
qa_shot profiles
sleep 2
qa_send "mark=end"
if [ "${3:-}" = mission ]; then
    STEPS=(CD 1C 1C 1C 1C 1C)
    NAMES=(profile_selected apartment war_zone briefing start_mission cutscene)
    for i in "${!STEPS[@]}"; do
        qa_key "${STEPS[$i]}"
        sleep 2
        qa_shot "$(printf '%02d' $((i + 1)))_${NAMES[$i]}_a"
        sleep 2
        qa_shot "$(printf '%02d' $((i + 1)))_${NAMES[$i]}_b"
        qa_alive || { echo "qa: the game exited"; qa_finish; exit 1; }
    done
    sleep 6
    qa_shot 07_after
fi
qa_quit
grep -E "Bink|audio device" "$QA_LOG" | sed 's/^/  /'
qa_finish menu
