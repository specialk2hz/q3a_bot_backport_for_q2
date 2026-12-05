/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_route.c -- routes between the CTF bases (libvar ig_altroutes, off; Billy, 2026-12-04: the bots
 * always take the one fast route on q2ctf1 and never the water route; he wants them to change route when it makes
 * sense, with no rule that forces one).
 *
 * Quake III has alternate routes: AAS_AlternativeRouteGoals lists waypoints on the different ways between two points
 * (areas off the shortest route, by cluster and view portals, with the extra time each costs), and a bot sent for
 * the enemy flag, returning ours, or carrying the flag from right at the stand, may first go through one of them,
 * picked at random (BotGetAlternateRouteGoal, BotAlternateRoute). They are worked out only for Team Arena's modes,
 * from the neutral flag to each base; for two-flag CTF the list is empty and the calls do nothing.
 *   ig_altroutes 1: the waypoints for two-flag CTF, base to base (into red's base: from blue's stand to red's, and
 *     the other way), worked out once a map; the bots do not use them (the stock calls still find none). With
 *     ig_routelog 1 each run is logged (below) -- the baseline.
 *   ig_altroutes 2: the bots use them, as Quake III does (a random waypoint).
 *   ig_altroutes 3: the bots pick one by the situation (step 2, below).
 * ig_routelog 1: the waypoints at map load (igaltroute <team> <i> <x y z> extra <s> swim <0/1>), and each run -- a
 * bot going for their flag, or carrying it home -- when it ends (igroute <client> <time> <attack|carry> <s> <how>
 * swim <0/1> via <waypoints passed, within ig_routenear (200) units, or ->) cross <x y z where it first crossed the
 * middle, halfway between the stands> <swimming there 0/1, -1 not crossed>). */
#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_ig.h"
#include "ai_ig_mem.h"
#include "../botlib/be_ig_hook.h"

#define MAX_ALTROUTEGOALS 32	/* as ai_dmq3.c */
extern aas_altroutegoal_t red_altroutegoals[MAX_ALTROUTEGOALS], blue_altroutegoals[MAX_ALTROUTEGOALS];
extern int red_numaltroutegoals, blue_numaltroutegoals;

static int igar_builtfor;
static int igar_swim[2][MAX_ALTROUTEGOALS];

/* The ways across the middle (ig_altroutefind 1, the default): Quake III's finder looks only at cluster and view
 * portal areas, floods the ones it keeps into connected groups and takes the area nearest each group's centre: on
 * q2ctf1 the water passage joins the upper route's group, and no waypoint is in the water. Here: the areas whose
 * centres lie within ig_waysband (96) units of the middle (the plane halfway between the stands) on a route between
 * them no more than ig_waysmax (1.25) times the direct one, grouped where they lie within ig_wayslink (256) units of
 * each other and ig_wayszlink (64) in height (a passage under another stays apart; water areas at any depth), one waypoint each -- its area quickest through. */
static int IG_WaysFind(int t, aas_altroutegoal_t *out, int max)
{
	static int cand[4096], grp[4096], tt[4096], wet[4096];
	bot_goal_t *from = t == 0 ? &ctf_blueflag : &ctf_redflag, *to = t == 0 ? &ctf_redflag : &ctf_blueflag;
	aas_areainfo_t ai;
	vec3_t ax, mid, d;
	float band = LibVarValue("ig_waysband", "96"), link = LibVarValue("ig_wayslink", "256"), zlink = LibVarValue("ig_wayszlink", "64"), pr;
	int n = 0, a, i, j, g, ng = 0, direct, t1, t2, best, changed, nareas = IG_AASNumAreas();

	direct = trap_AAS_AreaTravelTimeToGoalArea(from->areanum, from->origin, to->areanum, TFL_DEFAULT);
	if (direct <= 0) return 0;
	VectorSubtract(to->origin, from->origin, ax);
	ax[2] = 0;
	VectorNormalize(ax);
	VectorAdd(to->origin, from->origin, mid);
	VectorScale(mid, 0.5f, mid);
	for (a = 1; a < nareas && n < 4096; a++) {
		trap_AAS_AreaInfo(a, &ai);
		VectorSubtract(ai.center, mid, d);
		pr = d[0] * ax[0] + d[1] * ax[1];
		if (pr < -band || pr > band) continue;
		t1 = trap_AAS_AreaTravelTimeToGoalArea(from->areanum, from->origin, a, TFL_DEFAULT);
		t2 = trap_AAS_AreaTravelTimeToGoalArea(a, ai.center, to->areanum, TFL_DEFAULT);
		if (t1 <= 0 || t2 <= 0 || t1 + t2 > direct * LibVarValue("ig_waysmax", "1.25")) continue;
		cand[n] = a; tt[n] = t1 + t2; grp[n] = n; wet[n] = (trap_AAS_PointContents(ai.center) & CONTENTS_WATER) ? 1 : 0; n++;
	}
	do {	/* single linkage: the smaller group number spreads */
		changed = 0;
		for (i = 0; i < n; i++) {
			vec3_t ci;
			trap_AAS_AreaInfo(cand[i], &ai); VectorCopy(ai.center, ci);
			for (j = i + 1; j < n; j++) {
				if (grp[i] == grp[j]) continue;
				trap_AAS_AreaInfo(cand[j], &ai);
				if (Distance(ci, ai.center) > link || (fabs(ci[2] - ai.center[2]) > zlink && !(wet[i] && wet[j]))) continue;	/* water: one body */
				g = grp[i] < grp[j] ? grp[i] : grp[j];
				grp[i] = grp[j] = g;
				changed = 1;
			}
		}
	} while (changed);
	for (i = 0; i < n && ng < max; i++) {	/* each group: its quickest area */
		int size = 0;
		if (grp[i] != i) continue;
		best = -1;
		for (j = 0; j < n; j++) if (grp[j] == i) { size++; if (best < 0 || tt[j] < tt[best]) best = j; }
		trap_AAS_AreaInfo(cand[best], &ai);
		VectorCopy(ai.center, out[ng].origin);
		out[ng].areanum = cand[best];
		out[ng].starttraveltime = trap_AAS_AreaTravelTimeToGoalArea(from->areanum, from->origin, cand[best], TFL_DEFAULT);
		out[ng].goaltraveltime = tt[best] - out[ng].starttraveltime;
		out[ng].extratraveltime = tt[best] > direct ? tt[best] - direct : 0;
		if (LibVarValue("ig_routelog", "0"))
			BotAI_Print(PRT_MESSAGE, "igway into %s %d at %.0f %.0f %.0f: %.1f s (direct %.1f), %d areas\n", t == 0 ? "red" : "blue", ng,
				ai.center[0], ai.center[1], ai.center[2], tt[best] / 100.0f, direct / 100.0f, size);
		ng++;
	}
	return ng;
}

/* worked out for this map, once both flags have areas (ig_altroutes 1 or 2) */
static void IG_AltRoutesBuild(void)
{
	int key, t, i;
	aas_altroutegoal_t *g;

	if (gametype != GT_CTF || !LibVarValue("ig_altroutes", "0") || !ctf_redflag.areanum || !ctf_blueflag.areanum) return;
	key = ctf_redflag.areanum * 65536 + ctf_blueflag.areanum + IG_AASNumAreas();
	if (key == igar_builtfor) return;
	igar_builtfor = key;
	if (LibVarValue("ig_altroutefind", "1")) {	/* the ways across the middle */
		red_numaltroutegoals = IG_WaysFind(0, red_altroutegoals, MAX_ALTROUTEGOALS);
		blue_numaltroutegoals = IG_WaysFind(1, blue_altroutegoals, MAX_ALTROUTEGOALS);
	}
	else {	/* Quake III's finder, base to base */
		red_numaltroutegoals = trap_AAS_AlternativeRouteGoals(ctf_blueflag.origin, ctf_blueflag.areanum,
			ctf_redflag.origin, ctf_redflag.areanum, TFL_DEFAULT, red_altroutegoals, MAX_ALTROUTEGOALS,
			ALTROUTEGOAL_CLUSTERPORTALS | ALTROUTEGOAL_VIEWPORTALS);
		blue_numaltroutegoals = trap_AAS_AlternativeRouteGoals(ctf_redflag.origin, ctf_redflag.areanum,
			ctf_blueflag.origin, ctf_blueflag.areanum, TFL_DEFAULT, blue_altroutegoals, MAX_ALTROUTEGOALS,
			ALTROUTEGOAL_CLUSTERPORTALS | ALTROUTEGOAL_VIEWPORTALS);
	}
	for (t = 0; t < 2; t++) {
		int n = t == 0 ? red_numaltroutegoals : blue_numaltroutegoals;

		for (i = 0; i < n; i++) {
			g = t == 0 ? &red_altroutegoals[i] : &blue_altroutegoals[i];
			igar_swim[t][i] = (trap_AAS_PointContents(g->origin) & CONTENTS_WATER) ? 1 : 0;
			if (LibVarValue("ig_routelog", "0"))
				BotAI_Print(PRT_MESSAGE, "igaltroute %s %d %.0f %.0f %.0f extra %.2f swim %d\n", t == 0 ? "red" : "blue", i,
					g->origin[0], g->origin[1], g->origin[2], g->extratraveltime / 100.0f, igar_swim[t][i]);
		}
	}
	if (LibVarValue("ig_routelog", "0")) {
		vec3_t p;	/* ig_routeprobex/y/z: the time between the stands through that point */
		int a, direct[2], via[2][2];

		BotAI_Print(PRT_MESSAGE, "igaltroute into red %d, into blue %d\n", red_numaltroutegoals, blue_numaltroutegoals);
		VectorSet(p, LibVarValue("ig_routeprobex", "0"), LibVarValue("ig_routeprobey", "0"), LibVarValue("ig_routeprobez", "-99999"));
		if (p[2] > -99999 && (a = BotPointAreaNum(p)) > 0) {
			direct[0] = trap_AAS_AreaTravelTimeToGoalArea(ctf_blueflag.areanum, ctf_blueflag.origin, ctf_redflag.areanum, TFL_DEFAULT);
			direct[1] = trap_AAS_AreaTravelTimeToGoalArea(ctf_redflag.areanum, ctf_redflag.origin, ctf_blueflag.areanum, TFL_DEFAULT);
			via[0][0] = trap_AAS_AreaTravelTimeToGoalArea(ctf_blueflag.areanum, ctf_blueflag.origin, a, TFL_DEFAULT);
			via[0][1] = trap_AAS_AreaTravelTimeToGoalArea(a, p, ctf_redflag.areanum, TFL_DEFAULT);
			via[1][0] = trap_AAS_AreaTravelTimeToGoalArea(ctf_redflag.areanum, ctf_redflag.origin, a, TFL_DEFAULT);
			via[1][1] = trap_AAS_AreaTravelTimeToGoalArea(a, p, ctf_blueflag.areanum, TFL_DEFAULT);
			BotAI_Print(PRT_MESSAGE, "igrouteprobe area %d: blue->red %.1f s direct, %.1f via; red->blue %.1f direct, %.1f via\n", a,
				direct[0] / 100.0f, (via[0][0] + via[0][1]) / 100.0f, direct[1] / 100.0f, (via[1][0] + via[1][1]) / 100.0f);
		}
	}
}

/* BotGetAlternateRouteGoal: Quake III's use of them -- only with ig_altroutes 2 (and its stock uses elsewhere) */
int IG_AltRoutesUse(void)
{
	if (gametype != GT_CTF) return 1;
	IG_AltRoutesBuild();
	return LibVarValue("ig_altroutes", "0") >= 2;
}

static void IG_WayWatch(bot_state_t *bs);

/* each think (ig_routelog): runs, a point every 0.25 s */
#define IGR_PTS 256
static struct {
	int kind;	/* 0 none, 1 attack (going for their flag), 2 carry */
	float start, last;
	int npts, swim, side, cswim;
	vec3_t pts[IGR_PTS], cross;	/* where it last crossed the middle (halfway between the stands), swimming or not */
} igr[MAX_CLIENTS];

static void IG_RouteEnd(bot_state_t *bs, const char *how)
{
	int c = bs->client, t, i, j, n;
	aas_altroutegoal_t *set;
	char via[256];
	float near = LibVarValue("ig_routenear", "200");

	if (igr[c].kind && FloatTime() - igr[c].start >= 2 && igr[c].npts) {
		/* an attack runs into their base, a carry into ours */
		t = (igr[c].kind == 1) == (BotTeam(bs) == TEAM_RED) ? 1 : 0;	/* 0: into red, 1: into blue */
		set = t == 0 ? red_altroutegoals : blue_altroutegoals;
		n = t == 0 ? red_numaltroutegoals : blue_numaltroutegoals;
		via[0] = 0;
		for (i = 0; i < n; i++) {
			for (j = 0; j < igr[c].npts; j++) if (Distance(igr[c].pts[j], set[i].origin) < near) break;
			if (j < igr[c].npts && strlen(via) < sizeof(via) - 8) Q_strcat(via, sizeof(via), va("%s%d", via[0] ? "," : "", i));
		}
		BotAI_Print(PRT_MESSAGE, "igroute %d %.1f %s %.1f %s %s swim %d via %s cross %.0f %.0f %.0f %d\n", c, FloatTime(), igr[c].kind == 1 ? "attack" : "carry",
			FloatTime() - igr[c].start, how, BotTeam(bs) == TEAM_RED ? "red" : "blue", igr[c].swim, via[0] ? via : "-",
			igr[c].cross[0], igr[c].cross[1], igr[c].cross[2], igr[c].side == 2 ? igr[c].cswim : -1);
	}
	igr[c].kind = 0;
}

void IG_RouteThink(bot_state_t *bs)
{
	int c = bs->client, kind;
	float now = FloatTime();

	if (c < 0 || c >= MAX_CLIENTS || gametype != GT_CTF) return;
	IG_WayWatch(bs);	/* step 2's memory (ig_altroutes 3) */
	if (!LibVarValue("ig_routelog", "0")) return;
	IG_AltRoutesBuild();
	if (now < igr[c].last) igr[c].kind = 0;	/* a new map's clock */
	if (BotIsDead(bs)) { if (igr[c].kind) IG_RouteEnd(bs, "died"); return; }
	kind = BotCTFCarryingFlag(bs) ? 2 : bs->ltgtype == LTG_GETFLAG ? 1 : 0;
	if (kind != igr[c].kind) {
		if (igr[c].kind) IG_RouteEnd(bs, igr[c].kind == 1 ? (kind == 2 ? "got" : "changed") : (kind == 0 ? "captured" : "changed"));
		/* an attack counts from our base; a carry from the pickup */
		if (kind == 1 && !IG_InOurBase(bs, bs->origin)) kind = 0;
		igr[c].kind = kind;
		igr[c].start = now;
		igr[c].npts = 0;
		igr[c].swim = 0;
		igr[c].last = 0;
		igr[c].side = 0;
		VectorClear(igr[c].cross);
	}
	if (!igr[c].kind || now - igr[c].last < 0.25f) return;
	igr[c].last = now;
	if (igr[c].npts < IGR_PTS) VectorCopy(bs->origin, igr[c].pts[igr[c].npts++]);
	if (trap_AAS_Swimming(bs->origin)) igr[c].swim = 1;
	{	/* the middle: the plane halfway between the stands, across the line between them */
		vec3_t ax, mid, d;
		float pr;
		int sd;

		VectorSubtract(ctf_blueflag.origin, ctf_redflag.origin, ax);
		ax[2] = 0;
		VectorNormalize(ax);
		VectorAdd(ctf_blueflag.origin, ctf_redflag.origin, mid);
		VectorScale(mid, 0.5f, mid);
		VectorSubtract(bs->origin, mid, d);
		pr = d[0] * ax[0] + d[1] * ax[1];
		sd = pr < 0 ? -1 : 1;
		if (igr[c].side == 0) igr[c].side = sd;
		else if (igr[c].side != 2 && sd != igr[c].side) {	/* crossed (the first crossing counts) */
			VectorCopy(bs->origin, igr[c].cross);
			igr[c].cswim = trap_AAS_Swimming(bs->origin) ? 1 : 0;
			igr[c].side = 2;
		}
	}
}

/* ---- Step 2: the way picked by the situation (ig_altroutes 3; Billy, 2026-12-05) ----
 * Where Quake III takes a random waypoint (an attack run, a return, a carry from their stand), the bot scores each
 * way across the middle and takes the cheapest:
 *   its time, from the bot through the way to where it is going (the way's own route time, s);
 *   danger: enemies its team saw within ig_waynear (500) units of the way in the last ig_waymemory (20) s,
 *     ig_waysight (1.5) s each, and mates killed there, ig_waydeath (3) s each, fading with age;
 *   crowding: ig_waycrowd (1) s for each mate already on its way through it;
 *   a lean of its own: up to +-ig_waylean (1) s per way, fixed for the bot and the map.
 * Ways more than ig_wayextra (3) s slower than the quickest are left out. ig_waysteam 1/2: one team only (the other
 * takes no waypoint), for head-to-head benches. ig_wayswho: who picks (1 carriers, 2 attackers, 4 the rest; 7). ig_routelog 1 logs each pick (igwaypick). */
#define IGW_EVENTS 128
static struct { float t; vec3_t p; int team, kind; } igw_ev[IGW_EVENTS];	/* kind 1 enemy seen, 2 mate killed */
static int igw_next;
static int igw_dead[MAX_CLIENTS];
static float igw_seen[MAX_CLIENTS], igw_deadscan;

static void IG_WayEvent(const vec3_t p, int team, int kind)
{
	igw_ev[igw_next].t = FloatTime();
	VectorCopy(p, igw_ev[igw_next].p);
	igw_ev[igw_next].team = team;
	igw_ev[igw_next].kind = kind;
	igw_next = (igw_next + 1) % IGW_EVENTS;
}

int IG_WaysOn(bot_state_t *bs)
{
	int only = (int) LibVarValue("ig_waysteam", "0");

	int who = (int) LibVarValue("ig_wayswho", "7"), mine = BotCTFCarryingFlag(bs) ? 1 : bs->ltgtype == LTG_GETFLAG ? 2 : 4;

	if (gametype != GT_CTF || LibVarValue("ig_altroutes", "0") < 3) return 0;
	if (!(who & mine)) return 0;	/* ig_wayswho: 1 carriers, 2 attackers, 4 the rest (returns) */
	return !only || (only == 1) == (BotTeam(bs) == TEAM_RED);
}

/* each think: what the team saw (its enemy, at most once a second a bot) and its mates' deaths (all bots, 5 a second) */
static void IG_WayWatch(bot_state_t *bs)
{
	float now = FloatTime();
	aas_entityinfo_t e;
	int i, team = BotTeam(bs);

	if (LibVarValue("ig_altroutes", "0") < 3) return;
	if (now < igw_deadscan) { memset(igw_ev, 0, sizeof(igw_ev)); igw_deadscan = 0; memset(igw_seen, 0, sizeof(igw_seen)); }	/* a new map */
	if (bs->enemy >= 0 && bs->enemy < MAX_CLIENTS && bs->enemyvisible_time > now - 0.3f && now - igw_seen[bs->client] >= 1) {
		BotEntityInfo(bs->enemy, &e);
		if (e.valid) { IG_WayEvent(e.origin, team, 1); igw_seen[bs->client] = now; }
	}
	if (now - igw_deadscan < 0.2f) return;
	igw_deadscan = now;
	for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {
		int dead;
		BotEntityInfo(i, &e);
		if (!e.valid) { igw_dead[i] = 0; continue; }
		dead = EntityIsDead(&e) ? 1 : 0;
		if (dead && !igw_dead[i]) IG_WayEvent(e.origin, BotSameTeam(bs, i) ? team : (team == TEAM_RED ? TEAM_BLUE : TEAM_RED), 2);
		igw_dead[i] = dead;
	}
}

extern bot_state_t *botstates[MAX_CLIENTS];

int IG_WayPick(bot_state_t *bs, int base, aas_altroutegoal_t *ways, int n)
{
	bot_goal_t *dest;
	float now = FloatTime(), mem = LibVarValue("ig_waymemory", "20"), near = LibVarValue("ig_waynear", "500");
	float cost[32], tm[32], best = 1e9f, fastest = 1e9f, age, w;
	int i, k, c = bs->client, pick = -1, t1, t2, nearest;
	char line[512];

	if (n > 32) n = 32;
	if (BotCTFCarryingFlag(bs)) dest = BotTeam(bs) == TEAM_RED ? &ctf_redflag : &ctf_blueflag;
	else dest = base == TEAM_RED ? &ctf_redflag : &ctf_blueflag;
	if (!bs->areanum || !dest->areanum) return -1;
	for (i = 0; i < n; i++) {
		t1 = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, ways[i].areanum, TFL_DEFAULT);
		t2 = trap_AAS_AreaTravelTimeToGoalArea(ways[i].areanum, ways[i].origin, dest->areanum, TFL_DEFAULT);
		tm[i] = t1 > 0 && t2 > 0 ? (t1 + t2) / 100.0f : -1;
		if (tm[i] >= 0 && tm[i] < fastest) fastest = tm[i];
	}
	for (i = 0; i < n; i++) cost[i] = tm[i];
	for (k = 0; k < IGW_EVENTS; k++) {	/* danger: each event on its nearest way */
		age = now - igw_ev[k].t;
		if (!igw_ev[k].t || age < 0 || age > mem || igw_ev[k].team != BotTeam(bs)) continue;
		w = (igw_ev[k].kind == 2 ? LibVarValue("ig_waydeath", "3") : LibVarValue("ig_waysight", "1.5")) * (1 - age / mem);
		for (i = 0, nearest = -1; i < n; i++)
			if (Distance(igw_ev[k].p, ways[i].origin) < near && (nearest < 0 || Distance(igw_ev[k].p, ways[i].origin) < Distance(igw_ev[k].p, ways[nearest].origin))) nearest = i;
		if (nearest >= 0) cost[nearest] += w;
	}
	for (k = 0; k < maxclients && k < MAX_CLIENTS; k++) {	/* crowding */
		bot_state_t *m = botstates[k];
		if (!m || !m->inuse || k == c || !BotSameTeam(bs, k) || !m->altroutegoal.areanum || m->reachedaltroutegoal_time) continue;
		for (i = 0; i < n; i++) if (Distance(m->altroutegoal.origin, ways[i].origin) < 64) cost[i] += LibVarValue("ig_waycrowd", "1");
	}
	line[0] = 0;
	for (i = 0; i < n; i++) {
		if (tm[i] < 0 || tm[i] > fastest + LibVarValue("ig_wayextra", "3")) continue;
		/* the lean: a fixed draw per bot, way and map */
		cost[i] += LibVarValue("ig_waylean", "1") * (2 * (((c * 7919 + i * 104729 + (int) ways[i].origin[0]) & 1023) / 1023.0f) - 1);
		if (cost[i] < best) { best = cost[i]; pick = i; }
		if (strlen(line) < sizeof(line) - 24) Q_strcat(line, sizeof(line), va(" %d:%.1f/%.1f", i, tm[i], cost[i]));
	}
	if (LibVarValue("ig_routelog", "0"))
		BotAI_Print(PRT_MESSAGE, "igwaypick %d %.1f %s way %d%s%s\n", c, now, BotCTFCarryingFlag(bs) ? "carry" : bs->ltgtype == LTG_GETFLAG ? "attack" : "other",
			pick, pick >= 0 && (trap_AAS_PointContents(ways[pick].origin) & CONTENTS_WATER) ? " (water)" : "", line);
	return pick;
}
