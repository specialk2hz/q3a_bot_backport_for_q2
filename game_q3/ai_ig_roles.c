/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_roles.c -- CTF roles by share (libvar ig_roles; Billy, 2026-12-02).
 *
 * The stock team leader orders by the flags' state, in shares that change with it: both flags home, passive, half the
 * team defends -- 3 of 5, which Billy saw as turtling. Here each team's bots hold one of three roles, in the same
 * shares at every team size: defenders ig_roledefend (0.25), midfielders ig_rolemid (0.25), the rest attack; each
 * rounded (at least one midfielder from 3 a side), so 4 a side is 1/1/2, 5 is 1/1/3, 6 is 2/1/3 (option A, chosen
 * from the way people play: one defender, a middle, the rest on offence). Humans count in the team's size and play
 * as they like; only bots get roles. A bot keeps its role across lives; the roles are recounted when the team's
 * size changes. The stock leader's orders are skipped while roles are on.
 *   defender: defends our flag (the stock defend task);
 *   attacker: goes for their flag (get flag) while it is home; otherwise the stock choices;
 *   midfielder: roams the middle of the map -- areas about as far by route from both stands (ig_midband 0.25 of
 *     the two times' sum), outside both bases -- a new spot on arrival or every ig_midtime (5) s, never parked;
 *     re-arms through the errands (B2); hunts an enemy carrier it has seen (IG_HuntGoal). */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_ig.h"
#include "ai_ig_mem.h"
#include "../botlib/be_ig_hook.h"

extern bot_state_t *botstates[MAX_CLIENTS];

static int igrole[MAX_CLIENTS];	/* IGR_* */
static int igrole_size[2];
static float igrole_time;

int IG_RolesOn(void)
{
	return gametype == GT_CTF && LibVarValue("ig_roles", "0");
}

int IG_Role(int client)
{
	return client >= 0 && client < MAX_CLIENTS ? igrole[client] : IGR_NONE;
}

const char *IG_RoleName(int role)
{
	return role == IGR_DEFEND ? "defender" : role == IGR_MID ? "midfield" : role == IGR_ATTACK ? "attacker" : "";
}

/* recount: the shares of each team's size; bots without a role, or in a role over its count, fill the others */
static void IG_RolesAssign(void)
{
	int t, i, n, want[4], have[4], r, bots[MAX_CLIENTS], nb;
	aas_entityinfo_t ent;

	for (t = 0; t < 2; t++) {
		int team = t == 0 ? TEAM_RED : TEAM_BLUE;
		bot_state_t *any = NULL;

		n = nb = 0;
		for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {
			if (botstates[i] && botstates[i]->inuse && BotTeam(botstates[i]) == team) { any = botstates[i]; bots[nb++] = i; }
		}
		if (!any) continue;
		for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {	/* the team's size, humans included */
			BotEntityInfo(i, &ent);
			if (!ent.valid) continue;
			if (i == any->client || BotSameTeam(any, i)) n++;
		}
		want[IGR_DEFEND] = (int) (n * LibVarValue("ig_roledefend", "0.25") + 0.5);
		want[IGR_MID] = (int) (n * LibVarValue("ig_rolemid", "0.25") + 0.5);
		if (n >= 3 && want[IGR_MID] < 1) want[IGR_MID] = 1;
		if (want[IGR_DEFEND] + want[IGR_MID] > nb) {	/* fewer bots than support roles: defence first */
			want[IGR_DEFEND] = nb < want[IGR_DEFEND] ? nb : want[IGR_DEFEND];
			want[IGR_MID] = nb - want[IGR_DEFEND] < want[IGR_MID] ? nb - want[IGR_DEFEND] : want[IGR_MID];
		}
		want[IGR_ATTACK] = nb - want[IGR_DEFEND] - want[IGR_MID];
		if (n == igrole_size[t] && nb) {	/* same size: only bots without a role get one */
			int missing = 0;
			for (i = 0; i < nb; i++) if (!igrole[bots[i]]) missing = 1;
			if (!missing) continue;
		}
		igrole_size[t] = n;
		have[IGR_DEFEND] = have[IGR_MID] = have[IGR_ATTACK] = 0;
		for (i = 0; i < nb; i++) {	/* keep roles that fit */
			r = igrole[bots[i]];
			if (r > IGR_NONE && r <= IGR_ATTACK && have[r] < want[r]) have[r]++;
			else igrole[bots[i]] = IGR_NONE;
		}
		for (i = 0; i < nb; i++) {	/* fill: defence, the middle, then attack */
			if (igrole[bots[i]]) continue;
			for (r = IGR_DEFEND; r <= IGR_ATTACK; r++)
				if (have[r] < want[r]) { igrole[bots[i]] = r; have[r]++; break; }
			if (!igrole[bots[i]]) igrole[bots[i]] = IGR_ATTACK;
		}
		if (LibVarValue("ig_rolelog", "0"))
			BotAI_Print(PRT_MESSAGE, "igroles team %d size %d bots %d: defend %d mid %d attack %d\n", team, n, nb, want[IGR_DEFEND], want[IGR_MID], want[IGR_ATTACK]);
	}
}

/* each think, before the AI: the role's standing task */
void IG_RolesThink(bot_state_t *bs)
{
	int c = bs->client;
	float now = FloatTime();
	bot_goal_t *own;

	if (!IG_RolesOn() || c < 0 || c >= MAX_CLIENTS) return;
	if (now - igrole_time >= 1 || now < igrole_time) { igrole_time = now; IG_RolesAssign(); }
	if (BotIsDead(bs) || BotCTFCarryingFlag(bs)) return;
	own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : &ctf_blueflag;
	switch (igrole[c]) {
	case IGR_DEFEND:
		if (bs->ltgtype != LTG_DEFENDKEYAREA || bs->teamgoal.areanum != own->areanum) {
			memcpy(&bs->teamgoal, own, sizeof(bot_goal_t));
			bs->ltgtype = LTG_DEFENDKEYAREA;
			bs->teamgoal_time = now + TEAM_DEFENDKEYAREA_TIME;
			bs->defendaway_time = 0;
			bs->ordered = true;
			bs->decisionmaker = c;
		}
		break;
	case IGR_ATTACK:
		/* their flag home: get it; otherwise (our carrier has it) the stock choices -- escort, return */
		if ((BotTeam(bs) == TEAM_RED ? bs->blueflagstatus : bs->redflagstatus) == 0 && bs->ltgtype != LTG_GETFLAG) {
			bs->ltgtype = LTG_GETFLAG;
			bs->teamgoal_time = now + CTF_GETFLAG_TIME;
			bs->ordered = true;
			bs->decisionmaker = c;
		}
		break;
	case IGR_MID:
		if (bs->ltgtype == LTG_DEFENDKEYAREA || bs->ltgtype == LTG_GETFLAG) bs->ltgtype = 0;	/* (its goal: IG_MidGoal) */
		break;
	}
}

/* the middle: spots listed once a map */
#define IGM_SPOTS 96
static struct { int n, area[IGM_SPOTS]; vec3_t p[IGM_SPOTS]; int builtfor; } igmid;
static struct { int spot; float until; } igmidbot[MAX_CLIENTS];

static void IG_MidSpots(void)
{
	static int cand[4096];
	int a, n = IG_AASNumAreas(), nc = 0, tr, tb, k;
	vec3_t p;
	float band = LibVarValue("ig_midband", "0.25"), base = LibVarValue("ig_basetime", "4") * 100;

	for (a = 1; a < n; a++) {
		if (!IG_AASStandPoint(a, p)) continue;
		tr = trap_AAS_AreaTravelTimeToGoalArea(a, p, ctf_redflag.areanum, TFL_DEFAULT);
		tb = trap_AAS_AreaTravelTimeToGoalArea(a, p, ctf_blueflag.areanum, TFL_DEFAULT);
		if (tr <= base || tb <= base) continue;
		if (abs(tr - tb) > band * (tr + tb)) continue;
		if (nc < 4096) cand[nc++] = a;
	}
	igmid.n = 0;
	for (k = 0; k < IGM_SPOTS && k < nc; k++) {
		a = cand[(int) ((float) k * nc / (nc < IGM_SPOTS ? nc : IGM_SPOTS))];
		igmid.area[k] = a;
		IG_AASStandPoint(a, igmid.p[k]);
		igmid.n++;
	}
	igmid.builtfor = ctf_redflag.areanum * 65536 + n;
	if (LibVarValue("ig_rolelog", "0")) BotAI_Print(PRT_MESSAGE, "igroles mid spots %d (of %d)\n", igmid.n, nc);
}

int IG_MidGoal(bot_state_t *bs, bot_goal_t *goal)
{
	int c = bs->client, i, best = -1, tt;
	float now = FloatTime(), score, bestscore = 0;

	if (!IG_RolesOn() || c < 0 || c >= MAX_CLIENTS || igrole[c] != IGR_MID || BotCTFCarryingFlag(bs)) return 0;
	if (!ctf_redflag.areanum || !ctf_blueflag.areanum) return 0;
	if (igmid.builtfor != ctf_redflag.areanum * 65536 + IG_AASNumAreas()) IG_MidSpots();
	if (!igmid.n) return 0;
	if (now < igmidbot[c].until - 60) igmidbot[c].until = 0;	/* a new map's clock */
	if (igmidbot[c].spot >= igmid.n) igmidbot[c].until = 0;
	if (now > igmidbot[c].until || Distance(bs->origin, igmid.p[igmidbot[c].spot]) < 96) {
		for (i = 0; i < igmid.n; i++) {
			tt = bs->areanum > 0 ? trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, igmid.area[i], bs->tfl) : 0;
			if (tt <= 0) continue;
			score = tt + 300 * random();
			if (Distance(igmid.p[i], bs->origin) < 300) score += 400;	/* somewhere else: keep moving */
			if (best < 0 || score < bestscore) { best = i; bestscore = score; }
		}
		if (best < 0) {
			if (!igmidbot[c].until) return 0;
		} else {
			igmidbot[c].spot = best;
			igmidbot[c].until = now + LibVarValue("ig_midtime", "5");
		}
	}
	memset(goal, 0, sizeof(*goal));
	VectorCopy(igmid.p[igmidbot[c].spot], goal->origin);
	goal->areanum = igmid.area[igmidbot[c].spot];
	VectorSet(goal->mins, -8, -8, -8);
	VectorSet(goal->maxs, 8, 8, 8);
	return 1;
}
