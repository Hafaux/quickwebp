/* SPDX-License-Identifier: Apache-2.0 */
#include "platform/x86/cpu_features.h"

extern int qw_test_body(void);

int main(void) {
  if (qw_detect_x86(QW_SSE41) < QW_TEST_LEVEL) return 77;
  return qw_test_body();
}
