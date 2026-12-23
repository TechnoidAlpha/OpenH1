/* Safe graphics recovery after a lost display device. */

#ifndef SAFE_GRAPHICS_H
#define SAFE_GRAPHICS_H

/* There is no pending safe graphics state. */
#define SAFE_GRAPHICS_NONE 0
/* A safe graphics session has started. */
#define SAFE_GRAPHICS_SESSION 1
/* The player must be asked whether to keep safe graphics. */
#define SAFE_GRAPHICS_ASK 2
/* Safe graphics recovery was disabled. */
#define SAFE_GRAPHICS_OFF 0
/* A lost display device started safe graphics recovery. */
#define SAFE_GRAPHICS_LOST 1
/* A safe graphics session crashed again. */
#define SAFE_GRAPHICS_AGAIN 2
/* The player must answer the safe graphics question. */
#define SAFE_GRAPHICS_DUE 3
/* Nothing requires safe graphics recovery. */
#define SAFE_GRAPHICS_NOTHING 4
/* Restore the player's settings after the question. */
#define SAFE_GRAPHICS_RESTORE 0
/* Keep safe graphics as the player's settings. */
#define SAFE_GRAPHICS_KEEP 1
/* Open the question in a crash-answer test. */
#define SAFE_GRAPHICS_ASK_ANYWAY (-2)

struct safe_graphics_setting { char const *name; char const *value; };
struct safe_graphics_start { int crashed; char const *record; int state; int offer; };
struct safe_graphics_plan { int apply; int ask; int state; int reason; };

int safe_graphics_count(void);
struct safe_graphics_setting const *safe_graphics_setting(int index);
int safe_graphics_device_lost(char const *record);
int safe_graphics_shader_driver_crash(char const *record);
int safe_graphics_state_read(char const *text);
int safe_graphics_state_text(int state, char *out, unsigned long size);
int safe_graphics_offer(char const *value);
void safe_graphics_decide(struct safe_graphics_start const *start, struct safe_graphics_plan *plan);
char const *safe_graphics_reason_text(int reason);
int safe_graphics_answer_state(int answer);
int safe_graphics_answer_saves(int answer);
int safe_graphics_test_answer(char const *value);

#endif
