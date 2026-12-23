# shellcheck shell=sh
# Local unit tests shared by the Apple Silicon smoke and sanitizer runners.
# The including script supplies check_stage(name, extra source files...).
check_vp8_stages() {
  check_stage workspace src/core/workspace.c
  check_stage analyze src/vp8/analyze.c src/core/workspace.c
  check_stage convert
  check_stage gradient
  check_stage opacity src/vp8/opacity.c src/core/workspace.c
  check_stage vp8_writer
  check_stage vp8_symbols
  check_stage vp8_read src/core/workspace.c
  check_stage limits src/vp8/analyze.c src/vp8/convert.c src/vp8/read.c src/core/frame.c src/core/workspace.c
}

check_vp8l_stages() {
  check_stage vp8l_read src/vp8l/read.c src/core/workspace.c
  check_stage vp8l_write src/vp8l/read.c src/vp8l/write.c src/core/workspace.c
}
