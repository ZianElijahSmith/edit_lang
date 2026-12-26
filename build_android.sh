#!/usr/bin/env bash
# Builds edit_lang and melbox on an Android phone, in Termux (no root needed), tests them, and puts
# both on the PATH. Run it from Termux, in the edit_lang folder:
#
#   bash build_android.sh              build, test, and put edit_lang and melbox on the PATH
#   bash build_android.sh --no-tests   skip the tests (faster)
#   bash build_android.sh --no-path    don't touch the PATH
#
# Getting the code onto the phone: in Termux, `pkg install git` and
# `git clone https://github.com/ZianElijahSmith/edit_lang ~/edit_lang`, or copy the folder in.
# It must live in Termux's own home (~), not in Download: Android won't run programs from there.
set -u

tests=yes
path=yes
for option in "$@"; do
  case "$option" in
    --no-tests) tests=no ;;
    --no-path)  path=no ;;
    -h|--help)  sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "build_android.sh: unknown option '$option' (--help lists them)"; exit 64 ;;
  esac
done

stop() { echo; echo "!! $*"; exit 1; }

here=$(cd "$(dirname "$0")" && pwd)
cd "$here" || stop "can't go into $here"
[ -f src/edit.h ] && [ -f Makefile ] || stop "run this from the edit_lang folder (src/edit.h and Makefile weren't found here)"

# Android, in Termux, on a 64-bit ARM CPU?
if [ ! -e /system/bin/linker64 ] || [ -z "${PREFIX:-}" ]; then
  stop "this is for Android in Termux. On other Linux machines, run: make && make test"
fi
case "$(uname -m)" in
  aarch64) ;;
  *) stop "this phone's CPU is $(uname -m); edit_lang makes ARM64 machine code (aarch64) on phones" ;;
esac
case "$here" in
  /storage/*|/sdcard/*|/mnt/*|*/storage/shared/*|*/storage/downloads/*)
    stop "Android won't run programs from shared storage ($here). Copy the folder into Termux's home first:
   cp -r \"$here\" ~/edit_lang && cd ~/edit_lang && bash build_android.sh" ;;
esac
echo "== Android $(getprop ro.build.version.release 2>/dev/null) (API $(getprop ro.build.version.sdk 2>/dev/null)), kernel $(uname -r)"

# Tools: clang and make to build; readelf (binutils) and python are only for two groups of tests.
missing=
for tool in clang make; do command -v "$tool" >/dev/null 2>&1 || missing="$missing $tool"; done
if [ -n "$missing" ]; then
  echo "== Installing:$missing"
  pkg install -y $missing || stop "pkg install$missing failed (try: pkg update, then run this again)"
fi
if [ "$tests" = yes ]; then
  command -v readelf >/dev/null 2>&1 || echo "(no readelf: one test will be skipped; pkg install binutils adds it)"
  command -v python3 >/dev/null 2>&1 || echo "(no python: melbox's device and --ask tests will be skipped; pkg install python adds them)"
  command -v openssl >/dev/null 2>&1 || echo "(no openssl: the https test will be skipped; pkg install openssl openssl-tool adds it)"
fi

echo "== Building (make picks the ARM64 backend and builds melbox)"
make || stop "the build failed (see above)"
answer=$(./edit_lang -e 'print(6 * 7)' 2>&1)
[ "$answer" = 42 ] || stop "edit_lang was built but doesn't run right (6 * 7 gave: $answer)"
echo "edit_lang runs: 6 * 7 = $answer"

result=0
if [ "$tests" = yes ]; then
  echo "== edit tests"
  bash tests/run_tests.sh || result=1
  echo "== melbox tests"
  bash sandbox/tests/run_tests.sh || result=1
  [ $result = 0 ] || echo "!! some tests failed (see above); edit_lang still built"
fi

if [ "$path" = yes ]; then
  ln -sf "$here/edit_lang" "$PREFIX/bin/edit_lang" && ln -sf "$here/sandbox/melbox" "$PREFIX/bin/melbox" \
    && echo "== edit_lang and melbox are on the PATH (links in $PREFIX/bin)"
fi

echo
echo "Done. Try:  edit_lang                       (the prompt; :help lists commands)"
echo "            edit_lang 05_self_rewrite.edit   (an example)"
echo "            melbox run 02_lists_by_hand.edit (the sandbox)"
exit $result
