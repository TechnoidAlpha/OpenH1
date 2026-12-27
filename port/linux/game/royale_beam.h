/* royale_beam.h: Royale's glassing beam (port/linux/game/royale_beam.c)

The lane's calls core makes (royale_beam_start, _tick, _draw) and the bots'
queries (royale_beam_side, _front, _target, _ticks_to_move) are royale.h's.
These are the beam's own: the world's drawing, called from render.c with
the other transparent geometry. */
#ifndef HALO_ROYALE_BEAM_H
#define HALO_ROYALE_BEAM_H

#include "cseries.h"
#include "math/real_math.h"

/* the beam's columns, the glow along its front and the haze over the
glassed ground, in the view being drawn (nothing when no beam runs) */
void royale_beam_render(void);

/* how far a point is behind the front, in world units (negative: ahead of
it, safe); out of the map's bounds counts as behind */
real royale_beam_depth(real_point3d const *point);

/* (glassed_ai.c's, the host's) a unit no player has, burnt by so many seconds
of the fire in one hit: nothing unless the fire burns players now (PLAY and
ENDGAME) and the unit lives, behind the front. TRUE when this ended it */
boolean royale_beam_burn_unit(long unit_index, real seconds);

/* the sweep's stage now (from 0, its last once done), NONE before PLAY */
short royale_beam_stage_now(void);
/* (a ring's) the tick of the sweep, counted from PLAY's start, its last
surge starts at; NONE with no surges or no beam */
long royale_beam_last_surge_start(void);
/* the damage effect's tag the fire hits with, NONE with no beam */
long royale_beam_damage_definition(void);
/* a player's time in the fire as the last tick took it: the count its share
was taken from, the share, and the ticks of the lighter fire left (all 0 for
none) */
void royale_beam_burn_record(long player_index, long *heat, real *share, long *back);

/* the HUD's (royale_hud.c): the beam's stage as every machine has it (from
the synced match clock); FALSE while no beam sweeps */
struct royale_beam_hud_state
{
	boolean moving; /* the front moving now (a ring's: a surge) */
	boolean holding; /* waiting, a stage still to come (a ring's: creeping, a surge to come) */
	long ticks_to_move; /* while holding (a ring's: to the next surge's start) */
	real ticks_per_second;
	/* the point's (if given): behind the front now, behind its target
	(where this stage's move ends; a ring's, where the next surge lands)
	(world units; negative ahead of it, safe) */
	real depth;
	real target_depth;
	real_vector2d safe; /* toward safety (across a line, away from a ring's point) */
	/* a ring's: the surge coming or running (1 the first; 0 none to come),
	how many (0: a line), the ticks since its surge closed the gulag (NONE
	before) */
	short surge;
	short surges;
	long gulag_closed_ticks;
	/* the point's way to safe ground (world units: a line's, out of the
	front where it stands, else past its target; a ring's, past the farther
	of the two) */
	real away;
	/* how long before a move the warning starts (Glassed's island file's,
	at the beam's test speed; 0: the HUD's own) */
	real warning_seconds;
};
boolean royale_beam_hud_state(real_point3d const *point, struct royale_beam_hud_state *state);

#endif
