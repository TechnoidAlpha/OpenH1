/*
GLASSED_AI_STATE.C (test)

The real wire state of Glassed's AI (port/linux/game/glassed_ai.c's
glassed_ai_write_network_state and glassed_ai_read_network_state, on the
game's struct stood in for below): the fight, the provoked slots and the
boss (its fall, the killer, the prize, its units and their deaths) read back
as written, NONE as NONE; a killer in any player slot, 0 to 127, read; the
fire's fall (no killer, no prize) told from every other by those alone; a
short buffer, a fight other than 0 or 1, an unknown bit of the fall's
byte, a prize taken with no prize or before the fall, or a killer past the
players refused, with nothing taken. test_glassed_ai_state.py takes the code
(under_test.inc).
*/

#include "harness.h"

#define csmemcpy memcpy

#include "under_test_header.inc"

static struct
{
	boolean fight;
	byte provoked[GLASSED_AI_PROVOKED_BYTES];
	boolean boss_down;
	long boss_killer;
	long prize;
	boolean prize_taken;
	short boss_count;
	long boss_unit[GLASSED_AI_BOSS_UNITS];
	long boss_death[GLASSED_AI_BOSS_UNITS];
	boolean state_read;
	boolean state_fight;
	byte state_provoked[GLASSED_AI_PROVOKED_BYTES];
	boolean state_boss_down;
	long state_boss_killer;
	long state_prize;
	boolean state_prize_taken;
	long state_boss_unit[GLASSED_AI_BOSS_UNITS];
	long state_boss_death[GLASSED_AI_BOSS_UNITS];
} glassed_ai;

#include "under_test.inc"

#define STATE_BYTES (1 + GLASSED_AI_PROVOKED_BYTES + GLASSED_AI_BOSS_STATE_BYTES)

static byte buffer[STATE_BYTES + 8];

/* the host's state set, with a killer */
static void host_state(long killer)
{
	memset(&glassed_ai, 0, sizeof(glassed_ai));
	glassed_ai.fight = TRUE;
	glassed_ai.provoked[0] = 0x05;
	glassed_ai.provoked[GLASSED_AI_PROVOKED_BYTES - 1] = 0x20;
	glassed_ai.boss_down = TRUE;
	glassed_ai.boss_killer = killer;
	glassed_ai.prize = 0x00A3002BL;
	glassed_ai.boss_count = 2;
	glassed_ai.boss_unit[0] = 0x00110022L;
	glassed_ai.boss_unit[1] = (long)0xE1740003UL;
	glassed_ai.boss_death[0] = 4801;
	glassed_ai.boss_death[1] = 4801;
}

/* the state written and read back on a fresh client: whether it was taken */
static boolean round_trip(void)
{
	long written;
	long read;

	memset(buffer, 0xCC, sizeof(buffer));
	written = glassed_ai_write_network_state(buffer, sizeof(buffer));
	CHECK(written == STATE_BYTES, "%ld bytes written, not %d", written, STATE_BYTES);
	glassed_ai.state_read = FALSE;
	read = glassed_ai_read_network_state(buffer, written);
	CHECK(read == NONE || read == STATE_BYTES, "%ld bytes read", read);
	return read == STATE_BYTES && glassed_ai.state_read;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("round-trip")
	{
		short index;

		host_state(7);
		CHECK(round_trip(), "the host's state refused");
		CHECK(glassed_ai.state_fight && glassed_ai.state_boss_down && glassed_ai.state_boss_killer == 7,
			"the fight %d, the fall %d, the killer %ld", glassed_ai.state_fight, glassed_ai.state_boss_down,
			glassed_ai.state_boss_killer);
		CHECK(!memcmp(glassed_ai.state_provoked, glassed_ai.provoked, GLASSED_AI_PROVOKED_BYTES), "the provoked slots differ");
		CHECK(glassed_ai.state_prize == glassed_ai.prize, "the prize %lx, not %lx", glassed_ai.state_prize, glassed_ai.prize);
		for (index = 0; index < GLASSED_AI_BOSS_UNITS; index++)
		{
			CHECK(glassed_ai.state_boss_unit[index] == glassed_ai.boss_unit[index] &&
				glassed_ai.state_boss_death[index] == glassed_ai.boss_death[index], "the boss's unit %d differs", index);
		}
		CHECK(!glassed_ai.state_prize_taken, "a prize not taken read as taken");
		host_state(7);
		glassed_ai.prize_taken = TRUE;
		CHECK(round_trip() && glassed_ai.state_prize_taken && glassed_ai.state_boss_down &&
			glassed_ai.state_prize == glassed_ai.prize, "the prize taken lost on the way");
		/* (no killer, no prize, one unit: NONE as NONE) */
		host_state(NONE);
		glassed_ai.boss_down = FALSE;
		glassed_ai.prize = NONE;
		glassed_ai.boss_count = 1;
		glassed_ai.boss_death[0] = NONE;
		CHECK(round_trip(), "a state with no killer refused");
		CHECK(glassed_ai.state_boss_killer == NONE && glassed_ai.state_prize == NONE && !glassed_ai.state_boss_down,
			"none read as %ld, %ld", glassed_ai.state_boss_killer, glassed_ai.state_prize);
		CHECK(glassed_ai.state_boss_unit[0] == glassed_ai.boss_unit[0] && glassed_ai.state_boss_death[0] == NONE &&
			glassed_ai.state_boss_unit[1] == NONE && glassed_ai.state_boss_death[1] == NONE,
			"the unit past the boss's count not NONE");
		return 0;
	}
	CASE("killer-slots")
	{
		long slot;

		/* (every player slot a killer, those past the AI's teams too) */
		for (slot = 0; slot < ROYALE_MAXIMUM_PLAYERS; slot++)
		{
			host_state(slot);
			CHECK(round_trip() && glassed_ai.state_boss_killer == slot, "a killer in slot %ld cut the client off", slot);
		}
		return 0;
	}
	CASE("fire-fall")
	{
		/* (what a client makes of the state it was sent: glassed_ai_boss_take) */
#define FIRE_TOOK() glassed_ai_boss_fire_took(glassed_ai.state_boss_down, glassed_ai.state_boss_killer, glassed_ai.state_prize)
		host_state(NONE);
		glassed_ai.prize = NONE;
		CHECK(round_trip() && FIRE_TOOK(), "the fire's fall lost on the way");
		host_state(NONE);
		CHECK(round_trip() && !FIRE_TOOK(), "a fall that left a prize arrived as the fire's");
		host_state(0);
		glassed_ai.prize = NONE;
		CHECK(round_trip() && !FIRE_TOOK(), "a kill by the player in slot 0 arrived as the fire's");
		host_state(NONE);
		glassed_ai.prize = NONE;
		glassed_ai.boss_down = FALSE;
		CHECK(round_trip() && !FIRE_TOOK(), "a boss still standing arrived as the fire's");
		return 0;
	}
	CASE("refused")
	{
		long written;

		host_state(3);
		written = glassed_ai_write_network_state(buffer, STATE_BYTES - 1);
		CHECK(written == 0, "%ld bytes written to a short buffer", written);
		written = glassed_ai_write_network_state(buffer, sizeof(buffer));
		glassed_ai.state_read = FALSE;
		CHECK(glassed_ai_read_network_state(buffer, written - 1) == NONE && !glassed_ai.state_read, "a short state read");
		buffer[0] = 2;
		CHECK(glassed_ai_read_network_state(buffer, written) == NONE && !glassed_ai.state_read, "a fight of 2 read");
		buffer[0] = 1;
		buffer[1 + GLASSED_AI_PROVOKED_BYTES] = 2;
		CHECK(glassed_ai_read_network_state(buffer, written) == NONE && !glassed_ai.state_read, "a fall of 2 read");
		buffer[1 + GLASSED_AI_PROVOKED_BYTES] = 4;
		CHECK(glassed_ai_read_network_state(buffer, written) == NONE && !glassed_ai.state_read, "an unknown bit read");
		buffer[1 + GLASSED_AI_PROVOKED_BYTES] = 3;
		buffer[3 + GLASSED_AI_PROVOKED_BYTES] = buffer[4 + GLASSED_AI_PROVOKED_BYTES] =
			buffer[5 + GLASSED_AI_PROVOKED_BYTES] = buffer[6 + GLASSED_AI_PROVOKED_BYTES] = 0xFF;
		CHECK(glassed_ai_read_network_state(buffer, written) == NONE && !glassed_ai.state_read,
			"a prize taken that there is none of read");
		written = glassed_ai_write_network_state(buffer, sizeof(buffer));
		buffer[1 + GLASSED_AI_PROVOKED_BYTES] = 2;
		CHECK(glassed_ai_read_network_state(buffer, written) == NONE && !glassed_ai.state_read,
			"a prize taken before the fall read");
		buffer[1 + GLASSED_AI_PROVOKED_BYTES] = 1;
		buffer[2 + GLASSED_AI_PROVOKED_BYTES] = (byte)(ROYALE_MAXIMUM_PLAYERS + 1);
		CHECK(glassed_ai_read_network_state(buffer, written) == NONE && !glassed_ai.state_read,
			"a killer past the players read");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
