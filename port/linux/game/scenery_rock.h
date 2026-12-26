/*
SCENERY_ROCK.H

Runtime map-load subdivision and procedural geological relief for scenery
rock boulders, plus scenario biome profile detection.
*/

#ifndef __SCENERY_ROCK_H
#define __SCENERY_ROCK_H

enum
{
	SCENERY_ROCK_PROFILE_BEACH = 0,
	SCENERY_ROCK_PROFILE_DESERT = 1,
	SCENERY_ROCK_PROFILE_FOREST = 2,
	SCENERY_ROCK_PROFILE_SNOW = 3,
	SCENERY_ROCK_PROFILE_VOLCANIC = 4
};

int scenery_rock_refine_mesh(
	const float *in_pos, const float *in_uv, const float *in_nrm, long in_vcount,
	const unsigned short *in_tris, long in_tcount,
	int profile, int max_levels, long max_tris,
	float **out_pos, float **out_nrm, float **out_uv, long *out_vcount,
	unsigned short **out_tris, long *out_tcount);

const char *scenery_rock_profile_name(int profile);

#ifndef SCENERY_ROCK_STANDALONE
int scenery_rock_detect_profile(const char *model_name);
#endif

#endif
