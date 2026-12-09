/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_ra.c -- the red armour for whoever is near (libvar ig_raany, off; B7, Billy 2026-12-08/09: any bot
 * that is close and knows it is up should get it; a carrier only if it is on its way home).
 *
 * On q2ctf1 the red armour (64 368 -144) was taken 15.5 times a 10-minute match (it is back 20 s after a pickup: up to
 * 30), 186 pickups in 12 matches: most on armour errands (re-arm / top-up, attackers and midfielders), 21 as the stock
 * nearby item (within 1.5 s of route; 1 s on an arm trip).
 *
 * A bot knows it is up from having seen it there: in front of it (90 degrees each side), within ig_rasee (1500)
 * units, in the clear -- the item's entity sent this frame (a taken item is not sent), as the quad's look
 * (ai_ig_quad.c). Seen taken (the spot in sight, no item) it is gone to that bot until seen again; a sighting
 * counts for ig_raaware (15) s. Then, if its route there and on to its task's goal costs at most ig_radetour (300,
 * 1/100 s) more than the task's route (no task goal: 3 s there), it goes for it, the task after. A carrier: only
 * on its way home -- at most ig_radetourfc (150) more, and no farther from home there than it is now. Not: the
 * runner going in for the flag, a carrier on its capture dash, a defender locked on to their carrier, the chase
 * run, a quad run. Kept till touched, seen gone, or ig_ratime (6) s. ig_ralog 1: igra lines. */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_dmnet.h"
#include "ai_ig.h"
#include "ai_ig_mem.h"
#include "inv.h"
#include "../botlib/be_ig_hook.h"

#define IGRA_MAX 4

static struct { int n, ent[IGRA_MAX], map; bot_goal_t g[IGRA_MAX]; } igra;
static struct { float up[IGRA_MAX], gone[IGRA_MAX], look, until; int on; } igrb[MAX_CLIENTS];

static void IGRA_Find(void)
{
	int i = -1, k;
	bot_goal_t g;

	igra.n = 0;
	while (igra.n < IGRA_MAX && (i = trap_BotGetLevelItemGoal(i, "Body Armor", &g)) >= 0)
		if (g.areanum > 0) { igra.g[igra.n] = g; igra.ent[igra.n] = 0; igra.n++; }
	for (k = 0; k < MAX_CLIENTS; k++) memset(&igrb[k], 0, sizeof(igrb[k]));
}

static void IGRA_Log(bot_state_t *bs, const char *what, int k)
{
	if (LibVarValue("ig_ralog", "0"))
		BotAI_Print(PRT_MESSAGE, "igra %d %.1f %s %d at %.0f %.0f %.0f\n", bs->client, FloatTime(), what, k, bs->origin[0], bs->origin[1], bs->origin[2]);
}

static void IGRA_Look(bot_state_t *bs)
{
	int c = bs->client, k, i;
	float now = FloatTime();
	vec3_t d, ang, mid;
	bsp_trace_t tr;
	aas_entityinfo_t e;

	if (now - igrb[c].look < 0.2f && now >= igrb[c].look) return;
	igrb[c].look = now;
	for (k = 0; k < igra.n; k++) {
		VectorCopy(igra.g[k].origin, mid);
		mid[2] += 8;
		VectorSubtract(mid, bs->eye, d);
		if (VectorLength(d) > LibVarValue("ig_rasee", "1500")) continue;
		vectoangles(d, ang);
		if (!InFieldOfVision(bs->viewangles, 90, ang)) continue;
		BotAI_Trace(&tr, bs->eye, NULL, NULL, mid, bs->client, CONTENTS_SOLID);
		if (tr.fraction < 1) continue;
		if (!igra.ent[k]) {
			for (i = MAX_CLIENTS; i < 1024; i++) {
				BotEntityInfo(i, &e);
				if (e.valid && Distance(e.origin, igra.g[k].origin) < 32) { igra.ent[k] = i; break; }
			}
		}
		if (igra.ent[k]) BotEntityInfo(igra.ent[k], &e);
		if (igra.ent[k] && e.valid) igrb[c].up[k] = now;
		else igrb[c].gone[k] = now;
	}
}

int IG_RedArmourGoal(bot_state_t *bs, bot_goal_t *goal)
{
	int c = bs->client, k, best = -1, t, t0, t2, d, bestd = 0, carrier, lim;
	float now = FloatTime();
	bot_goal_t task, *own;

	if (gametype != GT_CTF || !LibVarValue("ig_raany", "0") || c < 0 || c >= MAX_CLIENTS || bs->areanum <= 0) return 0;
	if (igra.map != IG_AASNumAreas()) { igra.map = IG_AASNumAreas(); IGRA_Find(); }
	if (!igra.n) return 0;
	if (now < igrb[c].until - 60) memset(&igrb[c], 0, sizeof(igrb[c]));	/* a new map's clock */
	IGRA_Look(bs);
	if (IG_GrabAndGo(bs) || IG_CarrierDash(bs) || IG_FCLocked(bs) || IG_FCChaseRun(bs) || IG_QuadRun(bs)) { igrb[c].on = 0; return 0; }
	/* under way: till touched, seen gone or the time is up */
	if (igrb[c].on) {
		k = igrb[c].on - 1;
		if (trap_BotTouchingGoal(bs->origin, &igra.g[k]) || igrb[c].gone[k] > igrb[c].up[k] || now > igrb[c].until) {
			IGRA_Log(bs, trap_BotTouchingGoal(bs->origin, &igra.g[k]) ? "reached" : igrb[c].gone[k] > igrb[c].up[k] ? "seen gone" : "timeout", k);
			igrb[c].on = 0;
			trap_BotSetAvoidGoalTime(bs->gs, igra.g[k].number, 5);
			return 0;
		}
		*goal = igra.g[k];
		return 1;
	}
	carrier = BotCTFCarryingFlag(bs);
	own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : &ctf_blueflag;
	if (carrier) { if (!own->areanum) return 0; task = *own; }
	else if (!IG_ArmTaskGoal(bs, &task)) task.areanum = 0;
	lim = carrier ? LibVarValue("ig_radetourfc", "150") : LibVarValue("ig_radetour", "300");
	for (k = 0; k < igra.n; k++) {
		if (igrb[c].up[k] <= igrb[c].gone[k] || now - igrb[c].up[k] > LibVarValue("ig_raaware", "15")) continue;
		t = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, igra.g[k].areanum, bs->tfl);
		if (t <= 0) continue;
		if (task.areanum > 0) {
			t0 = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, task.areanum, bs->tfl);
			t2 = trap_AAS_AreaTravelTimeToGoalArea(igra.g[k].areanum, igra.g[k].origin, task.areanum, bs->tfl);
			if (t0 <= 0 || t2 <= 0) continue;
			if (carrier && t2 > t0) continue;	/* (a carrier: no farther from home) */
			d = t + t2 - t0;
		} else d = t;
		if (d > lim) continue;
		if (best < 0 || d < bestd) { best = k; bestd = d; }
	}
	if (best < 0) return 0;
	igrb[c].on = best + 1;
	igrb[c].until = now + LibVarValue("ig_ratime", "6");
	if (LibVarValue("ig_ralog", "0"))
		BotAI_Print(PRT_MESSAGE, "igra %d %.1f go %d detour %d carrier %d ltg %d at %.0f %.0f %.0f\n", c, now, best, bestd, carrier, bs->ltgtype, bs->origin[0], bs->origin[1], bs->origin[2]);
	*goal = igra.g[best];
	return 1;
}

/* for the chase line */
const char *IG_RedArmourState(int client)
{
	return client >= 0 && client < MAX_CLIENTS && igrb[client].on && LibVarValue("ig_raany", "0") ? "red armour" : NULL;
}
