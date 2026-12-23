# shellcheck shell=sh
# Prefer the standalone Apple Command Line Tools when already installed.
# An explicitly selected toolchain always wins.
if [ -z "${DEVELOPER_DIR:-}" ] && [ -x /Library/Developer/CommandLineTools/usr/bin/clang ]; then
  export DEVELOPER_DIR=/Library/Developer/CommandLineTools
fi
