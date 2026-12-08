/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_quad.c -- the quad in CTF (libvar ig_quad, off; Billy, 2026-12-06: the quad breaks parity and backs a
 * push, the bots on q2ctf1 never took it though it comes back every minute; no perfect timing -- sometimes a bot goes for
 * it on its own, sometimes the quad leads a push).
 *
 * What a team knows: only what its bots saw. A bot that sees the quad's spot (in its view, nothing in the way, within
 * ig_quadsee 1500 units) learns it is there or gone; a bot that sees a player with the quad learns it was taken. The
 * quad comes back 60 s after it was taken; each bot's guess of when is off by up to ig_quaderr (10) s, drawn afresh each
 * time it goes. Nothing seen yet: the team assumes it is up (it is at the start).
 *
 * The run: a midfielder or attacker (not the flag runner, not carrying, not returning our flag) armed or holding the
 * super shotgun, within ig_quadreach (10) s of route of it, the team's guess "up", no mate on a run or holding the quad:
 * every ig_quadevery (2) s it goes with chance ig_quadchance (0.3) times a lean of its own (0.5..1.5). It gives up when it
 * sees the spot empty close by, after its route time plus 5 s, or when it dies. With chance ig_quadgroup (0.4) the run
 * is a group's: the team's other attackers within ig_quadreach of the quad go with it (escorting the runner).
 *
 * The push: while a bot holds the quad (and the team's flag is home or theirs is), it makes for their flag and fights its
 * way in (never the runner's grab-and-go: the quad is for fighting); attackers -- and the midfielder, our flag home --
 * within ig_pushreach (12) s of route of it escort it until it is ig_pushnear (800) units from their stand, then play on.
 * ig_quadteam 1/2: one team only. ig_quadlog 1 logs sightings, runs and pushes (igquad).
 *
 * Anyone on offense (libvar ig_quadany, off; Billy, 2026-12-07: the quad holder can be anyone on offense, the carrier
 * too -- a carrier with the quad has the edge): the flag runner may make a quad run like any attacker (and, holding it,
 * runs on: ig_runnerquad, ai_ig_carrier.c), and a carrier takes the quad on its way home when the team thinks it is up,
 * it is within ig_quadfcreach (4) s of route and the detour costs at most ig_quadfcdetour (3) s against the straight way
 * home.
 *
 * Armed only (libvar ig_quadarmed, off; Billy, 2026-12-08: a quad bot is armed, holds the super shotgun or is part of a
 * coordinated push -- no fresh respawn with no weapons on the quad). 12 q2ctf1 matches: 27 of 67 quad pickups were by a
 * bot without a power weapon (ammo spent on the run, the super shotgun, or taken in passing, one with the blaster only).
 * With it, a bot that is none of armed (IG_ArmArmed), super shotgun with shells, or on a group run keeps
 * away from the quad (an avoid goal, refreshed every think: no item or nearby-item goal takes it there), and a runner
 * that runs out on the way gives the run up.
 *
 * On time (libvar ig_quadtime, off; Billy, 2026-12-08: take it more often -- 5.6 of about 10 a 10-minute match): a run may
 * start before the bot thinks the quad is back, when its route time gets it there by then; at the spot early it waits
 * there (till ig_quadwait, 4, s past its guess) instead of taking the empty spot for a fresh pickup -- which pushed the
 * team's guess a minute on. The guess keeps its error (ig_quaderr), so some arrive early, some late.
 *
 * The carrier's detour is off in groups/ctf.cfg (ig_quadfcreach 0; Billy, 2026-12-08: the quad is taken on the way to
 * their base for their flag; on the way home it is a detour a carrier should not make). */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_dmnet.h"
#include "ai_ig.h"
#include "ai_ig_mem.h"
#include "inv.h"
#include "../botlib/be_ig_hook.h"

int AAS_AreaRouteToGoalArea(int areanum, vec3_t origin, int goalareanum, int travelflags, int *traveltime, int *reachnum);
void AAS_ReachabilityFromNum(int num, struct aas_reachability_s *reach);

extern bot_state_t *botstates[MAX_CLIENTS];
qboolean EntityHasQuad(aas_entityinfo_t *entinfo);

static struct {
	int			have;			/* the map has a quad (its level item goal below) */
	bot_goal_t	goal;
	int			builtfor;		/* areas count of the map it was found on */
	float		up[2], gone[2];	/* per team: last seen there; seen gone / taken (0: never) */
	int			runner[2];		/* the bot on a run, -1 none */
	float		rununtil[2];
	float		groupuntil[2];	/* a group run: the others escort the runner */
	int			holder[2];		/* our bot holding the quad, -1 none */
	int			ent;			/* the quad's entity (found the first time a bot sees it), 0 not yet */
} igq = { 0, {{0}}, 0, {0}, {0}, {-1, -1}, {0}, {0}, {-1, -1}, 0 };

static float igq_err[MAX_CLIENTS], igq_errfor[MAX_CLIENTS], igq_check[MAX_CLIENTS];
static int igq_state[MAX_CLIENTS];	/* for the chase line: 1 run, 2 group, 3 push (holder), 4 push (escort) */

static int IGQ_On(bot_state_t *bs)
{
	int only = (int) LibVarValue("ig_quadteam", "0");

	if (gametype != GT_CTF || !LibVarValue("ig_quad", "0")) return 0;
	return !only || (only == 1) == (BotTeam(bs) == TEAM_RED);
}

static void IGQ_Log(bot_state_t *bs, const char *what)
{
	if (LibVarValue("ig_quadlog", "0"))
		BotAI_Print(PRT_MESSAGE, "igquad %d %.1f team %d %s\n", bs->client, FloatTime(), BotTeam(bs), what);
}

/* the map's quad, found once a map */
static int IGQ_Find(void)
{
	int n = IG_AASNumAreas();

	if (igq.builtfor == n) return igq.have;
	memset(&igq, 0, sizeof(igq));
	igq.runner[0] = igq.runner[1] = igq.holder[0] = igq.holder[1] = -1;
	igq.builtfor = n;
	igq.have = trap_BotGetLevelItemGoal(-1, "Quad Damage", &igq.goal) >= 0 && igq.goal.areanum > 0;
	memset(igq_errfor, 0, sizeof(igq_errfor));
	return igq.have;
}

/* what this bot sees of it this think */
static void IGQ_Look(bot_state_t *bs, int t)
{
	float now = FloatTime();
	vec3_t d, ang, mid;
	bsp_trace_t tr;
	aas_entityinfo_t e;
	int i;

	/* a player with the quad in sight: taken */
	for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {
		if (i == bs->client) continue;
		BotEntityInfo(i, &e);
		if (!e.valid || !EntityHasQuad(&e)) continue;
		if (BotEntityVisible(bs->entitynum, bs->eye, bs->viewangles, 360, i) <= 0) continue;
		if (igq.gone[t] <= igq.up[t]) { igq.gone[t] = now - 2; IGQ_Log(bs, "saw a player with the quad"); }
	}
	VectorCopy(igq.goal.origin, mid);
	mid[2] += 8;
	VectorSubtract(mid, bs->eye, d);
	if (VectorLength(d) > LibVarValue("ig_quadsee", "1500")) return;
	vectoangles(d, ang);
	if (!InFieldOfVision(bs->viewangles, 90, ang)) return;
	BotAI_Trace(&tr, bs->eye, NULL, NULL, mid, bs->client, CONTENTS_SOLID);
	if (tr.fraction < 1) return;
	/* there = its entity sent this frame: a taken item is no longer sent to the brain (bl_main.c skips SVF_NOCLIENT);
	 * the stock test (trap_BotItemGoalInVisButNotVisible) needs the level item's entity number, unset in this port */
	if (!igq.ent) {
		for (i = MAX_CLIENTS; i < 1024; i++) {
			BotEntityInfo(i, &e);
			if (e.valid && Distance(e.origin, igq.goal.origin) < 32) { igq.ent = i; break; }
		}
	}
	if (igq.ent) BotEntityInfo(igq.ent, &e);
	if (!igq.ent || !e.valid) {
		if (igq.gone[t] <= igq.up[t]) { igq.gone[t] = now; IGQ_Log(bs, "saw the quad gone"); }
	}
	else {
		if (igq.up[t] < igq.gone[t] || !igq.up[t]) IGQ_Log(bs, "saw the quad up");
		igq.up[t] = now;
	}
}

/* this bot's guess: is it up? */
static int IGQ_Up(bot_state_t *bs, int t)
{
	int c = bs->client;
	float e = LibVarValue("ig_quaderr", "10");

	if (igq.up[t] > igq.gone[t]) return 1;	/* seen there since it last went (or never seen gone) */
	if (!igq.gone[t]) return 1;
	if (igq_errfor[c] != igq.gone[t]) { igq_errfor[c] = igq.gone[t]; igq_err[c] = (2 * random() - 1) * e; }
	return FloatTime() > igq.gone[t] + 60 + igq_err[c];
}

/* when this bot thinks the quad is back (0: up now) -- IGQ_Up's guess as a time */
static float IGQ_UpAt(bot_state_t *bs, int t)
{
	if (IGQ_Up(bs, t)) return 0;
	return igq.gone[t] + 60 + igq_err[bs->client];
}

static int IGQ_Armed(bot_state_t *bs)
{
	return IG_ArmArmed(bs) || (bs->inventory[INVENTORY_SUPERSHOTGUN] > 0 && bs->inventory[INVENTORY_SHELLS] >= 4);
}

static int IGQ_Alive(int i, bot_state_t *bs)
{
	bot_state_t *m = i >= 0 && i < MAX_CLIENTS ? botstates[i] : NULL;
	return m && m->inuse && !BotIsDead(m) && BotTeam(m) == BotTeam(bs);
}

static void IGQ_Point(bot_goal_t *goal, const vec3_t p, int area)
{
	memset(goal, 0, sizeof(*goal));
	VectorCopy(p, goal->origin);
	goal->areanum = area;
	VectorSet(goal->mins, -8, -8, -8);
	VectorSet(goal->maxs, 8, 8, 8);
}

/* the team's quad holder this think (our bots only) */
static int IGQ_Holder(bot_state_t *bs, int t)
{
	int i;

	if (IGQ_Alive(igq.holder[t], bs) && botstates[igq.holder[t]]->inventory[INVENTORY_QUAD] > 0) return igq.holder[t];
	igq.holder[t] = -1;
	for (i = 0; i < MAX_CLIENTS; i++)
		if (IGQ_Alive(i, bs) && botstates[i]->inventory[INVENTORY_QUAD] > 0) { igq.holder[t] = i; break; }
	return igq.holder[t];
}

/* BotLongTermGoal: a quad run, the push (holder and escorts) */
int IG_QuadGoal(bot_state_t *bs, bot_goal_t *goal)
{
	int c = bs->client, t, h, tt, role;
	float now = FloatTime();
	bot_goal_t *theirs, *ours;

	if (c < 0 || c >= MAX_CLIENTS) return 0;
	igq_state[c] = 0;
	if (!IGQ_On(bs) || !IGQ_Find() || BotIsDead(bs)) return 0;
	if (BotCTFCarryingFlag(bs) && !LibVarValue("ig_quadany", "0")) return 0;
	t = BotTeam(bs) == TEAM_RED ? 0 : 1;
	theirs = t == 0 ? &ctf_blueflag : &ctf_redflag;
	ours = t == 0 ? &ctf_redflag : &ctf_blueflag;
	role = IG_Role(c);
	IGQ_Look(bs, t);
	if (LibVarValue("ig_quadarmed", "0") && igq.goal.number > 0 && !IGQ_Armed(bs) &&
		!(now < igq.groupuntil[t] && igq.runner[t] >= 0 && role == IGR_ATTACK))
		trap_BotSetAvoidGoalTime(bs->gs, igq.goal.number, 2);	/* (ig_quadarmed: not armed, keeps off it) */

	if (BotCTFCarryingFlag(bs)) {	/* the carrier's detour for the quad (ig_quadany) */
		int toq, qhome, home;
		if (bs->inventory[INVENTORY_QUAD] > 0 || !IGQ_Up(bs, t) || bs->areanum <= 0 || !ours->areanum) return 0;
		if (Distance(bs->origin, igq.goal.origin) < 40) { igq.gone[t] = now; IGQ_Log(bs, "carrier: on the spot, gone"); return 0; }
		toq = igq.goal.areanum == bs->areanum ? 1 : trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, igq.goal.areanum, TFL_DEFAULT);
		qhome = trap_AAS_AreaTravelTimeToGoalArea(igq.goal.areanum, igq.goal.origin, ours->areanum, TFL_DEFAULT);
		home = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, ours->areanum, TFL_DEFAULT);
		if (toq <= 0 || qhome <= 0 || home <= 0 || toq > LibVarValue("ig_quadfcreach", "4") * 100) return 0;
		if (toq + qhome > home + LibVarValue("ig_quadfcdetour", "3") * 100) return 0;
		static float logged[MAX_CLIENTS];
		if (LibVarValue("ig_quadlog", "0") && (now - logged[c] > 10 || now < logged[c])) logged[c] = now, IGQ_Log(bs, va("carrier: detour for the quad, %d + %d against %d", toq, qhome, home));
		IGQ_Point(goal, igq.goal.origin, igq.goal.areanum);
		igq_state[c] = 5;
		return 1;
	}

	/* the push */
	h = IGQ_Holder(bs, t);
	if (h >= 0) {
		int theirhome = (t == 0 ? bs->blueflagstatus : bs->redflagstatus) == 0;
		if (igq.runner[t] >= 0) { igq.gone[t] = now; igq.runner[t] = -1; IGQ_Log(botstates[h], "push: took the quad"); }
		if (!theirhome) return 0;
		if (h == c) {	/* the holder: into their base, fighting */
			memcpy(goal, theirs, sizeof(*goal));
			igq_state[c] = 3;
			return 1;
		}
		if (bs->ltgtype == LTG_RETURNFLAG || role == IGR_DEFEND || IG_Runner(bs)) return 0;
		if (role == IGR_MID && (t == 0 ? bs->redflagstatus : bs->blueflagstatus) != 0) return 0;	/* our flag out: the midfielder's own jobs */
		if (role != IGR_ATTACK && role != IGR_MID) return 0;
		if (Distance(botstates[h]->origin, theirs->origin) < LibVarValue("ig_pushnear", "800")) return 0;	/* there: play on */
		tt = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, botstates[h]->areanum, TFL_DEFAULT);
		if (tt <= 0 || tt > LibVarValue("ig_pushreach", "12") * 100 || botstates[h]->areanum <= 0) return 0;
		IGQ_Point(goal, botstates[h]->origin, botstates[h]->areanum);
		igq_state[c] = 4;
		return 1;
	}

	/* a run under way */
	if (igq.runner[t] >= 0) {
		if (!IGQ_Alive(igq.runner[t], bs) || now > igq.rununtil[t]) {
			if (IGQ_Alive(igq.runner[t], bs)) {
				aas_entityinfo_t qe;
				bot_state_t *r = botstates[igq.runner[t]];
				if (igq.ent) BotEntityInfo(igq.ent, &qe);
				{	/* the route's next moves from where it stopped */
					int a = r->areanum, k, rtt, rn; vec3_t o; char mv[128] = ""; aas_reachability_t rr;
					VectorCopy(r->origin, o);
					for (k = 0; k < 4 && a > 0 && a != igq.goal.areanum; k++) {
						if (!AAS_AreaRouteToGoalArea(a, o, igq.goal.areanum, TFL_DEFAULT, &rtt, &rn) || !rn) break;
						AAS_ReachabilityFromNum(rn, &rr);
						Q_strcat(mv, sizeof(mv), va(" %d(%.0f %.0f %.0f)", rr.traveltype & TRAVELTYPE_MASK, rr.end[0], rr.end[1], rr.end[2]));
						VectorCopy(rr.end, o); a = rr.areanum;
					}
					IGQ_Log(r, va("run: route from there:%s", mv));
				}
				IGQ_Log(r, va("run: gave up (time) at %.0f %.0f %.0f area %d goalarea %d goal %.0f %.0f %.0f tt %d dist %.0f node %s there %d ltg %d",
					r->origin[0], r->origin[1], r->origin[2], r->areanum, igq.goal.areanum, igq.goal.origin[0], igq.goal.origin[1], igq.goal.origin[2],
					trap_AAS_AreaTravelTimeToGoalArea(r->areanum, r->origin, igq.goal.areanum, TFL_DEFAULT), Distance(r->origin, igq.goal.origin),
					r->ainode == AINode_Seek_LTG ? "seek" : r->ainode == AINode_Seek_NBG ? "nearby" : r->ainode == AINode_Battle_Retreat ? "retreat" :
					r->ainode == AINode_Battle_Fight ? "fight" : r->ainode == AINode_Battle_NBG ? "fight-item" : r->ainode == AINode_Battle_Chase ? "chase" : "other",
					igq.ent ? qe.valid : -1, r->ltgtype));
			}
			else IGQ_Log(bs, "run: the runner died");
			igq.runner[t] = -1;
		}
		else if (igq.runner[t] == c) {
			if (LibVarValue("ig_quadarmed", "0") && !IGQ_Armed(bs) && !(now < igq.groupuntil[t])) {
				IGQ_Log(bs, "run: no longer armed, gave up");
				igq.runner[t] = -1;
				return 0;
			}
			if (LibVarValue("ig_quadlog", "0") >= 2) {	/* a trace of the run, every think */
				static float last[MAX_CLIENTS];
				if (now - last[c] >= 0.25f || now < last[c]) {
					last[c] = now;
					IGQ_Log(bs, va("trace %.0f %.0f %.0f vel %.0f %.0f %.0f area %d node %s",
						bs->origin[0], bs->origin[1], bs->origin[2], bs->cur_ps.velocity[0], bs->cur_ps.velocity[1], bs->cur_ps.velocity[2], bs->areanum,
						bs->ainode == AINode_Seek_LTG ? "seek" : bs->ainode == AINode_Seek_NBG ? "nearby" : bs->ainode == AINode_Battle_Retreat ? "retreat" :
						bs->ainode == AINode_Battle_Fight ? "fight" : bs->ainode == AINode_Battle_NBG ? "fight-item" : bs->ainode == AINode_Battle_Chase ? "chase" : "other"));
				}
			}
			if (LibVarValue("ig_quadtime", "0") && IGQ_UpAt(bs, t) > 0 && now < IGQ_UpAt(bs, t) + LibVarValue("ig_quadwait", "4") &&
				Distance(bs->origin, igq.goal.origin) < 200) {	/* early (ig_quadtime): wait on the spot */
				IGQ_Point(goal, igq.goal.origin, igq.goal.areanum);
				igq_state[c] = 1;
				return 1;
			}
			if (Distance(bs->origin, igq.goal.origin) < 40) {	/* on the spot and no quad: it is gone (Grunt stood there 12 s) */
				igq.gone[t] = now;
				IGQ_Log(bs, "run: on the spot, gone");
				igq.runner[t] = -1;
				return 0;
			}
			if (igq.gone[t] > igq.up[t] && igq.gone[t] > igq.rununtil[t] - 30 && Distance(bs->origin, igq.goal.origin) < 400) {
				IGQ_Log(bs, "run: gone when it got there");
				igq.runner[t] = -1;
				return 0;
			}
			IGQ_Point(goal, igq.goal.origin, igq.goal.areanum);	/* a plain point: the item goal stalled ~200 units short */
			igq_state[c] = 1;
			return 1;
		}
		else if (now < igq.groupuntil[t] && role == IGR_ATTACK && !IG_Runner(bs) && bs->ltgtype != LTG_RETURNFLAG) {
			bot_state_t *r = botstates[igq.runner[t]];
			tt = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, igq.goal.areanum, TFL_DEFAULT);
			if (tt > 0 && tt <= LibVarValue("ig_quadreach", "10") * 100 && r->areanum > 0) {
				IGQ_Point(goal, r->origin, r->areanum);
				igq_state[c] = 2;
				return 1;
			}
		}
		return 0;
	}

	/* a new run? */
	if (now - igq_check[c] < LibVarValue("ig_quadevery", "2") && now >= igq_check[c]) return 0;
	igq_check[c] = now;
	if (role != IGR_ATTACK && role != IGR_MID) return 0;
	if ((IG_Runner(bs) && !LibVarValue("ig_quadany", "0")) || bs->ltgtype == LTG_RETURNFLAG || !IGQ_Armed(bs)) return 0;
	if (role == IGR_MID && (t == 0 ? bs->redflagstatus : bs->blueflagstatus) != 0) return 0;
	tt = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, igq.goal.areanum, TFL_DEFAULT);
	if (tt <= 0 || tt > LibVarValue("ig_quadreach", "10") * 100) return 0;
	if (!IGQ_Up(bs, t) && !(LibVarValue("ig_quadtime", "0") && IGQ_UpAt(bs, t) <= now + tt / 100.0f)) return 0;	/* (on time: there by then) */
	{
		float lean = 0.5f + ((c * 2654435761u) >> 22 & 1023) / 1023.0f;	/* a lean of its own, 0.5..1.5 */
		if (random() >= LibVarValue("ig_quadchance", "0.3") * lean) return 0;
	}
	igq.runner[t] = c;
	igq.rununtil[t] = now + tt / 100.0f + 5;
	if (IGQ_UpAt(bs, t) + LibVarValue("ig_quadwait", "4") + 1 > igq.rununtil[t]) igq.rununtil[t] = IGQ_UpAt(bs, t) + LibVarValue("ig_quadwait", "4") + 1;
	igq.groupuntil[t] = random() < LibVarValue("ig_quadgroup", "0.4") ? igq.rununtil[t] : 0;
	IGQ_Log(bs, igq.groupuntil[t] ? "run: group" : "run: alone");
	IGQ_Point(goal, igq.goal.origin, igq.goal.areanum);	/* a plain point: the item goal stalled ~200 units short */
	igq_state[c] = 1;
	(void) ours;
	return 1;
}

/* a bot on a quad run keeps going: no item detours, it shoots on the move (retreat, not stand and fight) */
int IG_QuadRun(bot_state_t *bs)
{
	int t;

	if (!IGQ_On(bs) || bs->client < 0 || bs->client >= MAX_CLIENTS) return 0;
	t = BotTeam(bs) == TEAM_RED ? 0 : 1;
	return igq.runner[t] == bs->client && FloatTime() <= igq.rununtil[t];
}

/* the quad holder fights: no grab-and-go, never the runner */
int IG_QuadHolding(bot_state_t *bs)
{
	return IGQ_On(bs) && bs->inventory[INVENTORY_QUAD] > 0;
}

/* for the chase line */
const char *IG_QuadState(int client)
{
	static const char *const s[6] = { NULL, "quad run", "quad run: with the group", "push: with the quad", "push: escort the quad", "quad on the way home" };

	return client >= 0 && client < MAX_CLIENTS && igq_state[client] > 0 && igq_state[client] < 6 ? s[igq_state[client]] : NULL;
}
