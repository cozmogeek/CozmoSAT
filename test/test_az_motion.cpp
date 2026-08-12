#include <cmath>
#include <unity.h>

#include "az_motion.h"

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

void test_clamp_az_window() {
  TEST_ASSERT_FLOAT_WITHIN(0.01f, -270.0f, azClampUser(-300.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 270.0f, azClampUser(300.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.0f, azClampUser(0.0f));
}

void test_az_error_no_wrap() {
  TEST_ASSERT_FLOAT_WITHIN(0.01f, -12.0f, azErrorInWindow(170.0f, 182.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 40.0f, azErrorInWindow(20.0f, -20.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, -540.0f, azErrorInWindow(-270.0f, 270.0f));
}

void test_az_crosses_zero() {
  TEST_ASSERT_TRUE(azCrossesZero(-5.0f, 5.0f));
  TEST_ASSERT_TRUE(azCrossesZero(5.0f, -5.0f));
  TEST_ASSERT_TRUE(azCrossesZero(0.0f, 10.0f));
  TEST_ASSERT_FALSE(azCrossesZero(10.0f, 20.0f));
  TEST_ASSERT_FALSE(azCrossesZero(-20.0f, -5.0f));
}

void test_el_clamp() {
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.0f, elClampUser(-5.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 90.0f, elClampUser(100.0f));
}

void test_fold_az_window() {
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 42.0f, azFoldToUserWindow(-318.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, -160.0f, azFoldToUserWindow(-160.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 200.0f, azFoldToUserWindow(200.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, -270.0f, azFoldToUserWindow(-270.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, -60.0f, azFoldToUserWindow(300.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 60.0f, azFoldToUserWindow(-300.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 270.0f, azFoldToUserWindow(270.0f));
}

void test_az_travel_clip() {
  TEST_ASSERT_TRUE(azAtOrPastMin(-270.0f));
  TEST_ASSERT_TRUE(azAtOrPastMin(-318.0f));
  TEST_ASSERT_FALSE(azAtOrPastMin(-269.0f));
  TEST_ASSERT_TRUE(azAtOrPastMax(270.0f));
  TEST_ASSERT_FALSE(azAtOrPastMax(269.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, -70.0f, azClipRelative(-200.0f, -100.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.0f, azClipRelative(-300.0f, -10.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 50.0f, azClipRelative(-300.0f, 50.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.0f, azClipRelative(270.0f, 10.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, -20.0f, azClipRelative(270.0f, -20.0f));
}

int main(int argc, char** argv) {
  UNITY_BEGIN();
  RUN_TEST(test_clamp_az_window);
  RUN_TEST(test_az_error_no_wrap);
  RUN_TEST(test_az_crosses_zero);
  RUN_TEST(test_el_clamp);
  RUN_TEST(test_fold_az_window);
  RUN_TEST(test_az_travel_clip);
  return UNITY_END();
}
