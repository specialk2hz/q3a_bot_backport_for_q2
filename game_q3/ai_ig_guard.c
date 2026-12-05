/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_guard.c -- the defender's guard spots (B4 of the CTF Bot Ideas doc, step 1; libvar ig_guard, off).
 *
 * The stock defender walked onto our flag, wandered off it for 3-6 s (the defend-away) and came back: it stood where
 * attackers arrive instead of watching them come. With ig_guard a defender, while our flag is on its stand, holds a
 * guard spot instead: a spot in our base that sees the stand and as much as it can of the ways in, picked at map
 * load. It moves to another of the spots every ig_guardtime (10) s, give or take 30%, so it is not where it was, and
 * looks at the stand, now and then at a way in it can see. Enemies, items and the arm-up go on as before (a fight
 * is the stock fight); our flag taken, the stock defender takes over.
 *
 * Spots, listed once a map for each team (no hand-marking): the ways in = areas ig_guardringlo..hi (1.5..3.5) s of
 * route from our stand, nearer by route to their stand than ours is (the side attackers come from). Candidates =
 * areas in our base (ig_basetime) ig_guardmin..max (150..900) units from the stand, dry, whose eye sees the stand.
 * Score: the share of the ways in it sees (100), up to 40 for standing higher than the stand, less for being far
 * from ig_guardbest (450) units. The best ig_guardspots (4), ig_guardspace (192) apart. ig_guardteam 1/2: one team
 * only, for head-to-head benches; ig_guardlog 1 prints the spots. */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_ig.h"
#include "ai_ig_mem.h"
#include "../botlib/be_ig_hook.h"

#define IGG_SPOTS	8
#define IGG_RING	64
#define IGG_LOOK	8
typedef struct { int area; vec3_t p; float score; int nlook; vec3_t look[IGG_LOOK]; } igg_spot_t;
static struct { int n, builtfor; igg_spot_t s[IGG_SPOTS]; } igg[2];
static struct { int spot; float until, nextlook; vec3_t look; } iggc[MAX_CLIENTS];
static int iggc_active[MAX_CLIENTS];	/* this think's goal was a guard spot */

static int IG_GuardSees(const vec3_t from, const vec3_t to)
{
	bsp_trace_t tr;

	BotAI_Trace(&tr, (float *) from, NULL, NULL, (float *) to, ENTITYNUM_NONE, CONTENTS_SOLID | CONTENTS_PLAYERCLIP);
	return tr.fraction >= 1;
}

static void IG_GuardBuild(int t, bot_goal_t *own, bot_goal_t *their)
{
	static int cand[4096];
	static vec3_t ring[IGG_RING], all[4096];
	int a, n = IG_AASNumAreas(), nc = 0, nr = 0, nall = 0, k, i, j, tto, ttt, ownt, seen;
	float lo = LibVarValue("ig_guardringlo", "1.5") * 100, hi = LibVarValue("ig_guardringhi", "3.5") * 100;
	float base = LibVarValue("ig_basetime", "4") * 100, dmin = LibVarValue("ig_guardmin", "150"), dmax = LibVarValue("ig_guardmax", "900");
	float best = LibVarValue("ig_guardbest", "450"), space = LibVarValue("ig_guardspace", "192"), d, sc;
	int want = (int) LibVarValue("ig_guardspots", "4");
	vec3_t p, stand, eye;
	igg_spot_t top[IGG_SPOTS];
	int ntop = 0;

	igg[t].n = 0;
	igg[t].builtfor = own->areanum * 65536 + n;
	if (want > IGG_SPOTS) want = IGG_SPOTS;
	VectorCopy(own->origin, stand);
	stand[2] += 16;
	ownt = trap_AAS_AreaTravelTimeToGoalArea(own->areanum, own->origin, their->areanum, TFL_DEFAULT);
	for (a = 1; a < n; a++) {
		if (!IG_AASStandPoint(a, p)) continue;
		if (trap_AAS_PointContents(p) & (CONTENTS_WATER | CONTENTS_LAVA | CONTENTS_SLIME)) continue;
		tto = trap_AAS_AreaTravelTimeToGoalArea(a, p, own->areanum, TFL_DEFAULT);
		if (tto <= 0) continue;
		if (tto >= lo && tto <= hi) {
			ttt = trap_AAS_AreaTravelTimeToGoalArea(a, p, their->areanum, TFL_DEFAULT);
			if (ttt > 0 && (ownt <= 0 || ttt < ownt) && nall < 4096) { VectorCopy(p, all[nall]); all[nall][2] += 22; nall++; }
		}
		if (tto <= base && nc < 4096) {
			d = Distance(p, own->origin);
			if (d >= dmin && d <= dmax) cand[nc++] = a;
		}
	}
	for (k = 0; k < IGG_RING && k < nall; k++, nr++) VectorCopy(all[(int) ((float) k * nall / (nall < IGG_RING ? nall : IGG_RING))], ring[nr]);
	for (i = 0; i < nc; i++) {
		igg_spot_t s;

		memset(&s, 0, sizeof(s));
		s.area = cand[i];
		IG_AASStandPoint(s.area, s.p);
		VectorCopy(s.p, eye);
		eye[2] += 22;
		if (!IG_GuardSees(eye, stand)) continue;
		for (j = seen = 0; j < nr; j++) {
			if (!IG_GuardSees(eye, ring[j])) continue;
			seen++;
			if (s.nlook < IGG_LOOK) { VectorCopy(ring[j], s.look[s.nlook]); s.nlook++; }
		}
		d = Distance(s.p, own->origin);
		sc = (nr ? 100.0f * seen / nr : 0) + (s.p[2] - own->origin[2] > 0 ? (s.p[2] - own->origin[2] > 200 ? 40 : (s.p[2] - own->origin[2]) * 0.2f) : 0)
			- fabs(d - best) * 0.03f;
		s.score = sc;
		/* keep the best want, ig_guardspace apart */
		for (j = 0; j < ntop; j++) if (Distance(top[j].p, s.p) < space) break;
		if (j < ntop) { if (sc > top[j].score) top[j] = s; }
		else if (ntop < want) top[ntop++] = s;
		else {
			int w = 0;
			for (j = 1; j < ntop; j++) if (top[j].score < top[w].score) w = j;
			if (sc > top[w].score) top[w] = s;
		}
	}
	for (i = 0; i < ntop; i++) igg[t].s[igg[t].n++] = top[i];
	if (LibVarValue("ig_guardlog", "0")) {
		for (j = seen = 0; j < nr; j++) seen += IG_GuardSees(stand, ring[j]);
		BotAI_Print(PRT_MESSAGE, "igguard team %d: %d spots of %d candidates, %d ways in (%d seen from the stand); stand (%.0f %.0f %.0f) first way in (%.0f %.0f %.0f)\n", t, igg[t].n, nc, nr,
			seen, stand[0], stand[1], stand[2], nr ? ring[0][0] : 0, nr ? ring[0][1] : 0, nr ? ring[0][2] : 0);
		for (i = 0; i < igg[t].n; i++)
			BotAI_Print(PRT_MESSAGE, "igguard team %d spot %d (%.0f %.0f %.0f) score %.0f sees %d\n", t, i, igg[t].s[i].p[0], igg[t].s[i].p[1],
				igg[t].s[i].p[2], igg[t].s[i].score, igg[t].s[i].nlook);
	}
}

int IG_GuardGoal(bot_state_t *bs, bot_goal_t *goal)
{
	int c = bs->client, t, only = (int) LibVarValue("ig_guardteam", "0"), i, pick;
	bot_goal_t *own, *their;
	float now = FloatTime(), sum, r;

	if (c < 0 || c >= MAX_CLIENTS) return 0;
	iggc_active[c] = 0;
	if (gametype != GT_CTF || !LibVarValue("ig_guard", "0") || bs->ltgtype != LTG_DEFENDKEYAREA || BotCTFCarryingFlag(bs)) return 0;
	if (only && (only == 1) != (BotTeam(bs) == TEAM_RED)) return 0;
	if (BotTeam(bs) == TEAM_RED) { own = &ctf_redflag; their = &ctf_blueflag; t = 0; if (bs->redflagstatus) return 0; }
	else if (BotTeam(bs) == TEAM_BLUE) { own = &ctf_blueflag; their = &ctf_redflag; t = 1; if (bs->blueflagstatus) return 0; }
	else return 0;
	if (!own->areanum || !their->areanum) return 0;
	if (igg[t].builtfor != own->areanum * 65536 + IG_AASNumAreas()) IG_GuardBuild(t, own, their);
	if (!igg[t].n) return 0;
	if (iggc[c].until - now > 60) iggc[c].until = 0;	/* a new map's clock */
	if (LibVarValue("ig_prefiredrill", "0")) { iggc[c].spot = 0; iggc[c].until = now + 30; }	/* the drill: the best spot, held */
	if (now >= iggc[c].until || iggc[c].spot >= igg[t].n) {
		/* another spot, by score (each at least 10), not the one it is at */
		for (i = 0, sum = 0; i < igg[t].n; i++) if (igg[t].n == 1 || i != iggc[c].spot) sum += igg[t].s[i].score > 10 ? igg[t].s[i].score : 10;
		r = random() * sum;
		for (i = 0, pick = 0; i < igg[t].n; i++) {
			if (igg[t].n > 1 && i == iggc[c].spot) continue;
			pick = i;
			r -= igg[t].s[i].score > 10 ? igg[t].s[i].score : 10;
			if (r <= 0) break;
		}
		iggc[c].spot = pick;
		iggc[c].until = now + LibVarValue("ig_guardtime", "10") * (0.7f + 0.6f * random());
		iggc[c].nextlook = 0;
	}
	memset(goal, 0, sizeof(*goal));
	VectorCopy(igg[t].s[iggc[c].spot].p, goal->origin);
	goal->areanum = igg[t].s[iggc[c].spot].area;
	VectorSet(goal->mins, -8, -8, -8);
	VectorSet(goal->maxs, 8, 8, 8);
	goal->entitynum = -1;
	iggc_active[c] = 1;
	return 1;
}

/* AINode_Seek_LTG, after its view: a defender at its guard spot looks at our stand, now and then at a way in */
void IG_GuardView(bot_state_t *bs)
{
	int c = bs->client, t = BotTeam(bs) == TEAM_RED ? 0 : 1;
	igg_spot_t *s;
	bot_goal_t *own = t == 0 ? &ctf_redflag : &ctf_blueflag;
	vec3_t eye, dir;
	float now = FloatTime();

	if (c < 0 || c >= MAX_CLIENTS || !iggc_active[c] || iggc[c].spot >= igg[t].n) return;
	s = &igg[t].s[iggc[c].spot];
	if (Distance(bs->origin, s->p) > 96) return;
	if (now >= iggc[c].nextlook || iggc[c].nextlook - now > 60) {
		if (s->nlook && (random() < 0.35f || LibVarValue("ig_prefiredrill", "0")))	/* the drill: the ways in only */
			VectorCopy(s->look[(int) (random() * s->nlook) % s->nlook], iggc[c].look);
		else { VectorCopy(own->origin, iggc[c].look); iggc[c].look[2] += 16; }
		iggc[c].nextlook = now + 1.5f + 2 * random();
	}
	VectorCopy(bs->origin, eye);
	eye[2] += bs->cur_ps.viewheight;
	VectorSubtract(iggc[c].look, eye, dir);
	vectoangles(dir, bs->ideal_viewangles);
	bs->ideal_viewangles[2] = 0;
}

const char *IG_GuardState(int client)
{
	if (client < 0 || client >= MAX_CLIENTS || !iggc_active[client]) return NULL;
	return "defend: guard spot";
}

/* Pre-fire at our stand (B4 step 2; libvar ig_prefire, off; Billy, 2026-12-04: a defender uses the flag as a fixed
 * point -- an enemy heading for it is predictable, so rockets go at the stand to land as it gets there, and with the
 * railgun the stand is a sure target). While our flag is on its stand, a bot in our base (not a carrier) that sees
 * the stand and an enemy coming for it -- within ig_prefirerange (700) units of the stand, closing on it at
 * ig_prefirespeed (150) u/s or more -- with:
 *  - the rocket launcher: aims at the foot of the stand and fires when the rocket's flight time matches the enemy's
 *    time to the stand (ig_prefirelate 0.35 s early .. ig_prefireearly 0.25 s late); up to 1.5 s before that it
 *    holds its aim there without firing;
 *  - the railgun: holds its aim at the stand while the enemy is up to 1.5 s out, then shoots the enemy as it arrives
 *    (within 64 units of the stand) -- the stock aim, from a view already on the spot.
 * ig_prefireteam 1/2: one team only; ig_prefirelog 1 logs each pre-aim and shot. */
static int iggp_hold[MAX_CLIENTS];
static float iggp_holdtime[MAX_CLIENTS];	/* (set this think: a hold left from an earlier aim does not count) */
static float iggp_logtime[MAX_CLIENTS];
/* ig_prefire 2: each enemy's route time to our stand, kept to tell whether it is heading there */
static struct { float t; int rt, team; float rate; } iggp_route[MAX_CLIENTS];

/* ig_prefire 2: the enemy's time to our stand by route (s, at its speed if faster than a run), and whether it is
 * heading there: its route time shrinking at ig_prefirerate (0.4) s a second or more, over the last half second */
static int IG_PrefireRoute(int enemy, const vec3_t org, const vec3_t vel, bot_goal_t *own, int team, float *te)
{
	float now = FloatTime(), dt, sp;
	int area, rt;

	if ((area = BotPointAreaNum((float *) org)) <= 0) return 0;
	rt = trap_AAS_AreaTravelTimeToGoalArea(area, (float *) org, own->areanum, TFL_DEFAULT);
	if (rt <= 0) return 0;
	sp = sqrt(vel[0] * vel[0] + vel[1] * vel[1]);
	*te = rt / 100.0f * 320 / (sp > 320 ? sp : 320);
	dt = now - iggp_route[enemy].t;
	if (iggp_route[enemy].team != team || dt > 1.5f || dt < 0) {	/* first sight, or stale: start over */
		iggp_route[enemy].t = now; iggp_route[enemy].rt = rt; iggp_route[enemy].team = team; iggp_route[enemy].rate = 0;
		return 0;
	}
	if (dt >= 0.25f) {
		iggp_route[enemy].rate = (iggp_route[enemy].rt - rt) / 100.0f / dt;
		iggp_route[enemy].t = now; iggp_route[enemy].rt = rt;
	}
	return iggp_route[enemy].rate >= LibVarValue("ig_prefirerate", "0.4");
}


/* ig_prefirelog 2: why a visible enemy got no pre-fire, at most twice a second per bot */
static int IG_PrefireNo(int c, const char *why, float de, float toward, int weapon)
{
	static float t[MAX_CLIENTS];

	if (LibVarValue("ig_prefirelog", "0") >= 2 && (FloatTime() - t[c] >= 0.5f || FloatTime() < t[c])) {
		t[c] = FloatTime();
		BotAI_Print(PRT_MESSAGE, "igprefireno %d %.1f %s dist %.0f toward %.0f weapon %d\n", c, FloatTime(), why, de, toward, weapon);
	}
	return 0;
}

int IG_Prefire(bot_state_t *bs, int weapon, float projspeed, int enemy, const vec3_t enemyorg, const vec3_t enemyvel, vec3_t aim)
{
	int c = bs->client, only = (int) LibVarValue("ig_prefireteam", "0"), mode = 0;
	bot_goal_t *own;
	vec3_t stand, d;
	float de, toward, te, tr;

	if (c < 0 || c >= MAX_CLIENTS) return 0;
	iggp_hold[c] = 0;
	if (gametype != GT_CTF || !LibVarValue("ig_prefire", "0") || BotCTFCarryingFlag(bs) || enemy < 0 || enemy >= MAX_CLIENTS) return 0;
	if (only && (only == 1) != (BotTeam(bs) == TEAM_RED)) return 0;
	if (BotTeam(bs) == TEAM_RED) { own = &ctf_redflag; if (bs->redflagstatus) return 0; }
	else if (BotTeam(bs) == TEAM_BLUE) { own = &ctf_blueflag; if (bs->blueflagstatus) return 0; }
	else return 0;
	VectorSubtract(own->origin, enemyorg, d);
	d[2] = 0;
	de = VectorNormalize(d);
	toward = d[0] * enemyvel[0] + d[1] * enemyvel[1];
	if (!own->areanum || (weapon != WP_ROCKET_LAUNCHER && weapon != WP_RAILGUN)) return IG_PrefireNo(c, "weapon", de, toward, weapon);
	if (LibVarValue("ig_prefire", "0") >= 2) {	/* by route: heading for our stand, from wherever; the bot near enough */
		if (Distance(bs->origin, own->origin) > LibVarValue("ig_prefirereach", "1200")) return IG_PrefireNo(c, "botfar", de, toward, weapon);
		if (de <= 64) te = 0;
		else if (!IG_PrefireRoute(enemy, enemyorg, enemyvel, own, BotTeam(bs), &te)) return IG_PrefireNo(c, "notheading", de, iggp_route[enemy].rate * 100, weapon);
	}
	else {
		if (!IG_InOurBase(bs, bs->origin)) return IG_PrefireNo(c, "notinbase", de, toward, weapon);
		if (de > LibVarValue("ig_prefirerange", "700")) return IG_PrefireNo(c, "far", de, toward, weapon);
		if (de > 64 && toward < LibVarValue("ig_prefirespeed", "150")) return IG_PrefireNo(c, "notclosing", de, toward, weapon);
		te = de > 64 ? (de - 32) / toward : 0;
	}
	VectorCopy(own->origin, stand);
	if (weapon == WP_ROCKET_LAUNCHER) {
		stand[2] -= 8;	/* the foot of the stand: the splash */
		if (!IG_GuardSees(bs->eye, stand)) return IG_PrefireNo(c, "standunseen", de, toward, weapon);
		tr = projspeed > 0 ? Distance(bs->eye, stand) / projspeed : 0;
		if (te < tr - LibVarValue("ig_prefirelate", "0.35")) return IG_PrefireNo(c, "late", de, toward, weapon);	/* too late: the stock aim */
		if (te > tr + 1.5f) return IG_PrefireNo(c, "early", de, toward, weapon);
		mode = te <= tr + LibVarValue("ig_prefireearly", "0.25") ? 1 : 2;
	}
	else {
		if (de <= 64) return 0;	/* there: shoot it (the stock aim) */
		if (te > 1.5f) return 0;
		stand[2] += 24;
		if (!IG_GuardSees(bs->eye, stand)) return 0;
		mode = 2;
	}
	VectorCopy(stand, aim);
	iggp_hold[c] = mode == 2;
	iggp_holdtime[c] = FloatTime();
	if (LibVarValue("ig_prefirelog", "0") && (mode == 1 || FloatTime() > iggp_logtime[c] + 1)) {
		iggp_logtime[c] = FloatTime();
		BotAI_Print(PRT_MESSAGE, "igprefire %d %.1f %s %s enemy %d at %.0f, %.2f s out (flight %.2f)\n", c, FloatTime(),
			weapon == WP_RAILGUN ? "rail" : "rocket", mode == 1 ? "fire" : "aim", enemy, de, te, weapon == WP_RAILGUN ? 0 : tr);
	}
	return mode;
}

/* the pre-fire drill: red's defender takes no item detours (BotNearbyGoal) */
int IG_PrefireDrillNoItems(bot_state_t *bs)
{
	return LibVarValue("ig_prefiredrill", "0") && BotTeam(bs) == TEAM_RED;
}

/* BotCheckAttack: holding the aim on our stand, not firing yet */
int IG_PrefireHold(bot_state_t *bs)
{
	/* the pre-fire drill (libvar ig_prefiredrill, the game's src/ig/ig_prefiredrill.c): blue's runner never fires */
	if (LibVarValue("ig_prefiredrill", "0") && BotTeam(bs) == TEAM_BLUE) return 1;
	return bs->client >= 0 && bs->client < MAX_CLIENTS && iggp_hold[bs->client] && iggp_holdtime[bs->client] >= FloatTime() - 0.001f;
}
