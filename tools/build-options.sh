#!/bin/bash

# Build the firmware with each feature option turned off on its own.
#
# An option nobody builds stops building: this keeps the off-switches honest.
# Used by .github/workflows/build_options.yml, and runs locally the same way:
#
#   tools/build-options.sh "-DPCB=X7"                 # every case
#   tools/build-options.sh "-DPCB=X10 -DPCBREV=TX16S" nolua noaudio
#
# Cases listed in KNOWN_FAILURES are built and reported but do not fail the
# run; a known failure that starts building does, so the list can only shrink.

set -u

TARGET_FLAGS="${1:?usage: $0 \"<cmake target flags>\" [case ...]}"
shift
ONLY=" $* "

: "${SRCDIR:=$(cd "$(dirname "$0")/.." && pwd)}"
: "${BUILD_ROOT:=build-options}"
: "${EXTRA_OPTIONS:=}"
: "${KNOWN_FAILURES:=}"

CASES="
nolua:-DLUA=NO -DLUA_MIXER=NO
noluamix:-DLUA_MIXER=NO
noaudio:-DAUDIO=NO
nogvars:-DGVARS=NO
nofm:-DFLIGHT_MODES=NO
noheli:-DHELI=NO
nomulti:-DMULTIMODULE=NO
nomultidsmp:-DMULTIMODULE=NO -DDSMP=NO
nocrsf:-DCROSSFIRE=NO
noghost:-DGHOST=NO
noppm:-DPPM=NO
nosbus:-DSBUS=NO
lite:-DLUA=NO -DLUA_MIXER=NO -DMULTIMODULE=NO -DDSMP=NO -DHELI=NO -DGHOST=NO
headless:-DGUI=NO -DLUA=NO -DLUA_MIXER=NO -DMULTIMODULE=NO -DDSMP=NO -DHELI=NO -DGHOST=NO
"

failed=0
ran=0
while IFS=: read -r name flags; do
  [ -z "$name" ] && continue
  [ "$ONLY" != "  " ] && [[ "$ONLY" != *" $name "* ]] && continue
  ran=$((ran+1))

  dir="$BUILD_ROOT/$name"
  mkdir -p "$dir"
  if cmake -S "$SRCDIR" -B "$dir" $TARGET_FLAGS $flags $EXTRA_OPTIONS > "$dir/configure.log" 2>&1 &&
     cmake --build "$dir" --target firmware > "$dir/build.log" 2>&1; then
    result="builds"
    bin="$(find "$dir" -name firmware.bin | head -1)"
    if [ -n "$bin" ]; then
      size="$(wc -c < "$bin" | tr -d ' ')"
    else
      # the build said yes and left no image: not a build
      result="FAILS"
      size="no firmware.bin"
    fi
  else
    result="FAILS"
    size="$(grep -cE ' error: |undefined reference' "$dir/build.log" 2>/dev/null) errors"
  fi

  known=0
  [[ " $KNOWN_FAILURES " == *" $name "* ]] && known=1
  if [ "$result" = "FAILS" ] && [ $known = 0 ]; then
    failed=1
    grep -hE ' error: |undefined reference|CMake Error' "$dir/configure.log" "$dir/build.log" 2>/dev/null | head -5
  elif [ "$result" = "builds" ] && [ $known = 1 ]; then
    failed=1
    result="builds (remove it from KNOWN_FAILURES)"
  elif [ $known = 1 ]; then
    result="fails as expected"
  fi
  printf '%-12s %-40s %s\n' "$name" "$result" "$size"
done <<< "$CASES"

# a case name that matches nothing (a typo) is not a run that passed
if [ $ran = 0 ]; then
  echo "no such case:$ONLY" >&2
  exit 2
fi

exit $failed
