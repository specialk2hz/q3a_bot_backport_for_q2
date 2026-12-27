/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ars_fire.c -- the own-blast guard (libvar ars_fireguard, off = the stock brain).
 *
 * The stock check (ai_dmq3.c BotCheckAttack) holds a blast weapon's fire when the line of fire ends inside its blast
 * radius. It runs inside the think, along the view the bot has then. The view is turned toward its ideal afterwards
 * (be_interface_q2.c, BotUpdateInput), the game moves the bot a step, and only then does the rocket leave -- 8 units
 * right of and 8 below the eye, where the check traced from the eye. Bench server, stock Deathmatch, 24 recorded
 * matches: of 125 deaths by the bot's own rocket, 92 hit the map within 150 units of the muzzle; in 80 of those the
 * view one frame earlier was clear.
 *
 * So the same question is asked again once the input is final, of the shot as it will leave: from the muzzle the game
 * uses, a step of the bot's own velocity on, along the view that is sent. The distance is shortened by what the bot
 * runs toward its own blast while the projectile flies. Inside the blast radius the attack is taken out of the input.
 * Straight projectiles only: a lobbed grenade's path is not a line.
 *
 *   ars_fireguard 1          on
 *   ars_fireguard_radius 100 the distance kept; 0 = the weapon's blast radius (weapons.c, the rocket's 150).
 *                            Bench server, 48 matches, own-rocket deaths / rocket kills: off 198 / 739,
 *                            150: 26 / 622, 120: 53 / 632, 100: 57 / 721
 *   ars_fireguard_step 0.1   seconds of the bot's own movement before the shot leaves
 *   ars_firelog 1            `arsfire` line for every blast shot in the input: distance, with the run in, held or not
 */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_dmnet.h"
#include "ai_ig.h"

void ARS_GunInfo(bot_state_t *bs, weaponinfo_t *wi); /* ai_ars_gun.c */
float ARS_GunReach(bot_state_t *bs, int weapon);
float ARS_GunSpeed(bot_state_t *bs, int weapon);

void ARS_FireGuard(bot_state_t *bs, bot_input_t *bi)
{
	weaponinfo_t wi;
	bsp_trace_t tr;
	vec3_t forward, right, start, end, mins = {-4, -4, -4}, maxs = {4, 4, 4};
	float guard, log, d, eff, close, radius, step, reach, speed;
	int hold;

	if (!(bi->actionflags & ACTION_ATTACK)) return;
	guard = LibVarValue("ars_fireguard", "0");
	log = LibVarValue("ars_firelog", "0");
	if (!guard && !log) return;
	if (bs->client < 0 || bs->client >= MAX_CLIENTS || BotIsDead(bs)) return;
	trap_BotGetWeaponInfo(bs->ws, bs->cur_ps.weapon, &wi);
	ARS_GunInfo(bs, &wi); /* the speed and reach of what the mod's gun in hand fires (ai_ars_gun.c) */
	/* A gun of the mod whose row has a reach is guarded whatever stock gun the brain takes it for (a key's stock gun
	 * may be a shotgun); what it fires flies at the row's speed, or lands at once. */
	reach = ARS_GunReach(bs, bs->cur_ps.weapon);
	speed = ARS_GunSpeed(bs, bs->cur_ps.weapon);
	if (speed <= 0 && !reach) speed = wi.speed;
	if (!reach && (!(wi.proj.damagetype & DAMAGETYPE_RADIAL) || wi.proj.gravity || wi.speed <= 0)) return;

	step = LibVarValue("ars_fireguard_step", "0.1");
	AngleVectors(bi->viewangles, forward, right, NULL);
	/* p_weapon.c P_ProjectSource, offset (8, 8, viewheight - 8), after a step of the bot's own movement */
	VectorMA(bs->origin, step, bs->cur_ps.velocity, start);
	start[2] += bs->cur_ps.viewheight - 8;
	VectorMA(start, 8, forward, start);
	VectorMA(start, 8, right, start);
	VectorMA(start, 1000, forward, end);
	BotAI_Trace(&tr, start, mins, maxs, end, bs->entitynum, MASK_SHOT);
	d = tr.fraction * 1000;
	/* what the bot runs toward the blast while the projectile flies */
	close = DotProduct(bs->cur_ps.velocity, forward);
	if (close < 0) close = 0;
	eff = speed > 0 ? d - close * (d / speed) : d;
	radius = LibVarValue("ars_fireguard_radius", "100");
	if (radius <= 0) radius = wi.proj.radius;
	/* The distance kept was tuned on Quake 2's rocket, whose burst reaches 120. A wider burst keeps more, by the
	 * square of the reach: the mod's Quake 1 rocket reaches 160 and shoves far harder. Bench server, 48 matches,
	 * every bot on that rocket, own-rocket deaths / rocket kills at 133 kept (in proportion): 154 / 2126,
	 * at 173: 78 / 1928, at 213: 43 / 1693; Quake 2's rocket at 100: 58 / 1515. The square gives 178. */
	else if (reach > 0) {
		float wider = reach / 120.0f;

		radius *= wider * wider;
	}
	hold = tr.fraction < 1 && eff < radius;
	if (log)
		BotAI_Print(PRT_MESSAGE, "arsfire %d %.1f weapon %d d %.0f eff %.0f ent %d hold %d\n", bs->client, FloatTime(),
		            bs->cur_ps.weapon, d, eff, tr.ent, hold && guard);
	if (hold && guard) bi->actionflags &= ~ACTION_ATTACK;
}
