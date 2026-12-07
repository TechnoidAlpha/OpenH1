#include "harness.h"

/* a lens-flare-only light whose lamp the tags light with a dynamic light on
the same function (object_lights.c's light_port_flare_lit_by_tags): the
Warthog's headlights' flares, which the enhanced dynamic lights lit as a
second, white light under a driven Warthog (#1856) */
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define TAG_STRING_LENGTH 31
#define LIGHT_DEFINITION_TAG 0x6C696768UL
#define SOUND_DEFINITION_TAG 0x6C736E64UL
typedef unsigned short word;
struct tag_block { long count; void *address; void *definition; };
#define TAG_BLOCK_GET_ELEMENT(block, index, type) (&((type *)(block)->address)[index])
#include "under_test_types.inc"
struct object_definition { struct { struct tag_block attachments; } object; };
struct point_light_definition { long flags; };
struct light_datum { long definition_index; short function_index; };
struct object_datum { long definition_index; };

static struct point_light_definition light_definitions[4];
static struct object_definition object_definitions[1];
#define object_definition_get(index) (&object_definitions[index])
#define light_definition_get(index) (&light_definitions[index])
#include "under_test.inc"

/* the lights: 0 the headlights' flare, 1 the headlights' dynamic spot, 2 the
taillights' flare, 3 another flare */
static struct object_attachment_definition attachments[MAXIMUM_NUMBER_OF_ATTACHMENTS_PER_OBJECT + 1];
static struct object_datum object = { 0 };

static void attach(short index, unsigned long group, long tag, short function_reference)
{
 memset(&attachments[index], 0, sizeof(attachments[index]));
 attachments[index].type.group_tag = group;
 attachments[index].type.index = tag;
 attachments[index].primary_scale_function_reference = function_reference;
}

/* the Warthog's attachments: the headlights' flare and spot on "A out", the
taillights' flare on "B out", the engine's sound on "C out" */
static void warthog(void)
{
 light_definitions[0].flags = 0;
 light_definitions[1].flags = (long)FLAG(_light_definition_dynamic_bit);
 light_definitions[2].flags = 0;
 light_definitions[3].flags = 0;
 attach(0, LIGHT_DEFINITION_TAG, 0, 1);
 attach(1, LIGHT_DEFINITION_TAG, 1, 1);
 attach(2, LIGHT_DEFINITION_TAG, 2, 2);
 attach(3, SOUND_DEFINITION_TAG, 1, 3);
 object_definitions[0].object.attachments.count = 4;
 object_definitions[0].object.attachments.address = attachments;
}

int main(int argc,char **argv)
{
 char const *case_name=argc==2?argv[1]:"";
 CASE("headlights") {
  struct light_datum flare = { 0, 0 };
  warthog();
  CHECK(light_port_flare_lit_by_tags(&flare, &object), "the headlights' flare lit beside the headlights' own light");
 }
 else CASE("taillights") {
  struct light_datum flare = { 2, 1 };
  warthog();
  CHECK(!light_port_flare_lit_by_tags(&flare, &object), "the taillights' flare, which has no light of its own, not lit");
 }
 else CASE("no-function") {
  /* (the Monitor's glows beside its light, both on no function) */
  struct light_datum flare = { 0, NONE };
  warthog();
  attachments[0].primary_scale_function_reference = 0;
  attachments[1].primary_scale_function_reference = 0;
  CHECK(!light_port_flare_lit_by_tags(&flare, &object), "a flare on no function taken for its object's light");
 }
 else CASE("flare-only") {
  /* (a Banshee's or a Ghost's lights: flares alone on one function) */
  struct light_datum flare = { 0, 0 };
  warthog();
  light_definitions[1].flags = 0;
  CHECK(!light_port_flare_lit_by_tags(&flare, &object), "a flare taken as lit by another flare");
 }
 else CASE("other-group") {
  /* (a sound on the function, with a light's index) */
  struct light_datum flare = { 0, 2 };
  warthog();
  CHECK(!light_port_flare_lit_by_tags(&flare, &object), "a sound taken for a light");
 }
 else CASE("past-the-attachments") {
  /* (an attachment past those an object makes) */
  struct light_datum flare = { 3, 4 };
  short index;
  warthog();
  for (index = 0; index < MAXIMUM_NUMBER_OF_ATTACHMENTS_PER_OBJECT; index++)
   attach(index, LIGHT_DEFINITION_TAG, 3, 5);
  attach(MAXIMUM_NUMBER_OF_ATTACHMENTS_PER_OBJECT, LIGHT_DEFINITION_TAG, 1, 5);
  object_definitions[0].object.attachments.count = MAXIMUM_NUMBER_OF_ATTACHMENTS_PER_OBJECT + 1;
  CHECK(!light_port_flare_lit_by_tags(&flare, &object), "an attachment the object never makes read");
 }
 else return 2;
 return 0;
}
