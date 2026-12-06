/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_fcchase.c -- chasing the enemy carrier (libvar ig_fcchase, off; Billy, 2026-12-04: a defender
 * should be as fast as the carrier it chases while shooting it, rockets led, to stop it).
 *
 * q2ctf1, 4 matches (ig_chaselog): a bot that saw the enemy carrying our flag was going for an item 29% of the time,
 * backing off (B2: no power weapon) 27%, fighting 23% -- and in the fight it strafed about at 268 u/s while the
 * carrier ran at 291. With ig_fcchase, a bot with a power weapon (ig_fcchasearmed 1) whose enemy is the enemy
 * carrying our flag, farther than ig_fcchaseclose (250) units, runs after it through the retreat node -- the node
 * that moves to a goal with the planner (strafe hops, slingshots) while it aims and fires; its goal the carrier --
 * with no item detours; closer, the stock fight. 318 u/s against the carrier's 338, closing ~24 u/s.
 * Tried and dropped: the run inside the fight node (240-265 u/s whatever the target or view: lost 15-29), any bot
 * armed or not (won 19 lost 27), defenders/midfielders/returners only (17-26). ig_fcchaseroles 1: those roles
 * only; ig_fcchaseteam 1/2: one team only, for head-to-head benches. */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_ig.h"

qboolean EntityCarriesFlag(aas_entityinfo_t *entinfo);

int IG_FCChaseEnemy(bot_state_t *bs)
{
	int only = (int) LibVarValue("ig_fcchaseteam", "0");
	aas_entityinfo_t e;

	if (gametype != GT_CTF || !LibVarValue("ig_fcchase", "0") || BotCTFCarryingFlag(bs)) return 0;
	if (bs->enemy < 0 || bs->enemy >= MAX_CLIENTS || BotSameTeam(bs, bs->enemy)) return 0;
	if (only && (only == 1) != (BotTeam(bs) == TEAM_RED)) return 0;
	/* defenders, midfielders and returners only (ig_fcchaseroles 1, off: armed or not it lost 17-26, 48) */
	if (LibVarValue("ig_fcchaseroles", "0") && IG_Role(bs->client) == IGR_ATTACK && bs->ltgtype != LTG_RETURNFLAG) return 0;
	/* armed only (ig_fcchasearmed 1): a bot without a power weapon backs off and re-arms (B2) */
	if (LibVarValue("ig_fcchasearmed", "1") && IG_ArmOn() && !IG_ArmArmed(bs) && !IG_FCLocked(bs)) return 0;	/* (locked on, armed or not: ig_fclock) */
	BotEntityInfo(bs->enemy, &e);
	return e.valid && EntityCarriesFlag(&e);
}

/* BotNearbyGoal: no item detours while the enemy carrier is in sight */
int IG_FCChaseNoItems(bot_state_t *bs)
{
	return IG_FCChaseEnemy(bs) && bs->enemyvisible_time > FloatTime() - 1;
}

/* (ig_chaselog) on the chase run */
int IG_FCChaseMoving(bot_state_t *bs)
{
	return IG_FCChaseRun(bs);
}

/* The chase run through the retreat node, the node that moves to a goal with the planner while it
 * aims and fires (retreating bots ran 311-334 u/s, the fight node's chase 240-265): farther than ig_fcchaseclose
 * the bot "retreats" -- toward the carrier (BotWantsToRetreat yes, BotWantsToChase no; BotLongTermGoal's goal) */
int IG_FCChaseRun(bot_state_t *bs)
{
	aas_entityinfo_t e;

	if (!LibVarValue("ig_fcchase", "0") || !IG_FCChaseEnemy(bs)) return 0;
	BotEntityInfo(bs->enemy, &e);
	return Distance(bs->origin, e.origin) >= LibVarValue("ig_fcchaseclose", "250");
}

int IG_FCChaseGoal(bot_state_t *bs, bot_goal_t *goal)
{
	aas_entityinfo_t e;
	int area;

	if (!IG_FCChaseRun(bs)) return 0;
	BotEntityInfo(bs->enemy, &e);
	area = BotPointAreaNum(e.origin);
	if (area <= 0) area = bs->lastenemyareanum;
	if (area <= 0) return 0;
	memset(goal, 0, sizeof(*goal));
	goal->areanum = area;
	VectorCopy(e.origin, goal->origin);
	VectorSet(goal->mins, -8, -8, -8);
	VectorSet(goal->maxs, 8, 8, 8);
	goal->entitynum = -1;
	return 1;
}
