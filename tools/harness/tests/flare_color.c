#include "harness.h"

/* the color a lens flare draws in at a light's color and scale
(rasterizer_lights.c's rasterizer_lens_flare_port_color), which the enhanced
dynamic lights light a lens-flare-only light in: the Banshee's cockpit light,
white in its tag, is drawn purple by its tinted flare (#1856) */
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
typedef unsigned short word;
typedef struct { real red, green, blue; } real_rgb_color;
typedef struct { real alpha, red, green, blue; } real_argb_color;
typedef struct { real i, j; } real_vector2d;
struct tag_block { long count; void *address; void *definition; };
#define TAG_BLOCK_GET_ELEMENT(block, index, type) (&((type *)(block)->address)[index])
#include "under_test_types.inc"
static struct lens_flare_definition flares[1];
#define lens_flare_definition_get(index) (&flares[index])
#include "under_test.inc"

static struct lens_flare_reflection reflections[2];

static void flare(int count)
{
 memset(reflections, 0, sizeof(reflections));
 flares[0].reflections.count = count;
 flares[0].reflections.address = reflections;
}

static int near(real a, real b) { return a - b < 1e-5f && b - a < 1e-5f; }

int main(int argc,char **argv)
{
 char const *case_name=argc==2?argv[1]:"";
 CASE("tinted") {
  /* (the Banshee's cockpit: white, its one reflection tinted purple) */
  real_rgb_color color = { 1.0f, 1.0f, 1.0f };
  flare(1);
  reflections[0].brightness_lower_bounds = reflections[0].brightness_upper_bounds = 1.0f;
  reflections[0].tint_color.alpha = 1.0f;
  reflections[0].tint_color.red = 0.75f; reflections[0].tint_color.green = 0.18f; reflections[0].tint_color.blue = 0.8f;
  rasterizer_lens_flare_port_color(0, 1.0f, &color);
  CHECK(near(color.red, 0.75f) && near(color.green, 0.18f) && near(color.blue, 0.8f), "lit %g %g %g, not the flare's purple",
   color.red, color.green, color.blue);
 }
 else CASE("tinted-dim") {
  /* (the tint at the light's strength: half on, half as bright) */
  real_rgb_color color = { 0.5f, 0.5f, 0.5f };
  flare(1);
  reflections[0].brightness_lower_bounds = reflections[0].brightness_upper_bounds = 1.0f;
  reflections[0].tint_color.red = 1.0f; reflections[0].tint_color.green = 0.5f;
  rasterizer_lens_flare_port_color(0, 0.5f, &color);
  CHECK(near(color.red, 0.5f) && near(color.green, 0.25f) && near(color.blue, 0.0f), "lit %g %g %g", color.red, color.green,
   color.blue);
 }
 else CASE("untinted") {
  /* (a Ghost's running lights: the flare in the light's own color) */
  real_rgb_color color = { 0.0f, 1.0f, 1.0f };
  flare(1);
  reflections[0].brightness_upper_bounds = 1.0f;
  rasterizer_lens_flare_port_color(0, 1.0f, &color);
  CHECK(color.red == 0.0f && color.green == 1.0f && color.blue == 1.0f, "an untinted flare's light changed");
 }
 else CASE("mixed") {
  /* (one reflection in the light's color, one tinted, mixed by how bright each draws) */
  real_rgb_color color = { 1.0f, 1.0f, 1.0f };
  flare(2);
  reflections[0].brightness_lower_bounds = reflections[0].brightness_upper_bounds = 0.25f;
  reflections[1].brightness_lower_bounds = reflections[1].brightness_upper_bounds = 0.75f;
  reflections[1].tint_color.blue = 1.0f;
  rasterizer_lens_flare_port_color(0, 1.0f, &color);
  CHECK(near(color.red, 0.25f) && near(color.green, 0.25f) && near(color.blue, 1.0f), "lit %g %g %g", color.red,
   color.green, color.blue);
 }
 else CASE("out") {
  /* (a flare that draws nothing at the scale: the color kept) */
  real_rgb_color color = { 1.0f, 1.0f, 1.0f };
  flare(1);
  reflections[0].brightness_upper_bounds = 1.0f;
  reflections[0].tint_color.red = 1.0f;
  rasterizer_lens_flare_port_color(0, 0.0f, &color);
  CHECK(color.red == 1.0f && color.green == 1.0f && color.blue == 1.0f, "the color of a flare drawn nowhere");
  rasterizer_lens_flare_port_color(NONE, 1.0f, &color);
  CHECK(color.green == 1.0f, "a light of no flare recolored");
 }
 else return 2;
 return 0;
}
