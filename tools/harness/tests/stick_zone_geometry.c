/* stick_zone_geometry.inc: Stick Test's display-only geometry. */
#include "harness.h"
#include <math.h>
#include "under_test.inc"
static int near(double a, double b) { return fabs(a - b) < 0.001; }
static void rim_circle(struct stick_zone_rim *rim, long x, long y) { stick_zone_rim_add(rim, x, 0L); stick_zone_rim_add(rim, -x, 0L); stick_zone_rim_add(rim, 0L, y); stick_zone_rim_add(rim, 0L, -y); }
int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	struct stick_zone_axis_bars bars;
	struct stick_zone_rim rim;
	CASE("bars") { stick_zone_axis_bars(16384L, 16384L, 20.0, &bars); CHECK(near(bars.x_start, 0) && near(bars.x_end, 10.0003) && near(bars.y_start, -10.0003) && near(bars.y_end, 0), "signs"); stick_zone_axis_bars(-40000L, -40000L, 20.0, &bars); CHECK(near(bars.x_start, -20) && near(bars.x_end, 0) && near(bars.y_start, 0) && near(bars.y_end, 20), "clamp"); return 0; }
	CASE("marks") { CHECK(near(stick_zone_drift_mark(-1L, 40), 0) && near(stick_zone_drift_mark(40000L, 40), 40), "drift"); return 0; }
	CASE("rim") { stick_zone_rim_clear(&rim); stick_zone_rim_add(&rim, 100L, 100L); CHECK(!rim.have_sample && rim.min_x == 0L && rim.max_y == 0L, "inner reading ignored"); CHECK(stick_zone_rim_center_error(&rim) == -1.0, "not enough"); rim_circle(&rim, 32767L, 32767L); CHECK(near(stick_zone_rim_center_error(&rim), 0), "centered"); stick_zone_rim_clear(&rim); stick_zone_rim_add(&rim, 32767L, 0L); stick_zone_rim_add(&rim, -30767L, 0L); stick_zone_rim_add(&rim, 1000L, 32767L); stick_zone_rim_add(&rim, 1000L, -30767L); CHECK(near(stick_zone_rim_center_error(&rim), 3.0519), "offset"); return 0; }
	CASE("bands") { CHECK(stick_zone_rim_band(2.99) == 0 && stick_zone_rim_band(3.0) == 1 && stick_zone_rim_band(4.99) == 1 && stick_zone_rim_band(5.0) == 2 && stick_zone_rim_band(-1.0) == -1, "bands"); return 0; }
	return 2;
}
