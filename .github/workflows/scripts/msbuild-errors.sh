#!/bin/sh
# Puts the errors MSBuild wrote to a file (-flp:errorsonly) on the run's
# page as one annotation: the page is read by anyone, the log only by who
# is signed in. An error is there once for each project that met it, and
# with the runner's paths before it.
#
#   msbuild-errors.sh errors.log "2022-UWP Release"
if [ ! -s "$1" ]; then
   echo "::error title=$2::the build failed and MSBuild named no error"
   exit 0
fi
# an annotation holds 4 KB
text=$(LC_ALL=C tr -d '\000-\010\013-\037\357\273\277' < "$1" \
   | sed -e 's/^ *[0-9]*>//; s/^ *//; s/ *\[[^][]*\.vcxproj[^][]*\] *$//' \
         -e 's/^[A-Za-z]:\\a\\[^\\]*\\[^\\]*\\//' \
   | grep -E '(error|LNK|MSB)' | awk '!seen[$0]++' | head -n 14 | cut -c1-260 \
   | head -c 3700 | sed 's/%/%25/g' \
   | awk '{ printf "%s%s", (NR > 1 ? "%0A" : ""), $0 }')
# not echo: a sh may read the paths' backslashes
printf '::error title=%s::%s\n' "$2" "${text:-$(head -c 600 "$1" | tr '\r\n' '  ')}"
