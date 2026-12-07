/*
STRUCTURE_CARD_EDGES.H

The structure's light cards' texture coordinates kept off the next picture
of their atlas (structure_card_edges.c).
*/

#ifndef STRUCTURE_CARD_EDGES_H
#define STRUCTURE_CARD_EDGES_H

#include "cseries.h"

struct structure_bsp;
struct structure_material;

/* every light card of the bsp's materials (their compressed vertices, as the
bsp loads, before its buffers are made from them) */
void structure_card_edges_fix(struct structure_bsp *structure_bsp);
/* one material's (a Custom Edition bsp's, as its vertices are compressed),
then structure_card_edges_done once the bsp's materials are done */
long structure_card_edges_material(struct structure_bsp const *structure_bsp, struct structure_material *material);
/* the atlases read for the bsp let go of */
void structure_card_edges_done(void);

#endif
