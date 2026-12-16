#!/bin/sh
# Relink the shipping frontend with XMB's deterministic UI fixture.
set -eu
cd "$(dirname "$0")/../../.."
exec python3 samples/menu/rgui_media/build.py --driver xmb \
   --test-source samples/menu/xmb_usability/xmb_usability_test.c \
   --output samples/menu/xmb_usability/xmb_usability_test
