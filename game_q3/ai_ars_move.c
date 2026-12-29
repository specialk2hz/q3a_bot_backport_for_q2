/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ars_move.c -- a fight's dodging that looks where it leads, for the weapons mod (libvar ars_moveguard,
 * off = the stock brain).
 *
 * The stock fight move (ai_dmq3.c BotAttackMove) predicts a step 0.2 s ahead on the ground and nothing in the air,
 * with the stock predictor. The instagib planner has a guard for that (ai_ig_plan.c IG_PlanGuard): the final input
 * of a bot in a fight is played half a second ahead through Quake II's own movement and any fall flown out; an
 * input that ends in lava, slime or a pit is changed for the nearest safe one. It only ran with the planner
 * (ig_plan). This file lets it run alone and adds two things the mod needs:
 *
 *   - what the mod's guns left in the map (the game's list in the inventory, ai_ars_avoid.c): an input that takes
 *     the bot into one of them, nearer its middle than it is now, is unsafe. One that leads out of it is not.
 *     (Tried and dropped: a bot standing inside one may only move out of it. Bench server, 8 matches a gun alone,
 *     deaths by its own effect: Riveter 15 -> 13, Flame Wall 221 -> 197, Freeze Grenade 82 -> 88, Black Hole
 *     86 -> 102, for ten times as many changed moves.)
 *   - a fall that hurts badly (Deathmatch has fall damage, instagib has not): ars_movefall points or more
 *     (30), or as much as the bot's health.
 *
 *   ars_movelog 1     the guard's `ig: guard` lines, which the planner prints, also when it runs alone
 *   ars_moveguard 0   off: exact upstream. Pushed by the game (Colosseum's ars_bot.c): 1 only with the mod on,
 *                     arsenal_bots 2 and arsenal_botmoveguard 1.
 */
#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_dmnet.h"
#include "ai_ig.h"
#include "inv.h" /* INVENTORY_HEALTH */

#define ARS_SLOT_AVOID 182
#define ARS_AVOID_MAX 4
#define ARS_SLOT_DRY 220	/* 1 = this bot must not get wet (the mod's Conductor rune goes off on a holder in water) */

static int ARS_KeepDry(bot_state_t *bs)
{
	return LibVarValue("ars_moveguard", "0") != 0 && bs->inventory[ARS_SLOT_DRY] > 0;
}

/* ai_dmq3.c BotMapScripts, which every node calls right after it sets the travel flags: a bot that must not
 * get wet routes around water. The game clears the slot once the bot is wet, so it can swim out. */
void ARS_TravelFlags(bot_state_t *bs)
{
	if (ARS_KeepDry(bs)) bs->tfl &= ~(TFL_SWIM | TFL_WATER | TFL_WATERJUMP);
}

int ARS_MoveGuardOn(void)
{
	return LibVarValue("ars_moveguard", "0") != 0;
}

/* ai_ig_plan.c IGX_Unsafe: the body `pm` after some of the input (end 0), or where it came to rest (end 1) */
int ARS_MoveUnsafe(bot_state_t *bs, const igpm_t *pm, int end)
{
	vec3_t at, d;
	float now, then;
	int n, i;

	if (!ARS_MoveGuardOn()) return 0;
	if (end) {
		float most = LibVarValue("ars_movefall", "30");

		if (pm->falldmg <= 0) return 0;
		return pm->falldmg >= most || pm->falldmg >= bs->inventory[INVENTORY_HEALTH];
	}
	if (pm->waterlevel > 0 && ARS_KeepDry(bs)) return 1;
	n = bs->inventory[ARS_SLOT_AVOID];
	if (n > ARS_AVOID_MAX) n = ARS_AVOID_MAX;
	for (i = 0; i < n; i++) {
		const int *slot = &bs->inventory[ARS_SLOT_AVOID + 1 + 4 * i];

		if (slot[3] <= 0) continue;
		VectorSet(at, slot[0], slot[1], slot[2]);
		VectorSubtract(pm->org, at, d);
		then = VectorLength(d);
		if (then >= slot[3]) continue;
		VectorSubtract(bs->origin, at, d);
		now = VectorLength(d);
		if (then < now) return 1;
	}
	return 0;
}
