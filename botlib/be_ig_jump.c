/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* be_ig_jump.c -- IG-46: running jumps across gaps bspc left out
 * (libvar ig_gapjumps, default 0; read at map load).
 *
 * q2rdm11's upper walkway has a 192-unit gap (x 1056-1247 at y ~1100, the
 * floor 390 below). Billy hops it at 700 u/s on his pad line; bspc made no
 * jump across it, so from the pad's landing east of it the routing goes back
 * through the teleporter (8.3 s) and the bots never run his line.
 *
 * Here, at load, before the routing: from the middle of each floor area, in
 * 16 directions, walk to where the floor ends (a wall first: nothing); look
 * for floor at the same height (48 below to 18 above) 40..ig_gapjumpmax (260)
 * units on; if the gap has a floor or a fall under it (not lava, slime or the
 * void) and no route already joins the two areas, fly the jump -- run speed
 * ig_gapjumpspeed (300) at the edge, the game's jump velocity, its gravity,
 * the player's box -- and if it lands on that floor, add a TRAVEL_JUMP route
 * (time: the flight + ig_gapjumpprice 0.3 s). Same-cluster only (the routing
 * ignores a route out of its cluster). The area's block of routes moves to the
 * end of the table, as IG-43's pad routes do, so no route number changes. */

#include "../game_q3/q_shared.h"
#include "l_memory.h"
#include "l_libvar.h"
#include "aasfile.h"
#include "../game_q3/botlib.h"
#include "../game_q3/be_aas.h"
#include "be_aas_funcs.h"
#include "be_interface.h"
#include "be_aas_def.h"
#include "be_aas_bsp.h"
#include "be_ig_hook.h"

#define IG_GJ_DIRS 16
#define IG_GJ_MAX  4096

typedef struct { int from; aas_reachability_t r; float gap, need; } igjump_t;

/* IG-47: a bot may take momentum jumps (TRAVEL_STRAFEJUMP) from ig_fastjumpon
 * (500) u/s and keeps the flag until it slows under ig_fastjumpoff (380), so
 * its route does not flicker between the jump and the long way round. */
static int igfj_on[MAX_CLIENTS];
static float igfj_onspd = 500, igfj_offspd = 380;
static int igfj_enabled;

/* Variety (Billy, 2026-11-28: about half lip slingshots, half strafe jumps down the stairs): every ig_fastjumproll (8) s a bot rolls whether it takes
 * momentum jumps for a while, at ig_fastjumpchance (0.5) */
static float igfj_rolled[MAX_CLIENTS];
static int igfj_take[MAX_CLIENTS];
int IG_FastJumpAllowed(int client)
{
	float now = AAS_Time();
	if (!igfj_enabled || client < 0 || client >= MAX_CLIENTS) return 0;
	/* the first ask rolls too: from 0 the first roll came 8 s into the map, no momentum jumps before it */
	if (!igfj_rolled[client] || now < igfj_rolled[client] || now - igfj_rolled[client] > LibVarValue("ig_fastjumproll", "8")) {
		igfj_rolled[client] = now > 0 ? now : 0.001f;
		igfj_take[client] = random() < LibVarValue("ig_fastjumpchance", "0.5");
	}
	return igfj_take[client];
}

int IG_FastJumpTfl(int client, const vec3_t vel)
{
	float s;
	if (!igfj_enabled || client < 0 || client >= MAX_CLIENTS) return 0;
	s = sqrt(vel[0] * vel[0] + vel[1] * vel[1]);
	if (!IG_FastJumpAllowed(client)) return 0;
	if (s >= igfj_onspd) igfj_on[client] = 1;
	else if (s < igfj_offspd) igfj_on[client] = 0;
	return igfj_on[client] ? TFL_STRAFEJUMP : 0;
}

static int IGJ_Ground(vec3_t p, float down, vec3_t floor)
{
	vec3_t a, b;
	aas_trace_t tr;

	VectorCopy(p, a); a[2] += 4;
	VectorCopy(p, b); b[2] -= down;
	tr = AAS_TraceClientBBox(a, b, PRESENCE_NORMAL, -1);
	if (tr.startsolid || tr.fraction >= 1) return 0;
	VectorCopy(tr.endpos, floor);
	return 1;
}

static int IGJ_HasRoute(int from, int to)
{
	aas_areasettings_t *s = &aasworld.areasettings[from];
	int i;

	for (i = 0; i < s->numreachableareas; i++)
		if (aasworld.reachability[s->firstreachablearea + i].areanum == to) return 1;
	return 0;
}

/* fly the jump from e along d; 1 and the landing if it comes down in area want */
static int IGJ_Fly(vec3_t e, vec3_t d, float speed, int want, vec3_t land, float *time)
{
	vec3_t pos, next, vel;
	float t, dt = 0.025f, g = aassettings.phys_gravity > 0 ? aassettings.phys_gravity : 800;
	float jv = aassettings.phys_jumpvel > 0 ? aassettings.phys_jumpvel : 270;
	aas_trace_t tr;

	VectorCopy(e, pos);
	VectorScale(d, speed, vel);
	vel[2] = jv;
	for (t = 0; t < 1.5f; t += dt) {
		VectorMA(pos, dt, vel, next);
		vel[2] -= g * dt;
		tr = AAS_TraceClientBBox(pos, next, PRESENCE_NORMAL, -1);
		if (tr.startsolid) return 0;
		if (tr.fraction < 1) {
			if (vel[2] >= 0) return 0;				/* hit a wall or a ceiling going up */
			if (!IGJ_Ground(tr.endpos, 8, land)) return 0;	/* a wall on the way down */
			*time = t + dt * tr.fraction;
			return AAS_PointAreaNum(land) == want || AAS_PointAreaNum(next) == want;
		}
		VectorCopy(next, pos);
	}
	return 0;
}

static int igsd_reach[64], igsd_num;
static vec3_t igsd_mins[64], igsd_maxs[64];	/* each drop's plat, in its top position */
static int igsd_model[64];
static int igsh_reach[32], igsh_model[32], igsh_open[32], igsh_num;	/* (open: from beside the plat, not under it) */	/* the hook routes up, and their plats */
/* ... and the way back up by the hook (libvar ig_shafthook, with ig_shaftdrop; Billy, 2026-11-30: the
 * hook takes a player in and out of q2ctf1's railgun rooms). For every drop into a shaft, its way back:
 * a grapple route from the landing to the floor it left, hooked into the ceiling over that floor
 * ig_shafthookin (12) units past the shaft's edge, pulled from the bottom's far side, so the pull ends over the floor; only
 * where the ceiling is 64+ over the floor and the line from the shaft bottom to it is clear. Priced at the
 * pull's own time; the ride up stays (the plat may be waiting at the bottom). */
static void IG_ShaftHooks(void)
{
	int i, a, j, k, n = 0, srcof, sd, pairs[32][2], models[32], opens[32], open;
	aas_reachability_t add[32];
	float in = LibVarValue("ig_shafthookin", "12");
	int dbg = (int) LibVarValue("ig_liftdebug", "0");

	if (dbg) botimport.Print(PRT_MESSAGE, "igshafthook on %g grapple %g drops %d\n", LibVarValue("ig_shafthook", "0"), LibVarGetValue("ig_rs_startgrapple"), igsd_num);
	if (!LibVarValue("ig_shafthook", "0") || LibVarGetValue("ig_rs_startgrapple") <= 0) return;
	for (a = 1; a < aasworld.numareas && n < 32; a++) {
		aas_areasettings_t *as = &aasworld.areasettings[a];
		for (j = 0; j < as->numreachableareas && n < 32; j++) {
			aas_reachability_t *r = &aasworld.reachability[as->firstreachablearea + j];
			int tt = r->traveltype & TRAVELTYPE_MASK, b = r->areanum, c1, c2;
			vec3_t dir, p, up, from, mid;
			float ext, hx, hy;
			bsp_trace_t tr;

			if ((tt != TRAVEL_WALKOFFLEDGE && tt != TRAVEL_JUMP) || r->start[2] - r->end[2] < 160) continue;
			for (k = 0; k < igsd_num; k++) if (igsd_reach[k] == as->firstreachablearea + j) break;
			if (k == igsd_num) continue;				/* not a shaft drop */
			sd = k;
			for (k = 0; k < n; k++) if (pairs[k][0] == b && pairs[k][1] == a) break;
			if (k < n) continue;
			c1 = aasworld.areasettings[a].cluster; c2 = aasworld.areasettings[b].cluster;
			if (dbg) botimport.Print(PRT_MESSAGE, "igshafthook try %d -> %d clusters %d %d\n", b, a, c1, c2);
			if (!(c1 == c2 || c1 < 0 || c2 < 0)) continue;	/* (the routing ignores a route out of its cluster) */
			/* toward the floor left: from the shaft's middle to that area's; the hook goes into the ceiling
			 * just past the shaft's edge on that side, the pull starts from the far side of the bottom (a
			 * shaft is narrow, the floor's ceiling beside it low: q2ctf1's, 120 over the floor) */
			mid[0] = (igsd_mins[sd][0] + igsd_maxs[sd][0]) / 2; mid[1] = (igsd_mins[sd][1] + igsd_maxs[sd][1]) / 2; mid[2] = 0;
			hx = (igsd_maxs[sd][0] - igsd_mins[sd][0]) / 2; hy = (igsd_maxs[sd][1] - igsd_mins[sd][1]) / 2;
			VectorSubtract(r->start, mid, dir); dir[2] = 0;
			if (VectorNormalize(dir) < 1) continue;
			ext = fabs(dir[0]) < 0.001f ? hy / fabs(dir[1]) : fabs(dir[1]) < 0.001f ? hx / fabs(dir[0]) : (hx / fabs(dir[0]) < hy / fabs(dir[1]) ? hx / fabs(dir[0]) : hy / fabs(dir[1]));
			VectorMA(mid, ext + in, dir, p); p[2] = r->start[2] + 8;
			VectorCopy(p, up); up[2] += 1024;
			tr = AAS_Trace(p, NULL, NULL, up, -1, CONTENTS_SOLID);
			if (dbg) botimport.Print(PRT_MESSAGE, "igshafthook ceiling over %.0f %.0f %.0f: %.0f startsolid %d frac %.2f\n", p[0], p[1], p[2], tr.endpos[2], tr.startsolid, tr.fraction);
			if (tr.startsolid || tr.fraction >= 1 || tr.endpos[2] < r->start[2] + 64) continue;
			if (tr.surface.flags & SURF_SKY) continue;
			VectorCopy(tr.endpos, up);
			/* from the open part of the bottom first: where the shaft is wider than its plat (q2ctf1's red,
			 * 784..831 beside a plat at 831..897), a hook from there goes up whatever the plat does (Billy on
			 * 27913, 2026-11-30: red bots stuck down there, waiting on the lift) */
			{
				aas_area_t *ba = &aasworld.areas[b];
				open = 0;
				/* the area's spot farthest out from the plat, a player's half-width in */
				for (k = 0; k < 2; k++)
					from[k] = ba->mins[k] < igsd_mins[sd][k] ? ba->mins[k] + 16 : ba->maxs[k] > igsd_maxs[sd][k] ? ba->maxs[k] - 16 : (ba->mins[k] + ba->maxs[k]) / 2;
				from[2] = r->end[2] + 24;
				/* clear of the plat's floor plan by a half-width (the box beside it, not under it) */
				if (from[0] + 16 <= igsd_mins[sd][0] || from[0] - 16 >= igsd_maxs[sd][0] || from[1] + 16 <= igsd_mins[sd][1] || from[1] - 16 >= igsd_maxs[sd][1]) {
					tr = AAS_Trace(from, NULL, NULL, up, -1, CONTENTS_SOLID);
					open = !tr.startsolid && Distance(tr.endpos, up) <= 8;
				}
			}
			if (!open) VectorMA(mid, -(ext - 16), dir, from), from[2] = r->end[2] + 24;
			tr = AAS_Trace(from, NULL, NULL, up, -1, CONTENTS_SOLID);
			if (dbg) botimport.Print(PRT_MESSAGE, "igshafthook line from %.0f %.0f %.0f%s stops %.0f %.0f %.0f\n", from[0], from[1], from[2], open ? " (open part)" : "", tr.endpos[0], tr.endpos[1], tr.endpos[2]);
			if (tr.startsolid || Distance(tr.endpos, up) > 8) continue;
			Com_Memset(&add[n], 0, sizeof(add[n]));
			add[n].areanum = a;
			VectorCopy(from, add[n].start); add[n].start[2] = r->end[2];
			VectorCopy(up, add[n].end);
			add[n].traveltype = TRAVEL_GRAPPLEHOOK;
			/* the hook's flight and pull at ig_shafthookspeed (700) and ig_shafthookprice (0.3) s for the
			 * aim and the step off at the top: q2ctf1's ~0.8 s, under the ride's 1.8 (bspc's grapple price,
			 * 2.4, kept the bots on the plat) */
			add[n].traveltime = (unsigned short) (100 * (LibVarValue("ig_shafthookprice", "0.3") + Distance(from, up) / LibVarValue("ig_shafthookspeed", "700")));
			pairs[n][0] = b; pairs[n][1] = a; models[n] = igsd_model[sd]; opens[n] = open;
			n++;
		}
	}
	/* a hook from under the plat where one from the open part lands on the same floor: dropped. Its start
	 * is across the plat, and the plat rises under a bot walking over it: the ride, the walk back to its
	 * start, the plat again (Billy on 27914, 2026-12-01: the whole blue team stuck by the railgun, 3-4
	 * bots at the blue plat for 80 s). ig_shaftunderplat 1 keeps them. */
	srcof = 0;
	if (!LibVarValue("ig_shaftunderplat", "0"))
		for (i = 0; i < n; i++) {
			if (opens[i]) continue;
			for (j = 0; j < n; j++)
				if (opens[j] && models[j] == models[i] && pairs[j][1] == pairs[i][1]) break;
			if (j < n) {
				if (dbg) botimport.Print(PRT_MESSAGE, "igshafthook area %d -> %d under the plat: dropped, the open part's lands there\n", pairs[i][0], pairs[i][1]);
				pairs[i][0] = -1; srcof++;
			}
		}
	/* per landing area: its block moved to the end with the new routes after it */
	for (i = 0; i < n; i++) {
		int from = pairs[i][0], m = 0, newsize;
		aas_reachability_t *nr;
		aas_areasettings_t *as;

		if (from <= 0) continue;
		for (j = i; j < n; j++) if (pairs[j][0] == from) m++;
		as = &aasworld.areasettings[from];
		newsize = aasworld.reachabilitysize + as->numreachableareas + m;
		nr = (aas_reachability_t *) GetClearedMemory(newsize * sizeof(aas_reachability_t));
		Com_Memcpy(nr, aasworld.reachability, aasworld.reachabilitysize * sizeof(aas_reachability_t));
		Com_Memcpy(nr + aasworld.reachabilitysize, aasworld.reachability + as->firstreachablearea, as->numreachableareas * sizeof(aas_reachability_t));
		k = aasworld.reachabilitysize + as->numreachableareas;
		for (j = i; j < n; j++)
			if (pairs[j][0] == from) {
				if (igsh_num < 32) { igsh_reach[igsh_num] = k; igsh_open[igsh_num] = opens[j]; igsh_model[igsh_num++] = models[j]; }
				nr[k++] = add[j];
				if (LibVarValue("ig_liftdebug", "0"))
					botimport.Print(PRT_MESSAGE, "igshafthook area %d -> %d from %.0f %.0f %.0f hook %.0f %.0f %.0f time %d\n", from, add[j].areanum,
						add[j].start[0], add[j].start[1], add[j].start[2], add[j].end[0], add[j].end[1], add[j].end[2], add[j].traveltime);
				pairs[j][0] = -1;
			}
		as->firstreachablearea = aasworld.reachabilitysize;
		as->numreachableareas += m;
		FreeMemory(aasworld.reachability);
		aasworld.reachability = nr;
		aasworld.reachabilitysize = newsize;
	}
	srcof = n - srcof;
	if (srcof) { IG_BlockedResize(); botimport.Print(PRT_MESSAGE, "%d lift shaft hook routes added\n", srcof); }
}

/* One of the shaft hook routes above: never taken out for the map (be_ig_hook.c IG_TakeOut). A pull up a
 * shaft lands beside its landing area as often as in it (q2ctf1's blue: 1054, or 815 on the plat's top next to
 * it), so two such landings took the route out in nearly every match, and from then on the ride was the only
 * way up: bots queued at the plat (Billy on 27914, 2026-12-01: the whole blue team stuck by the railgun). A
 * shaft hook is checked each time anyway (IG_ShaftHookBlocked). ig_shaftkeep 0: taken out like any hook. */
int IG_IsShaftHook(int reachnum)
{
	int i;

	if (!LibVarValue("ig_shaftkeep", "1")) return 0;
	for (i = 0; i < igsh_num; i++) if (igsh_reach[i] == reachnum) return 1;
	return 0;
}

/* A hook route up a shaft whose plat is not down, or the line to its anchor blocked: the ride instead
 * -- the plat comes back down for it -- or 0 (Billy's stuck kills at q2ctf1's shaft bottoms: bots aimed at
 * a ceiling behind the raised plat, 2026-11-30) */
int IG_ShaftHookBlocked(int reachnum, const vec3_t origin, int client)
{
	int i, ride;
	vec3_t porg, pmins, pmaxs, angles = {0, 0, 0};
	aas_reachability_t *r;
	vec3_t eye;
	bsp_trace_t tr;

	for (i = 0; i < igsh_num; i++) if (igsh_reach[i] == reachnum) break;
	if (i == igsh_num || reachnum <= 0 || reachnum >= aasworld.reachabilitysize) return 0;
	r = &aasworld.reachability[reachnum];
	ride = AAS_NextModelReachability(0, igsh_model[i]);
	/* the plat not down: its plate closes the shaft, and a bot walking to the hook's start stands under
	 * it -- the plate comes down on it, bounces, and the bot is pinned (stuck kills 3 -> 26 a bench) */
	if (ride && !igsh_open[i] && AAS_OriginOfMoverWithModelNum(igsh_model[i], porg)) {
		AAS_BSPModelMinsMaxsOrigin(igsh_model[i], angles, pmins, pmaxs, NULL);
		if (porg[2] + pmaxs[2] >= aasworld.reachability[ride].start[2]) {
			if (LibVarValue("ig_liftdebug", "0") >= 2) botimport.Print(PRT_MESSAGE, "igshaftride %d reach %d plat up\n", client, reachnum);
			return ride;
		}
	}
	VectorCopy(origin, eye); eye[2] += 16;
	tr = AAS_Trace(eye, NULL, NULL, r->end, client, CONTENTS_SOLID);
	if (Distance(tr.endpos, r->end) < 16) return 0;
	if (LibVarValue("ig_liftdebug", "0") >= 2)
		botimport.Print(PRT_MESSAGE, "igshaftride %d reach %d line at %.0f %.0f %.0f ent %d open %d from %.0f %.0f %.0f\n", client, reachnum,
			tr.endpos[0], tr.endpos[1], tr.endpos[2], tr.ent, igsh_open[i], origin[0], origin[1], origin[2]);
	return ride;
}

/* Lift shafts (libvar ig_shaftdrop, with ig_botnav; read at map load). Our bspc adds 3000 (30 s) to every
 * drop from a plat's top level into its shaft (Q2_AAS_PlatShaftDrops: Gladiator priced them as falls that
 * hurt; players stacked on a waiting plat get crushed, q2ctf5). On q2ctf1 the railgun rooms lie down such a
 * shaft off each flag room: the route from a base to its railgun went the long way round, 38 s, a run of 7
 * by the shaft, so bots armed at the base never went for it (Billy, 2026-11-30). The penalty comes off
 * (ig_shaftdropprice, 1 s, stays: a plat on its way up), drops whose landing is no worse than a plain
 * fall's. ig_liftdebug 1 lists them. */
void IG_ShaftDropsAtLoad(void)
{
	int ent, model, i, n = 0;
	char cls[64], mdl[64];
	vec3_t mins, maxs, origin, angles = {0, 0, 0};
	float add = LibVarValue("ig_shaftdropprice", "100");

	igsd_num = igsh_num = 0;
	if (!LibVarValue("ig_shaftdrop", "0") || !aasworld.reachability) return;
	for (ent = AAS_NextBSPEntity(0); ent; ent = AAS_NextBSPEntity(ent)) {
		if (!AAS_ValueForBSPEpairKey(ent, "classname", cls, sizeof(cls))) continue;
		if (strcmp(cls, "func_plat") && strcmp(cls, "func_plat2")) continue;
		if (!AAS_ValueForBSPEpairKey(ent, "model", mdl, sizeof(mdl)) || (model = atoi(mdl + 1)) <= 0) continue;
		AAS_BSPModelMinsMaxsOrigin(model, angles, mins, maxs, origin);	/* the plat in its top position, as bspc saw it */
		for (i = 1; i < aasworld.reachabilitysize; i++) {
			aas_reachability_t *r = &aasworld.reachability[i];
			int tt = r->traveltype & TRAVELTYPE_MASK;
			if (tt != TRAVEL_WALKOFFLEDGE && tt != TRAVEL_JUMP) continue;
			if (r->start[2] < maxs[2] || r->end[2] >= maxs[2] || r->traveltime < 3000) continue;
			if (r->end[0] < mins[0] - 16 || r->end[0] > maxs[0] + 16 || r->end[1] < mins[1] - 16 || r->end[1] > maxs[1] + 16) continue;
			r->traveltime = r->traveltime - 3000 + (int) add;
			n++;
			if (igsd_num < 64) { igsd_model[igsd_num] = model; VectorCopy(mins, igsd_mins[igsd_num]); VectorCopy(maxs, igsd_maxs[igsd_num]); igsd_reach[igsd_num++] = i; }
			if (LibVarValue("ig_liftdebug", "0"))
				botimport.Print(PRT_MESSAGE, "igshaft %d model %d from %.0f %.0f %.0f to %.0f %.0f %.0f -> area %d time %d\n", i, model,
					r->start[0], r->start[1], r->start[2], r->end[0], r->end[1], r->end[2], r->areanum, r->traveltime);
		}
	}
	if (n) botimport.Print(PRT_MESSAGE, "%d lift shaft drops repriced\n", n);
	IG_ShaftHooks();
}

void IG_GapJumpsAtLoad(void)
{
	static igjump_t found[IG_GJ_MAX];
	int nfound = 0, a, k, i, added = 0;
	float speed = LibVarValue("ig_gapjumpspeed", "300"), maxgap = LibVarValue("ig_gapjumpmax", "260");
	float price = LibVarValue("ig_gapjumpprice", "0.3");
	int debug = (int) LibVarValue("ig_gapjumpdebug", "0");
	/* IG-47: momentum jumps -- longer gaps and drops a run cannot make, at speed */
	int fast = (int) LibVarValue("ig_fastjumps", "0"), nfast = 0;
	float fastmax = LibVarValue("ig_fastjumpmax", "420"), fastdrop = LibVarValue("ig_fastjumpdrop", "160");
	float fastneed = LibVarValue("ig_fastjumpneed", "450"), fastprice = LibVarValue("ig_fastjumpprice", "0.1");

	igfj_enabled = 0;
	if (!LibVarValue("ig_gapjumps", "0") && !fast) return;

	if (!LibVarValue("ig_gapjumps", "0")) maxgap = 0;	/* momentum jumps only */
	for (a = 1; a < aasworld.numareas && nfound < IG_GJ_MAX; a++) {
		aas_area_t *ar = &aasworld.areas[a];
		vec3_t o;

		VectorSet(o, ar->center[0], ar->center[1], ar->mins[2] + 1);
		if (!AAS_AreaGrounded(a) || AAS_AreaSwim(a) || AAS_AreaCrouch(a)) continue;
		if (aasworld.areasettings[a].contents & (AREACONTENTS_LAVA | AREACONTENTS_SLIME | AREACONTENTS_JUMPPAD | AREACONTENTS_TELEPORTER)) continue;
		/* take-off points: the centre, and with ig_fastjumps up to 5 along each
		 * long side -- bspc cuts q2rdm11's walkway end into thin north-south
		 * strips whose centres sit 190 units south of where a bot runs */
		{
		int nsx = 1, nsy = 1, ix, iy;
		if (fast) {
			float ex = ar->maxs[0] - ar->mins[0], ey = ar->maxs[1] - ar->mins[1];
			if (ex > 96) nsx = ex / 64 > 5 ? 5 : (int) (ex / 64);
			if (ey > 96) nsy = ey / 64 > 5 ? 5 : (int) (ey / 64);
		}
		for (ix = 0; ix < nsx; ix++)
		for (iy = 0; iy < nsy; iy++) {
		VectorSet(o, nsx == 1 ? ar->center[0] : ar->mins[0] + (ix + 0.5f) * (ar->maxs[0] - ar->mins[0]) / nsx,
			nsy == 1 ? ar->center[1] : ar->mins[1] + (iy + 0.5f) * (ar->maxs[1] - ar->mins[1]) / nsy, ar->mins[2] + 1);
		if (AAS_PointAreaNum(o) != a || !IGJ_Ground(o, 32, o)) continue;
		for (k = 0; k < IG_GJ_DIRS && nfound < IG_GJ_MAX; k++) {
			vec3_t d, q, n, f, e, L, land, below, mid;
			float s, gap, t, needsp = 0;
			int ta, la, ok = 0;
			aas_trace_t tr;

			VectorSet(d, cos(k * 2 * M_PI / IG_GJ_DIRS), sin(k * 2 * M_PI / IG_GJ_DIRS), 0);
			VectorCopy(o, q);
			for (s = 8; s <= 600; s += 8) {
				VectorMA(q, 8, d, n);
				tr = AAS_TraceClientBBox(q, n, PRESENCE_NORMAL, -1);
				if (tr.startsolid || tr.fraction < 1) break;	/* a wall: no edge this way */
				if (!IGJ_Ground(n, 40, f) || f[2] < q[2] - 20) { ok = 1; break; }	/* the floor ends */
				VectorCopy(f, q);
			}
			if (!ok) continue;
			VectorCopy(q, e);
			ta = AAS_PointAreaNum(e);
			if (!ta || !AAS_AreaGrounded(ta)) continue;
			/* the far side: floor at the same height (momentum jumps: further, and
			 * down to ig_fastjumpdrop below) */
			la = 0;
			for (gap = 40; gap <= (fast ? (fastmax > maxgap ? fastmax : maxgap) : maxgap); gap += 8) {
				float drop = fast ? fastdrop : 48;
				VectorMA(e, gap, d, L);
				L[2] += 18;
				if (AAS_PointAreaNum(L) == 0 && (AAS_PointContents(L) & CONTENTS_SOLID)) break;	/* into a wall */
				if (IGJ_Ground(L, 66 + drop - 48, f) && f[2] >= e[2] - drop && f[2] <= e[2] + 18) {
					la = AAS_PointAreaNum(f);
					break;
				}
			}
			if (!la || la == ta || !AAS_AreaGrounded(la)) continue;
			if (aasworld.areasettings[la].contents & (AREACONTENTS_LAVA | AREACONTENTS_SLIME | AREACONTENTS_JUMPPAD | AREACONTENTS_TELEPORTER)) continue;
			if (IGJ_HasRoute(ta, la)) {
				continue;
			}
			{
				int c1 = aasworld.areasettings[ta].cluster, c2 = aasworld.areasettings[la].cluster;
				if (!(c1 == c2 || c1 < 0 || c2 < 0)) continue;
			}
			/* what is under the gap: a floor, not lava, slime or nothing */
			VectorMA(e, gap * 0.5f, d, mid);
			VectorCopy(mid, below); below[2] -= 4000;
			tr = AAS_TraceClientBBox(mid, below, PRESENCE_NORMAL, -1);
			if (tr.fraction >= 1) continue;
			if (AAS_PointContents(tr.endpos) & (CONTENTS_LAVA | CONTENTS_SLIME)) continue;
			{
				vec3_t b2; VectorCopy(tr.endpos, b2); b2[2] -= 8;
				if (AAS_PointContents(b2) & (CONTENTS_LAVA | CONTENTS_SLIME)) continue;
			}
			{	/* the slowest take-off that lands: a run (a TRAVEL_JUMP), or with
				 * ig_fastjumps up to ig_fastjumpneed (a TRAVEL_STRAFEJUMP, offered
				 * only to a bot already moving fast: IG_FastJumpTfl) */
				float sp, top = fast ? fastneed : speed;
				int lowjump;
				for (sp = speed; sp <= top; sp += 25)
					if (IGJ_Fly(e, d, sp, la, land, &t)) break;
				if (sp > top) continue;
				lowjump = gap <= maxgap && land[2] >= e[2] - 48 && sp <= speed;
				if (!lowjump && !fast) continue;
				needsp = sp;
				/* a momentum jump is only offered from ig_fastjumpon u/s: price its
				 * flight at that speed when that still lands there */
				if (sp > speed) {
					vec3_t land2; float t2, on = LibVarValue("ig_fastjumpon", "500");
					if (on > sp && IGJ_Fly(e, d, on, la, land2, &t2)) t = t2;
				}
			}
			/* one per pair of areas and take-off spot: the narrowest gap (spots
			 * 96+ apart stay apart -- the routing picks by where a bot comes in) */
			for (i = 0; i < nfound; i++)
				if (found[i].from == ta && found[i].r.areanum == la &&
					(!fast || (found[i].r.start[0] - e[0]) * (found[i].r.start[0] - e[0]) + (found[i].r.start[1] - e[1]) * (found[i].r.start[1] - e[1]) < 96 * 96)) break;
			if (i < nfound) { if (found[i].gap <= gap) continue; }
			else i = nfound++;
			Com_Memset(&found[i], 0, sizeof(found[i]));
			found[i].from = ta;
			found[i].gap = gap;
			found[i].r.areanum = la;
			VectorCopy(e, found[i].r.start);
			VectorCopy(land, found[i].r.end);
			if (needsp > speed) {
				found[i].r.traveltype = TRAVEL_STRAFEJUMP;
				found[i].r.traveltime = (unsigned short) (100 * (t + fastprice));
			} else {
				found[i].r.traveltype = TRAVEL_JUMP;
				found[i].r.traveltime = (unsigned short) (100 * (t + price));
			}
			found[i].need = needsp;
			/* a momentum jump is also a route from the area the straight run-up
			 * starts in (the walkway itself): bspc joins thin floor strips only
			 * through points at their middle, so routed via the edge area the run
			 * prices as a dogleg and the long way round wins (q2rdm11's walkway end) */
			if (needsp > speed && a != ta && a != la && nfound < IG_GJ_MAX && !IGJ_HasRoute(a, la)) {
				int c1 = aasworld.areasettings[a].cluster, c2 = aasworld.areasettings[la].cluster;
				vec3_t run; float on = LibVarValue("ig_fastjumpon", "500"), rl;
				VectorSubtract(e, o, run); run[2] = 0; rl = VectorLength(run);
				if ((c1 == c2 || c1 < 0 || c2 < 0) && rl > 32) {
					for (i = 0; i < nfound; i++)
						if (found[i].from == a && found[i].r.areanum == la &&
							(found[i].r.start[0] - o[0]) * (found[i].r.start[0] - o[0]) + (found[i].r.start[1] - o[1]) * (found[i].r.start[1] - o[1]) < 96 * 96) break;
					if (i == nfound) {
						i = nfound++;
						Com_Memset(&found[i], 0, sizeof(found[i]));
						found[i].from = a;
						found[i].gap = gap;
						found[i].need = needsp;
						found[i].r.areanum = la;
						VectorCopy(o, found[i].r.start);
						VectorCopy(land, found[i].r.end);
						found[i].r.traveltype = TRAVEL_STRAFEJUMP;
						found[i].r.traveltime = (unsigned short) (100 * (rl / on + t + fastprice));
					}
				}
			}
		}
		}	/* take-off points */
		}
	}
	/* bspc's own jumps over gaps: priced as a long detour (q2rdm11's walkway gap
	 * 7.3 s, so the route drops into the pit and takes the teleporter back up).
	 * A jump whose flight lands where it says, over a floor that is not lava,
	 * slime or nothing, costs its flight and the take-off price
	 * (ig_gapjumpreprice, default 1 with ig_gapjumps). */
	if (LibVarValue("ig_gapjumps", "0") && LibVarValue("ig_gapjumpreprice", "1")) {
		int r, repriced = 0;
		for (r = 1; r < aasworld.reachabilitysize; r++) {
			aas_reachability_t *rr = &aasworld.reachability[r];
			vec3_t d, land, mid, below;
			float t, dist, sp;
			aas_trace_t tr;
			unsigned short nt;

			if ((rr->traveltype & TRAVELTYPE_MASK) != TRAVEL_JUMP) continue;
			VectorSubtract(rr->end, rr->start, d); d[2] = 0;
			dist = VectorNormalize(d);
			if (dist < 32 || fabs(rr->end[2] - rr->start[2]) > 48) continue;
			VectorMA(rr->start, dist * 0.5f, d, mid); mid[2] = rr->start[2];
			VectorCopy(mid, below); below[2] -= 4000;
			tr = AAS_TraceClientBBox(mid, below, PRESENCE_NORMAL, -1);
			if (tr.fraction >= 1) continue;
			if (AAS_PointContents(tr.endpos) & (CONTENTS_LAVA | CONTENTS_SLIME)) continue;
			VectorCopy(tr.endpos, below); below[2] -= 8;
			if (AAS_PointContents(below) & (CONTENTS_LAVA | CONTENTS_SLIME)) continue;
			for (sp = speed; sp <= speed + 100; sp += 50)
				if (IGJ_Fly(rr->start, d, sp, rr->areanum, land, &t)) break;
			if (sp > speed + 100) continue;
			nt = (unsigned short) (100 * (t + price) + 0.5f);
			if (nt >= rr->traveltime) continue;
			if (debug) botimport.Print(PRT_MESSAGE, "ig: gapjump reprice reach %d -> area %d gap %.0f time %d -> %d from %.0f %.0f %.0f\n", r, rr->areanum, dist, rr->traveltime, nt, rr->start[0], rr->start[1], rr->start[2]);
			rr->traveltime = nt;
			repriced++;
		}
		botimport.Print(PRT_MESSAGE, "ig: %d jumps repriced\n", repriced);
	}
	/* per take-off area: its block of routes moved to the end with the new ones */
	for (i = 0; i < nfound; i++) {
		int from = found[i].from, n = 0, j, newsize;
		aas_reachability_t *nr;
		aas_areasettings_t *as;

		if (from <= 0) continue;
		for (j = i; j < nfound; j++) if (found[j].from == from) n++;
		as = &aasworld.areasettings[from];
		newsize = aasworld.reachabilitysize + as->numreachableareas + n;
		nr = (aas_reachability_t *) GetClearedMemory(newsize * sizeof(aas_reachability_t));
		Com_Memcpy(nr, aasworld.reachability, aasworld.reachabilitysize * sizeof(aas_reachability_t));
		Com_Memcpy(nr + aasworld.reachabilitysize, aasworld.reachability + as->firstreachablearea, as->numreachableareas * sizeof(aas_reachability_t));
		k = aasworld.reachabilitysize + as->numreachableareas;
		for (j = i; j < nfound; j++)
			if (found[j].from == from) {
				nr[k++] = found[j].r;
				if (debug) botimport.Print(PRT_MESSAGE, "ig: %s area %d -> %d gap %.0f need %.0f from %.0f %.0f %.0f to %.0f %.0f %.0f time %d\n",
						(found[j].r.traveltype & TRAVELTYPE_MASK) == TRAVEL_STRAFEJUMP ? "fastjump" : "gapjump", from, found[j].r.areanum,
						found[j].gap, found[j].need, found[j].r.start[0], found[j].r.start[1], found[j].r.start[2], found[j].r.end[0], found[j].r.end[1], found[j].r.end[2], found[j].r.traveltime);
				if ((found[j].r.traveltype & TRAVELTYPE_MASK) == TRAVEL_STRAFEJUMP) nfast++;
				found[j].from = -1;
			}
		as->firstreachablearea = aasworld.reachabilitysize;
		as->numreachableareas += n;
		FreeMemory(aasworld.reachability);
		aasworld.reachability = nr;
		aasworld.reachabilitysize = newsize;
		added += n;
	}
	IG_BlockedResize();
	botimport.Print(PRT_MESSAGE, "ig: %d gap jumps added (%d momentum jumps)\n", added, nfast);
	igfj_enabled = fast;
	igfj_onspd = LibVarValue("ig_fastjumpon", "500");
	igfj_offspd = LibVarValue("ig_fastjumpoff", "380");
	Com_Memset(igfj_on, 0, sizeof(igfj_on));
}

/* Water jumps that go down (libvar ig_waterjumpfix, with ig_botnav; read at map load). A water jump is the climb
 * out of water onto a ledge, so it ends above or level with where it starts; bspc also made some that end far
 * below -- q2ctf1's blue pipe mouth: from the pool's surface (z 144) down into the pipe (z -72), and from the
 * surface into the ledges in the mouth. A carrier near the surface took one, bobbed there, fell back into the
 * pool and took it again (Billy saw carriers stuck at the pipe's water-side entrance, 2026-12-01). Those whose
 * end lies more than ig_waterjumpdrop (32) units below their start are taken out. ig_liftdebug 1 lists them. */
void IG_WaterJumpsAtLoad(void)
{
	int i, n = 0;
	float drop = LibVarValue("ig_waterjumpdrop", "32");

	if (!LibVarValue("ig_waterjumpfix", "0") || !aasworld.reachability) return;
	for (i = 1; i < aasworld.reachabilitysize; i++) {
		aas_reachability_t *r = &aasworld.reachability[i];
		if ((r->traveltype & TRAVELTYPE_MASK) != TRAVEL_WATERJUMP || r->end[2] >= r->start[2] - drop) continue;
		r->traveltype = (r->traveltype & ~TRAVELTYPE_MASK) | TRAVEL_INVALID;
		n++;
		if (LibVarValue("ig_liftdebug", "0"))
			botimport.Print(PRT_MESSAGE, "igwaterjump %d from %.0f %.0f %.0f to %.0f %.0f %.0f -> area %d, taken out\n", i,
				r->start[0], r->start[1], r->start[2], r->end[0], r->end[1], r->end[2], r->areanum);
	}
	if (n) botimport.Print(PRT_MESSAGE, "%d water jumps that go down taken out\n", n);
}

/* For the brain's spot choices (B3's standoff hold, game_q3/ai_ig_carrier.c): how many areas, and a standing point in
 * one -- grounded, no liquid, a standing player fits (0 otherwise). The point is the area's centre at its floor. */
int IG_AASNumAreas(void)
{
	return aasworld.loaded ? aasworld.numareas : 0;
}

int IG_AASStandPoint(int areanum, vec3_t point)
{
	aas_areasettings_t *s;
	aas_area_t *a;

	if (!aasworld.loaded || areanum <= 0 || areanum >= aasworld.numareas) return 0;
	s = &aasworld.areasettings[areanum];
	if (!(s->areaflags & AREA_GROUNDED) || (s->areaflags & AREA_LIQUID) || !(s->presencetype & PRESENCE_NORMAL)) return 0;
	a = &aasworld.areas[areanum];
	VectorCopy(a->center, point);
	point[2] = a->mins[2] + 1;
	return AAS_PointAreaNum(point) == areanum;
}

/* Drops at Quake 2's price (libvar ig_fallprice, hundredths of a second per point of fall damage, 0 = off; read at map
 * load; B7, 2026-12-08). bspc prices a walk off a ledge as Quake III's falls: past its fall deltas it adds
 * rs_falldamage5 and rs_falldamage10 (about 8 s together). Quake 2's falls hurt far less: a 240-unit drop costs about 4
 * health. On q2ctf1 the two bases' rockets-and-cells ledges are mirrors with a 240-unit drop off each: blue's lands in
 * water (0.8 s), red's on the floor (8.6 s), so the way from the red ledge to anywhere went back the long way (6.9 s
 * against 3.8) and the bots' top-ups left it alone (11 trips against 63 in 6 matches). Here every walk-off-ledge drop
 * whose time holds those penalties (not into water or onto a pad, not a lift shaft's: IG_ShaftDropsAtLoad) is priced
 * as the walk-off and the fall, plus ig_fallprice for each point of Quake 2 fall damage at the landing: speed from the
 * fall (gravity aassettings.phys_gravity), delta = v^2 / 10000, damage (delta - 30) / 2 past 30 (p_view.c). */
void IG_FallPriceAtLoad(void)
{
	int i, n = 0;
	float price = LibVarValue("ig_fallprice", "0");

	if (price <= 0 || !aasworld.reachability) return;
	for (i = 1; i < aasworld.reachabilitysize; i++) {
		aas_reachability_t *r = &aasworld.reachability[i];
		float fall = r->start[2] - r->end[2], v2, delta, dmg;
		int base, t;

		if ((r->traveltype & TRAVELTYPE_MASK) != TRAVEL_WALKOFFLEDGE || fall <= 0 || r->traveltime >= 3000) continue;
		if (AAS_AreaSwim(r->areanum) || AAS_AreaJumpPad(r->areanum)) continue;
		base = (int) (aassettings.rs_startwalkoffledge + fall * 50 / aassettings.phys_gravity);
		if (r->traveltime < base + 50) continue;	/* (no penalty in it) */
		v2 = 2 * aassettings.phys_gravity * fall;
		delta = v2 * 0.0001f;
		dmg = delta > 30 ? (delta - 30) / 2 : 0;
		t = base + (int) (dmg * price);
		if (t >= r->traveltime) continue;
		if (LibVarValue("ig_liftdebug", "0"))
			botimport.Print(PRT_MESSAGE, "igfall %d from %.0f %.0f %.0f to %.0f %.0f %.0f fall %.0f dmg %.1f time %d -> %d\n", i,
				r->start[0], r->start[1], r->start[2], r->end[0], r->end[1], r->end[2], fall, dmg, r->traveltime, t);
		r->traveltime = t;
		n++;
	}
	if (n) botimport.Print(PRT_MESSAGE, "%d drops repriced at Quake 2's fall damage\n", n);
}
