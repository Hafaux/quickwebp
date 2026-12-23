# Local unit tests shared by the Apple Silicon smoke and sanitizer runners.
# The including script supplies check_stage(name, extra source files...).
check_vp8_stages() {
  check_stage analyze vp8/analyze.c native/mem.c
  check_stage convert
  check_stage gradient
  check_stage opacity vp8/opacity.c native/mem.c
  check_stage vp8_writer
  check_stage vp8_symbols
  check_stage vp8_read vp8/read.c native/mem.c
  check_stage limits vp8/analyze.c vp8/convert.c vp8/read.c native/frame.c native/mem.c
}

check_vp8l_stages() {
  check_stage vp8l_read vp8l/read.c native/mem.c
  check_stage vp8l_write vp8l/read.c vp8l/write.c native/mem.c
}
