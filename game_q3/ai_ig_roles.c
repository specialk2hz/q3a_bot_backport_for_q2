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
#include "ai_dmnet.h"
#include "inv.h"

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

/* Role jobs (libvar ig_rolejobs, off; Billy, 2026-12-02: too few bots went for our flag -- in a standoff at 5 a side
 * it was our carrier, the defender, the midfielder, about one escort and one returner). Billy's plan: the defender
 * and our carrier hold our base on their own; the midfielder escorts our carrier home and, if our flag is taken,
 * cuts the enemy carrier off; the attackers go after our flag. By the flags' state:
 *   their flag home, ours taken (their carrier runs to score): attackers keep going for their flag (taking it
 *     blocks the capture, and their base is where the carrier is running); the midfielder cuts the carrier off;
 *     (ig_rolechase 1, for the bench: the attackers turn back to return instead);
 *   standoff (each team holds the other's flag): attackers and midfielders return (hunt, search); with 2+
 *     midfielders, the one nearest our carrier escorts it while it is not yet in our base;
 *   our flag home, our carrier running home: the midfielder escorts it until it is in our base (the defender takes
 *     over there); the attackers wait in their base, where our flag would be taken to (ig_rolewait 1, 0 = stock
 *     escort);
 *   our flag dropped: as before (a dropped flag close by is touched by anyone, B5).
 * The defender is unchanged: it defends our base (our carrier holds there in a standoff). */
static int igjob[MAX_CLIENTS];
static int igflag_prev[2];
static float igflag_taken[2];

int IG_Job(int client)
{
	return client >= 0 && client < MAX_CLIENTS ? igjob[client] : IGJ_NONE;
}

/* ig_jobsteam 1 or 2: one team only (red, blue), for head-to-head benches */
static int IG_TeamOnly(bot_state_t *bs, const char *var)
{
	int only = (int) LibVarValue(var, "0");

	return !only || (only == 1) == (BotTeam(bs) == TEAM_RED);
}

static int IG_JobsOn(bot_state_t *bs)
{
	return IG_RolesOn() && LibVarValue("ig_rolejobs", "0") && IG_TeamOnly(bs, "ig_jobsteam");
}

static void IG_SetTask(bot_state_t *bs, int ltg, float time)
{
	float now = FloatTime();

	if (bs->ltgtype != ltg) {
		bs->ltgtype = ltg;
		bs->teamgoal_time = now + time;
		bs->ordered = true;
		bs->decisionmaker = bs->client;
	}
	bs->owndecision_time = now + 5;	/* (the stock CTF choices -- escort, return -- wait) */
}

/* the job for this think; -1: leave the stock choice */
static int IG_ChooseJob(bot_state_t *bs, int carrier, int ourflag, int theirflag)
{
	int c = bs->client, i, near = -1, mids = 0;
	float d, best = 0;
	aas_entityinfo_t ent;

	if (igrole[c] == IGR_ATTACK) {
		if (IG_OurFlagCarried(bs) && (theirflag || (LibVarValue("ig_rolechase", "0") && IG_TeamOnly(bs, "ig_chaseteam")))) return IGJ_RETURN;
		if (!ourflag && theirflag && carrier >= 0 && LibVarValue("ig_rolewait", "1")) return IGJ_WAIT;
		return -1;
	}
	if (igrole[c] != IGR_MID) return -1;
	if (IG_OurFlagCarried(bs)) {
		if (!theirflag) return IGJ_CUTOFF;
		/* standoff: return; with 2+ midfielders, the nearest to our carrier still out escorts it */
		if (carrier >= 0) {
			BotEntityInfo(carrier, &ent);
			if (!IG_InOurBase(bs, ent.origin)) {
				for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {
					if (!botstates[i] || !botstates[i]->inuse || igrole[i] != IGR_MID || BotIsDead(botstates[i]) ||
						BotTeam(botstates[i]) != BotTeam(bs)) continue;
					mids++;
					d = Distance(botstates[i]->origin, ent.origin);
					if (near < 0 || d < best) { near = i; best = d; }
				}
				if (mids >= 2 && near == c) return IGJ_ESCORT;
			}
		}
		return IGJ_RETURN;
	}
	if (!ourflag && theirflag && carrier >= 0) {
		BotEntityInfo(carrier, &ent);
		if (!IG_InOurBase(bs, ent.origin)) return IGJ_ESCORT;
	}
	return IGJ_NONE;
}

/* each think, before the AI: the role's standing task */
void IG_RolesThink(bot_state_t *bs)
{
	int c = bs->client, t, ourflag, theirflag, job;
	float now = FloatTime();
	bot_goal_t *own;

	if (!IG_RolesOn() || c < 0 || c >= MAX_CLIENTS) return;
	if (now - igrole_time >= 1 || now < igrole_time) { igrole_time = now; IG_RolesAssign(); }
	t = BotTeam(bs) == TEAM_RED ? 0 : 1;
	ourflag = t == 0 ? bs->redflagstatus : bs->blueflagstatus;
	theirflag = t == 0 ? bs->blueflagstatus : bs->redflagstatus;
	if (ourflag && !igflag_prev[t]) igflag_taken[t] = now;	/* (when our flag left its stand: the cut-off's guess) */
	if (now < igflag_taken[t]) igflag_taken[t] = 0;	/* a new map's clock */
	igflag_prev[t] = ourflag;
	igjob[c] = IGJ_NONE;
	if (igrole[c] == IGR_DEFEND && LibVarValue("ig_deflog", "0")) {	/* diagnostic: where the defender is, each second */
		static float deflogged[MAX_CLIENTS];
		char doing[64];

		if (now - deflogged[c] >= 1 || now < deflogged[c]) {
			deflogged[c] = now;
			doing[0] = 0;
			if (!IG_ArmStatus(bs, doing, sizeof(doing))) Q_strncpyz(doing, "-", sizeof(doing));
			BotAI_Print(PRT_MESSAGE, "igdef %d %.1f dist %.0f node %s ltg %d armed %d hp %d ar %d doing %s\n", c, now, Distance(bs->origin, (t == 0 ? &ctf_redflag : &ctf_blueflag)->origin),
				BotIsDead(bs) ? "dead" : bs->ainode == AINode_Battle_Fight ? "fight" : bs->ainode == AINode_Battle_Chase ? "chase" : bs->ainode == AINode_Battle_Retreat ? "retreat" :
				bs->ainode == AINode_Battle_NBG ? "fight-item" : bs->ainode == AINode_Seek_NBG ? "nearby" : bs->ainode == AINode_Seek_LTG ? "seek" : "other",
				bs->ltgtype, IG_ArmArmed(bs), bs->inventory[INVENTORY_HEALTH], bs->inventory[INVENTORY_ARMOR], doing);
		}
	}
	if (BotIsDead(bs) || BotCTFCarryingFlag(bs)) return;
	own = t == 0 ? &ctf_redflag : &ctf_blueflag;
	job = IG_JobsOn(bs) ? IG_ChooseJob(bs, BotTeamFlagCarrier(bs), ourflag, theirflag) : -1;
	if (job >= 0) igjob[c] = job;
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
		if (job == IGJ_RETURN || job == IGJ_WAIT) { IG_SetTask(bs, LTG_RETURNFLAG, CTF_RETURNFLAG_TIME); break; }
		/* their flag home: get it; otherwise (our carrier has it) the stock choices -- escort, return */
		if (theirflag == 0 && bs->ltgtype != LTG_GETFLAG) {
			bs->ltgtype = LTG_GETFLAG;
			bs->teamgoal_time = now + CTF_GETFLAG_TIME;
			bs->ordered = true;
			bs->decisionmaker = c;
		}
		break;
	case IGR_MID:
		if (job == IGJ_RETURN) { IG_SetTask(bs, LTG_RETURNFLAG, CTF_RETURNFLAG_TIME); break; }
		if (job >= 0) {	/* its goals: IG_JobGoal, IG_HuntGoal, IG_MidGoal; no stock task */
			bs->ltgtype = 0;
			bs->owndecision_time = now + 5;
			break;
		}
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

/* The midfielder's goals for its jobs (ig_rolejobs), after the arm-up (an unarmed midfielder re-arms first):
 *  - escort: our carrier's position, so it runs with it (and fights what comes) until the carrier is in our base;
 *  - cut-off: a spot on the enemy carrier's route to their stand that the midfielder reaches first. The carrier is
 *    where the bot last saw it within ig_cutoffseen (15) s, else at our stand when our flag left it (that recently),
 *    and runs its route at route speed since. A spot is on the route if going through it costs at most a quarter
 *    more; of the spots the bot beats the carrier to (the middle's spots, then their stand), the one furthest from
 *    their stand -- the earliest meeting. A new choice every ig_cutofftime (1) s. No such spot: the hunt, then the
 *    search (B5). */
static struct { int area; vec3_t p; float until; } igcut[MAX_CLIENTS];
static int igjobgoal[MAX_CLIENTS];	/* for the chase line: the job whose goal was taken */

static void IG_PointGoal(bot_goal_t *goal, const vec3_t p, int area)
{
	memset(goal, 0, sizeof(*goal));
	VectorCopy(p, goal->origin);
	goal->areanum = area;
	VectorSet(goal->mins, -8, -8, -8);
	VectorSet(goal->maxs, 8, 8, 8);
}

static int IG_CutOffSpot(bot_state_t *bs, vec3_t out, int *outarea)
{
	igmem_t *m;
	igm_entry_t *e, *seen = NULL;
	bot_goal_t *own, *their;
	vec3_t p;
	int i, c = bs->client, t, parea, cf, cr, cx, me, best = -1, bestcx = 0, bestme = 0, n;
	float now = FloatTime(), age, window = LibVarValue("ig_cutoffseen", "15");

	if (bs->areanum <= 0) return 0;
	t = BotTeam(bs) == TEAM_RED ? 0 : 1;
	own = t == 0 ? &ctf_redflag : &ctf_blueflag;
	their = t == 0 ? &ctf_blueflag : &ctf_redflag;
	if (!own->areanum || !their->areanum) return 0;
	m = IG_Mem(c);
	for (i = 0; i < m->enemies.num; i++) {
		e = &m->enemies.entry[i];
		if (e->type == IGS_CARRIER && now - e->when <= window && (!seen || e->when > seen->when)) seen = e;
	}
	if (seen && (parea = BotPointAreaNum(seen->where)) > 0) { VectorCopy(seen->where, p); age = now - seen->when; }
	else if (igflag_taken[t] > 0 && now - igflag_taken[t] <= window) { VectorCopy(own->origin, p); parea = own->areanum; age = now - igflag_taken[t]; }
	else return 0;
	cf = trap_AAS_AreaTravelTimeToGoalArea(parea, p, their->areanum, TFL_DEFAULT);
	if (cf <= 0) return 0;
	if (igmid.builtfor != ctf_redflag.areanum * 65536 + IG_AASNumAreas()) IG_MidSpots();
	n = igmid.n;
	for (i = 0; i <= n; i++) {	/* the middle's spots, then their stand */
		int area = i < n ? igmid.area[i] : their->areanum;
		float *sp = i < n ? igmid.p[i] : their->origin;

		cr = trap_AAS_AreaTravelTimeToGoalArea(parea, p, area, TFL_DEFAULT);
		cx = i < n ? trap_AAS_AreaTravelTimeToGoalArea(area, sp, their->areanum, TFL_DEFAULT) : 0;
		if (cr <= 0 || cx < 0 || (i < n && cx == 0)) continue;
		if (cr + cx > cf * 1.25 + 100) continue;	/* off its route */
		me = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, area, bs->tfl);
		if (me <= 0 || me > cr - age * 100 + LibVarValue("ig_cutoffslack", "50")) continue;	/* it gets there first */
		if (best < 0 || cx > bestcx || (cx == bestcx && me < bestme)) { best = i; bestcx = cx; bestme = me; }
	}
	if (best < 0) return 0;
	VectorCopy(best < n ? igmid.p[best] : their->origin, out);
	*outarea = best < n ? igmid.area[best] : their->areanum;
	return 1;
}

int IG_JobGoal(bot_state_t *bs, bot_goal_t *goal)
{
	int c = bs->client, area;
	float now = FloatTime();
	aas_entityinfo_t ent;

	if (c < 0 || c >= MAX_CLIENTS) return 0;
	igjobgoal[c] = IGJ_NONE;
	if (!IG_JobsOn(bs) || BotCTFCarryingFlag(bs)) return 0;
	if (igjob[c] == IGJ_ESCORT) {
		int carrier = BotTeamFlagCarrier(bs);

		if (carrier < 0) return 0;
		BotEntityInfo(carrier, &ent);
		area = BotPointAreaNum(ent.origin);
		if (area <= 0 && botstates[carrier] && botstates[carrier]->inuse) area = botstates[carrier]->areanum;	/* (airborne: its last area) */
		if (area <= 0) return 0;
		IG_PointGoal(goal, ent.origin, area);
		igjobgoal[c] = IGJ_ESCORT;
		return 1;
	}
	if (igjob[c] == IGJ_CUTOFF) {
		if (now < igcut[c].until - 60) igcut[c].until = 0;	/* a new map's clock */
		if (now > igcut[c].until) {
			igcut[c].until = now + LibVarValue("ig_cutofftime", "1");
			if (!IG_CutOffSpot(bs, igcut[c].p, &igcut[c].area)) igcut[c].area = 0;
		}
		if (!igcut[c].area) return 0;
		IG_PointGoal(goal, igcut[c].p, igcut[c].area);
		igjobgoal[c] = IGJ_CUTOFF;
		return 1;
	}
	return 0;
}

/* for the chase line */
const char *IG_JobState(int client)
{
	if (client < 0 || client >= MAX_CLIENTS) return NULL;
	return igjobgoal[client] == IGJ_ESCORT ? "escort: our carrier" : igjobgoal[client] == IGJ_CUTOFF ? "cut off: their carrier" : NULL;
}
