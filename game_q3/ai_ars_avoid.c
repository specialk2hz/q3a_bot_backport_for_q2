/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ars_avoid.c -- places the weapons mod tells a bot to keep out of (libvar ars_avoid, off = the stock brain).
 *
 * The mod's guns leave things in the map that hurt whoever comes near, their owner as well: a burning spike in a
 * wall, a wall of flame, a grenade on its fuse, a black hole. The brain knows none of them. The game (Colosseum's
 * src/arsenal/ars_bot.c ARS_BotHazards) writes the nearest few into inventory slots no item uses: their number,
 * then x, y, z and a radius for each. They go into the stock avoid list (BotAddAvoidSpot), which the route
 * planning reads each time it chooses the next step (be_ai_move.c BotAvoidSpots). It steers routes only: a bot
 * dodging in a fight is not held back by it.
 *
 *   ars_avoid 0   off: exact upstream. Pushed by the game: 1 only with the mod on, arsenal_bots 2 and
 *                 arsenal_botavoid 1. Without them the slots are zero as well.
 */
#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_dmnet.h"
#include "ai_ig.h"

#define ARS_SLOT_AVOID 182
#define ARS_AVOID_MAX 4

/* ai_dmq3.c BotCheckSnapshot, after the avoid list is cleared */
void ARS_AvoidSpots(bot_state_t *bs)
{
	vec3_t at;
	int n, i;

	if (!LibVarValue("ars_avoid", "0")) return;
	n = bs->inventory[ARS_SLOT_AVOID];
	if (n > ARS_AVOID_MAX) n = ARS_AVOID_MAX;
	for (i = 0; i < n; i++) {
		const int *slot = &bs->inventory[ARS_SLOT_AVOID + 1 + 4 * i];

		if (slot[3] <= 0) continue;
		VectorSet(at, slot[0], slot[1], slot[2]);
		trap_BotAddAvoidSpot(bs->ms, at, slot[3], AVOID_ALWAYS);
	}
}
