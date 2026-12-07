/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_fclock.c -- a defender locks on to the enemy carrier (libvar ig_fclock, off; Billy, 2026-12-06: a
 * defender that sees the enemy carrier drops what it is doing and chases it till it kills it or dies -- he saw one
 * chasing the carrier stop to deal with others in our base).
 *
 * A defender (role Defense, or a bot on the second defender's job) that sees an enemy carrying our flag (in its view,
 * ig_fclockfov 120 deg, nothing in the way) locks on to that player. While locked: no other enemy (BotFindEnemy), the
 * carrier chase (ig_fcchase) armed or not, no item detours, no arm-up or other errand; out of sight, it runs to where
 * it last saw the carrier (till level with that spot, or ig_fclocklast 5 s), then searches their base's hiding spots as
 * returners do (else their stand), and looks again. The lock
 * ends when our flag is no longer carried (the carrier killed -- the flag dropped -- or it captured) or the defender
 * dies. ig_fclockteam 1/2: one team only; ig_fclocklog 1 logs lock, lost sight, end (igfclock).
 *
 * The leash (ig_fclockmid, part of the way, 0 = none; Billy, 2026-12-07: as a defender he chased only so far -- not the
 * fastest, the best aim and defense -- and dropped back; chase to mid, but no further): the lock holds while the carrier
 * (where last seen) and the defender are within that part of the way from our stand to theirs (along the line between
 * the stands), 0.5 the middle line; past it the defender goes home and does not lock again till the carrier is back
 * inside. A leash by route time (ig_fclockleash, 10 s) was tried first and dropped: q2ctf1's routes are long-winded. One home (ig_fclockone 1): once the carrier is out of our
 * base (ig_basetime), only one defender stays locked -- the one nearest the carrier -- and the other goes back. */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_ig.h"
#include "ai_ig_mem.h"

qboolean EntityCarriesFlag(aas_entityinfo_t *entinfo);
extern bot_state_t *botstates[MAX_CLIENTS];

static struct {
	int		who;		/* the carrier locked on, -1 none */
	float	seen;		/* last seen */
	vec3_t	where;
	int		reached;	/* got to where it was last seen */
	float	look;		/* next look for a carrier (unlocked) */
} igl[MAX_CLIENTS];
static int igl_init;

/* past the leash: the carrier (where) or the defender too far from our stand */
static int IGL_PastLeash(bot_state_t *bs, const vec3_t where)
{
	float mid = LibVarValue("ig_fclockmid", "0");

	return mid > 0 && (IG_CallAlong(bs, where) > mid || IG_CallAlong(bs, bs->origin) > mid);
}

/* one home: another of our defenders locked on and nearer the carrier, the carrier out of our base */
static int IGL_OtherChases(bot_state_t *bs, const vec3_t where)
{
	int i, c = bs->client;
	float mine = Distance(bs->origin, where);

	if (!LibVarValue("ig_fclockone", "0") || IG_InOurBase(bs, where)) return 0;
	for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {
		if (i == c || !botstates[i] || !botstates[i]->inuse || BotIsDead(botstates[i]) || BotTeam(botstates[i]) != BotTeam(bs)) continue;
		if (igl[i].who < 0) continue;
		if (Distance(botstates[i]->origin, where) < mine || (Distance(botstates[i]->origin, where) == mine && i < c)) return 1;
	}
	return 0;
}

static void IGL_Log(bot_state_t *bs, const char *what)
{
	if (LibVarValue("ig_fclocklog", "0"))
		BotAI_Print(PRT_MESSAGE, "igfclock %d %.1f team %d along %.2f carrier %.2f %s\n", bs->client, FloatTime(), BotTeam(bs),
			IG_CallAlong(bs, bs->origin), bs->client >= 0 && bs->client < MAX_CLIENTS && igl[bs->client].who >= 0 ? IG_CallAlong(bs, igl[bs->client].where) : -1.0f, what);
}

static int IGL_SeesCarrier(bot_state_t *bs, int *who, vec3_t where)
{
	aas_entityinfo_t e;
	int i;
	float fov = LibVarValue("ig_fclockfov", "120");

	for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {
		if (i == bs->client || BotSameTeam(bs, i)) continue;
		BotEntityInfo(i, &e);
		if (!e.valid || !EntityCarriesFlag(&e) || EntityIsDead(&e)) continue;
		if (BotEntityVisible(bs->entitynum, bs->eye, bs->viewangles, fov, i) <= 0) continue;
		*who = i;
		VectorCopy(e.origin, where);
		return 1;
	}
	return 0;
}

/* locked on (updated every think it is asked) */
int IG_FCLocked(bot_state_t *bs)
{
	int c = bs->client, only, who, role;
	float now = FloatTime();
	vec3_t where;

	if (!igl_init) { int i; for (i = 0; i < MAX_CLIENTS; i++) igl[i].who = -1; igl_init = 1; }
	if (c < 0 || c >= MAX_CLIENTS) return 0;
	if (gametype != GT_CTF || !LibVarValue("ig_fclock", "0")) return 0;
	only = (int) LibVarValue("ig_fclockteam", "0");
	if (only && (only == 1) != (BotTeam(bs) == TEAM_RED)) return 0;
	if (BotIsDead(bs) || BotCTFCarryingFlag(bs) || !IG_OurFlagCarried(bs)) {
		if (igl[c].who >= 0) IGL_Log(bs, BotIsDead(bs) ? "end: died" : "end: our flag not carried");
		igl[c].who = -1;
		return 0;
	}
	if (igl[c].who >= 0) {
		if (bs->enemy >= 0 && bs->enemy < MAX_CLIENTS) {	/* anyone else it was fighting: dropped */
			aas_entityinfo_t e;
			BotEntityInfo(bs->enemy, &e);
			if (!e.valid || !EntityCarriesFlag(&e)) bs->enemy = -1;
		}
		if (IGL_SeesCarrier(bs, &who, where)) {
			igl[c].who = who;
			igl[c].seen = now;
			VectorCopy(where, igl[c].where);
			igl[c].reached = 0;
		}
		if (IGL_PastLeash(bs, igl[c].where) || IGL_OtherChases(bs, igl[c].where)) {
			IGL_Log(bs, IGL_PastLeash(bs, igl[c].where) ? "end: leash, back home" : "end: the other defender chases");
			igl[c].who = -1;
			igl[c].look = now + 0.5f;
			return 0;
		}
		return 1;
	}
	role = IG_Role(c);
	if (role != IGR_DEFEND && IG_Job(c) != IGJ_HELPDEF) return 0;
	if (now < igl[c].look && now >= igl[c].look - 1) return 0;
	igl[c].look = now + 0.1f;
	if (!IGL_SeesCarrier(bs, &who, where)) return 0;
	if (IGL_PastLeash(bs, where) || IGL_OtherChases(bs, where)) return 0;
	igl[c].who = who;
	igl[c].seen = now;
	VectorCopy(where, igl[c].where);
	igl[c].reached = 0;
	IGL_Log(bs, "lock");
	return 1;
}

static void IGL_Point(bot_goal_t *goal, const vec3_t p, int area)
{
	memset(goal, 0, sizeof(*goal));
	VectorCopy(p, goal->origin);
	goal->areanum = area;
	VectorSet(goal->mins, -8, -8, -8);
	VectorSet(goal->maxs, 8, 8, 8);
	goal->entitynum = -1;
}

/* BotLongTermGoal, first: the carrier (the chase run's own goal while it is in sight), else where it was last seen,
 * then their stand */
int IG_FCLockGoal(bot_state_t *bs, bot_goal_t *goal)
{
	int c = bs->client, area;
	bot_goal_t *theirs;

	if (!IG_FCLocked(bs)) return 0;
	if (IG_FCChaseGoal(bs, goal)) return 1;
	area = BotPointAreaNum(igl[c].where);
	if (!igl[c].reached) {
		vec3_t d;
		VectorSubtract(igl[c].where, bs->origin, d);
		d[2] = 0;
		/* there: level with it (Billy, 27914: a defender stood still under a carrier last seen in the air -- the 3D
		 * distance never came under 96), in its area, or ig_fclocklast (5) s since the sighting */
		if (VectorLength(d) < 96 || area <= 0 || bs->areanum == area || FloatTime() - igl[c].seen > LibVarValue("ig_fclocklast", "5")) {
			igl[c].reached = 1;
			IGL_Log(bs, "lost sight: searching their base");
		}
	}
	if (!igl[c].reached) {
		IGL_Point(goal, igl[c].where, area);
		return 1;
	}
	if (IG_SearchGoal(bs, goal)) return 1;	/* their carrier's hiding spots, as returners search (ig_returns) */
	theirs = BotTeam(bs) == TEAM_RED ? &ctf_blueflag : &ctf_redflag;
	if (!theirs->areanum) return 0;
	IGL_Point(goal, theirs->origin, theirs->areanum);
	return 1;
}

/* AINode_Respawn: the lock ends with the life */
void IG_FCLockDied(bot_state_t *bs)
{
	int c = bs->client;

	if (c < 0 || c >= MAX_CLIENTS || !igl_init || igl[c].who < 0) return;
	IGL_Log(bs, "end: died");
	igl[c].who = -1;
}

/* BotFindEnemy: locked, only the carrier */
int IG_FCLockSkip(bot_state_t *bs, aas_entityinfo_t *e)
{
	return IG_FCLocked(bs) && !EntityCarriesFlag(e);
}

const char *IG_FCLockState(bot_state_t *bs)
{
	int c = bs->client;

	if (c < 0 || c >= MAX_CLIENTS || !igl_init || igl[c].who < 0) return NULL;
	return FloatTime() - igl[c].seen < 1 ? "after their carrier" : "after their carrier: last seen";
}
