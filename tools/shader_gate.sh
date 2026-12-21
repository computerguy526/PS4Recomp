#!/bin/bash
# Did play compile anything, or create a pipeline inside a frame? Reads a run's log (its stderr): the last "[gnm-gate]" line.
#   shader_gate.sh <log> [live compiles allowed, default 0] [in-frame pipeline creations allowed, default 0] [reason]
#   exit 0 PASS, 1 FAIL, 2 the log has no result
# In-frame creations (inframe_pipelines=: render + compute + tessellation/geometry/mesh pipelines a frame had to create;
# the warm-up makes them ahead, PS4_GNM_NO_PREBUILT=1 turns that off) must be 0 on the gate route. An allowance above 0
# needs a reason (4th argument, printed): "allowlist with reasons". A log from a build without the field is not judged on it.
set -u
LOG=${1:?log}; MAX=${2:-0}; INF=${3:-0}; WHY=${4:-}
[ -r "$LOG" ] || { echo "shader_gate: cannot read $LOG"; exit 2; }
if [ "$INF" -gt 0 ] && [ -z "$WHY" ]; then echo "shader_gate: an in-frame allowance of $INF needs a reason (4th argument)"; exit 2; fi
L=$(LC_ALL=C grep -a '^\[gnm-gate\] ' "$LOG" | tail -1)
live=$(printf '%s\n' "$L" | sed -nE 's/^\[gnm-gate\] live=([0-9]+) .*/\1/p')
[ -n "$live" ] || { echo "shader_gate: NO RESULT (no [gnm-gate] line: the run ended before its statistics)"; exit 2; }
inframe=$(printf '%s\n' "$L" | sed -nE 's/.* inframe_pipelines=([0-9]+) .*/\1/p')
[ "$live" -le "$MAX" ] && v=PASS || v=FAIL
f=""
if [ -n "$inframe" ] && [ "$inframe" -gt "$INF" ]; then v=FAIL; f=" in-frame pipelines $inframe > allowed $INF"; fi
echo "shader_gate: $v ${L#\[gnm-gate\] }" | sed "s/ verdict=[A-Z]*$/ allowed=$MAX inframe_allowed=$INF${WHY:+ ($WHY)}$f/"
[ $v = PASS ] && exit 0
LC_ALL=C grep -a '^\[gnm-live-key\] ' "$LOG" | sed -E 's/^\[gnm-live-key\] //; s/ [0-9a-f]{16}//g' | sort | uniq -c | sort -rn | head -20
exit 1
