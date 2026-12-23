#!/bin/sh
# Whether the shaders the Switch generators name are where they look for
# them: neither can run in CI, which has no uam and no Mesa tree.
# Run from the tree root.
set -eu
bad=0
for gen in tools/gen_deko3d_shaders.sh tools/gen_nak_shaders.sh; do
   DIR=$(sed -n 's/^DIR=//p' "$gen")
   VK=$(sed -n 's/^VK=//p' "$gen")
   MUSIC=$(sed -n 's/^MUSIC=//p' "$gen")
   names=$(grep -oE '\$(DIR|VK|MUSIC)/[a-z0-9_]+\.(vert|frag|glsl)' "$gen")
   [ -n "$names" ] || { echo "$gen: names no shaders"; bad=1; }
   for n in $names; do
      case "$n" in
         \$DIR/*)   f="$DIR/${n#*/}" ;;
         \$MUSIC/*) f="$MUSIC/${n#*/}" ;;
         *)         f="$VK/${n#*/}" ;;
      esac
      [ -f "$f" ] || { echo "$gen: no $f"; bad=1; }
   done
done
[ $bad = 0 ] && echo "shader_gen_inputs_check: ok"
exit $bad
