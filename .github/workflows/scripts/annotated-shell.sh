#!/bin/bash
# A job's shell, "bash -e" as the runner's own is, that puts what a
# failed step had to say on the run's page as an annotation: the page is
# read by anyone, the log only by who is signed in.
#
#   defaults:
#     run:
#       shell: bash .github/workflows/scripts/annotated-shell.sh {0}
#
# "shell: bash" is a bash with pipefail as well: "-o pipefail {0}" here.
# A step with a working-directory finds this script from there. MSYS2's is
# "msys2 .github/workflows/scripts/annotated-shell.sh -o pipefail {0}", and
# runs this script itself with both: they are the step's, not its own.
set +e +o pipefail
dir=$(mktemp -d)
log=$dir/log
mkfifo "$dir/out"
tee "$log" < "$dir/out" &
tee_pid=$!
bash -e "$@" > "$dir/out" 2>&1
rc=$?
# What the step left running (a wineserver, an Xvfb) still holds the pipe
# and must not hold the step: the log gets five seconds to end by itself.
for _ in $(seq 50); do
   kill -0 "$tee_pid" 2> /dev/null || break
   sleep 0.1
done
if [ "$rc" != 0 ]; then
   # The lines that name a fault, then how it ended. An annotation holds
   # 4 KB to be read in full; colours and other controls are dropped.
   text=$({ grep -nE 'error[: ]|Error [0-9]|FAIL|Assert|assert|undefined|not found|Sanitizer|signal|Traceback|Exception' "$log" \
               | grep -vE '^[0-9]+:(\+|clang|cc|gcc|ld) ' | head -12
            echo '...'
            tail -n 12 "$log"; } | LC_ALL=C tr -d '\000-\010\013-\037' | cut -c1-240 | head -c 3800)
   text=${text//'%'/%25}
   text=${text//$'\n'/%0A}
   echo "::error title=${GITHUB_JOB:-job}, exit $rc::$text"
fi
rm -rf "$dir"
exit "$rc"
