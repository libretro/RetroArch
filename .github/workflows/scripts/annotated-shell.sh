#!/bin/bash
# A job's shell, "bash -e" as the runner's own is, that puts what a
# failed step had to say on the run's page as an annotation: the page is
# read by anyone, the log only by who is signed in.
#
#   defaults:
#     run:
#       shell: bash .github/workflows/scripts/annotated-shell.sh {0}
log=$(mktemp)
bash -e "$1" 2>&1 | tee "$log"
rc=${PIPESTATUS[0]}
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
rm -f "$log"
exit "$rc"
