/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_carrier.c -- the flag carrier's stances (B3 of the CTF Bot Ideas doc; the 2026-12-01 design with
 * Billy: a fight is an interruption like an errand, and each task says what the bot does about enemies and items).
 *
 * The capture dash (libvar ig_dash): starts when the bot carries their flag, our flag is on its stand, and our stand
 * is within ig_dashtime (5) s of route or the bot is in our base (IG_InOurBase); the fastest line home, enemies
 * ignored (no retreat node, no turning to shoot), no item detours, no odds limit. Ends on the capture, on death,
 * or when our flag is taken mid-dash (the carrier is escaping again). */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_ig.h"
#include "ai_ig_mem.h"
#include "inv.h"

int IG_CarrierDash(bot_state_t *bs)
{
	bot_goal_t *own;
	int tt;

	if (gametype != GT_CTF || !LibVarValue("ig_dash", "0") || !BotCTFCarryingFlag(bs)) return 0;
	if ((BotTeam(bs) == TEAM_RED ? bs->redflagstatus : bs->blueflagstatus) != 0) return 0;	/* our flag not home */
	own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : &ctf_blueflag;
	if (!own->areanum) return 0;
	tt = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, own->areanum, TFL_DEFAULT);
	return (tt > 0 && tt <= LibVarValue("ig_dashtime", "5") * 100) || IG_InOurBase(bs, bs->origin);
}

/* Get in and get out (libvar ig_grabgo; Billy, 2026-12-01: attackers played deathmatch in the enemy flag room; the
 * stance table: "attacker in the enemy base: no engagements if the flag is reachable: grab and go; items: what is
 * ahead only"). A bot sent for their flag (get flag, attack their base) within ig_grabtime (4) s of route from their
 * stand, their flag on it: enemies ignored, no item detours, no arm-up errands -- straight to the flag. Measured
 * before (q2ctf1, 24 x 10 min): of 2697 visits only 6% took the flag; an enemy in sight 82% of the time, 53% of it
 * backing off while firing (the retreat node), 26% picking up items mid-fight, 9% making for the flag. */
/* The gate on get in and get out (libvar ig_grabgate, 1 with ig_grabgo; the design: "no engagements if the flag is
 * reachable"; "hurt in the enemy base: a way out without a fight"). Alone, get in and get out took the flag in 28% of
 * visits against 6%, both flags were out about 80% of the time and standoffs never ended. The grab goes ahead only
 * for a bot armed (a power weapon with ammo), with health + armour at least ig_grabfit (100), that has not seen more
 * enemies than mates in their base in the last 5 s; otherwise the stock attacker (with its arm-up) as before. */
static int IG_SeenInTheirBase(bot_state_t *bs, int type, bot_goal_t *theirs)
{
	igmem_t *m = IG_Mem(bs->client);
	float now = FloatTime(), base = LibVarValue("ig_basetime", "4") * 100;
	int i, n = 0, area, tt;

	for (i = 0; i < m->enemies.num; i++) {
		igm_entry_t *e = &m->enemies.entry[i];
		if (e->type != type || now - e->when > 5) continue;
		area = BotPointAreaNum(e->where);
		if (area <= 0) continue;
		tt = trap_AAS_AreaTravelTimeToGoalArea(area, e->where, theirs->areanum, TFL_DEFAULT);
		if (tt > 0 && tt <= base) n++;
	}
	return n;
}

static int IG_GrabGate(bot_state_t *bs, bot_goal_t *theirs)
{
	if (!LibVarValue("ig_grabgate", "1")) return 1;
	if (!IG_ArmArmed(bs)) return 0;
	if (bs->inventory[INVENTORY_HEALTH] + bs->inventory[INVENTORY_ARMOR] < LibVarValue("ig_grabfit", "100")) return 0;
	return IG_SeenInTheirBase(bs, IGS_ENEMY, theirs) <= IG_SeenInTheirBase(bs, IGS_MATE, theirs);
}

/* The runner (libvar ig_runner; Billy, 2026-12-06: the one meant to take the flag gets in with as little fighting as
 * possible and gets out; the others support it and may fight -- sitting in their flag room dueling is a waste). One
 * bot a team: of its bots getting their flag (not carrying, alive), the one soonest to their stand by route, kept while
 * it lives, has the task and is not ig_runnerswap (1.5) times slower than the soonest. The runner's get in and get out
 * starts ig_runnertime (6) s of route out and has no gate (fit or not, it goes); the others keep the gate.
 * ig_runnerteam 1/2: one team only.
 * The quad holder (ig_runnerquad 1; Billy, 2026-12-07: a carrier with the quad has the edge, use it): may run, and is
 * picked first -- its route time counted ig_runnerquadmul (0.5) of itself. It still fights its way in (no grab-and-go:
 * IG_GrabAndGo), the quad push's escorts with it. Off (0): the quad holder never runs (it pushes). */
extern bot_state_t *botstates[MAX_CLIENTS];
static int igrun_who[2] = {-1, -1};
static float igrun_check[2];

static int IG_RunnerTT(bot_state_t *m, bot_goal_t *theirs)
{
	int tt, quad;

	if (!m || !m->inuse || BotIsDead(m) || BotCTFCarryingFlag(m) || m->ltgtype != LTG_GETFLAG || m->areanum <= 0) return -1;
	quad = IG_QuadHolding(m);
	if (quad && !LibVarValue("ig_runnerquad", "0")) return -1;
	if (LibVarValue("ig_runnerarmed", "0") && IG_ArmOn() && !IG_ArmArmed(m) &&
		(!LibVarValue("ig_stackteam", "0") || ((int) LibVarValue("ig_stackteam", "0") == 1) == (BotTeam(m) == TEAM_RED))) return -1;	/* (only an armed bot runs: ig_runnerarmed) */	/* (the quad holder fights, ig_quad) */
	tt = trap_AAS_AreaTravelTimeToGoalArea(m->areanum, m->origin, theirs->areanum, TFL_DEFAULT);
	if (quad && tt > 0) tt = (int) (tt * LibVarValue("ig_runnerquadmul", "0.5")) + 1;	/* (picked first) */
	return tt;
}

int IG_Runner(bot_state_t *bs)
{
	int only = (int) LibVarValue("ig_runnerteam", "0"), t = BotTeam(bs) == TEAM_RED ? 0 : 1, i, tt, best = -1, besttt = 0, cur;
	float now = FloatTime();
	bot_goal_t *theirs;

	if (gametype != GT_CTF || !LibVarValue("ig_runner", "0") || (only && (only == 1) != (t == 0))) return 0;
	theirs = t == 0 ? &ctf_blueflag : &ctf_redflag;
	if (!theirs->areanum) return 0;
	if (now < igrun_check[t] - 60) igrun_check[t] = 0;	/* a new map's clock */
	if (now - igrun_check[t] >= 0.5f) {
		igrun_check[t] = now;
		for (i = 0; i < MAX_CLIENTS; i++) {
			if (!botstates[i] || BotTeam(botstates[i]) != BotTeam(bs)) continue;
			tt = IG_RunnerTT(botstates[i], theirs);
			if (tt > 0 && (best < 0 || tt < besttt)) { best = i; besttt = tt; }
		}
		cur = igrun_who[t];
		if (cur >= 0 && botstates[cur] && BotTeam(botstates[cur]) == BotTeam(bs) && (tt = IG_RunnerTT(botstates[cur], theirs)) > 0 &&
			tt <= besttt * LibVarValue("ig_runnerswap", "1.5")) best = cur;
		if (best != igrun_who[t] && best >= 0 && LibVarValue("ig_runnerlog", "0"))
			BotAI_Print(PRT_MESSAGE, "igrunner %d %.1f team %d tt %d\n", best, now, t, besttt);
		igrun_who[t] = best;
	}
	return igrun_who[t] == bs->client;
}

int IG_GrabAndGo(bot_state_t *bs)
{
	bot_goal_t *theirs;
	int tt, runner;

	if (gametype != GT_CTF || !LibVarValue("ig_grabgo", "0") || BotCTFCarryingFlag(bs) || IG_QuadHolding(bs)) return 0;	/* (the quad holder fights its way in, ig_quad) */
	if (bs->ltgtype != LTG_GETFLAG && bs->ltgtype != LTG_ATTACKENEMYBASE) return 0;
	if ((BotTeam(bs) == TEAM_RED ? bs->blueflagstatus : bs->redflagstatus) != 0) return 0;	/* their flag not home */
	theirs = BotTeam(bs) == TEAM_RED ? &ctf_blueflag : &ctf_redflag;
	if (!theirs->areanum) return 0;
	tt = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, theirs->areanum, TFL_DEFAULT);
	runner = bs->ltgtype == LTG_GETFLAG && IG_Runner(bs);
	if (tt <= 0 || tt > (runner ? LibVarValue("ig_runnertime", "6") : LibVarValue("ig_grabtime", "4")) * 100) return 0;
	if (runner && LibVarValue("ig_runnerlog", "0")) {	/* what the runner carries as it commits */
		static float last[MAX_CLIENTS];
		float now = FloatTime();
		if (now - last[bs->client] > 10 || now < last[bs->client]) {
			last[bs->client] = now;
			BotAI_Print(PRT_MESSAGE, "igrunkit %d %.1f armed %d health %d armor %d rl %d rg %d cg %d hb %d ssg %d gl %d\n", bs->client, now,
				IG_ArmArmed(bs), bs->inventory[INVENTORY_HEALTH], bs->inventory[INVENTORY_ARMOR],
				bs->inventory[INVENTORY_ROCKETLAUNCHER] > 0, bs->inventory[INVENTORY_RAILGUN] > 0, bs->inventory[INVENTORY_CHAINGUN] > 0,
				bs->inventory[INVENTORY_HYPERBLASTER] > 0, bs->inventory[INVENTORY_SUPERSHOTGUN] > 0, bs->inventory[INVENTORY_GRENADELAUNCHER] > 0);
		}
	}
	return runner || IG_GrabGate(bs, theirs);
}

/* the task says enemies are ignored now: the capture dash, or get in and get out */
int IG_IgnoreEnemies(bot_state_t *bs)
{
	return IG_CarrierDash(bs) || IG_GrabAndGo(bs);
}

/* The standoff (libvar ig_hold; Billy, 2026-12-02 on 27914): a carrier whose own flag is not on its stand.
 *  - roam: an enemy carries our flag. The carrier stays around our base and keeps moving: it re-arms from our base
 *    (IG_ArmCarrierItem: what an arm-up would want, within ig_holdarmdist 900 of our stand) when not armed or fit,
 *    else moves between spots in our base hidden from where it saw enemies in the last ig_holdseen (10) s, a new one
 *    when it gets there or every ig_roamtime (4) s; never parked on the stand.
 *  - hold: our flag lies dropped, waiting to be returned (we killed their carrier). The carrier waits at a spot
 *    near our stand, hidden as above, ready to capture the moment it is back.
 *  - overrun (ig_overrun): at least two enemies, and more enemies than mates, seen in our base in the last 5 s: high
 *    ground in our half (ig_holdhigh, 64 units over our stand), away from the enemies, near a mate it saw, moving
 *    between spots; it clears when the bot sees the balance restored or after 10 s without a look.
 * The stock carrier touched its empty stand and wandered near the base 5-15 s with no goal; item goals pulled it out
 * -- 78 of 92 carriers killed died with both flags out (2026-11-29). Spots: the areas within ig_holdbase (3) s of our
 * stand (base), and in our half 64 units higher (high), listed once a map. Only once the carrier is in our base
 * (overrun aside): before that, the stock rush home. */
#include "../botlib/be_ig_hook.h"

#define IGH_SPOTS	96
static struct { int n, area[IGH_SPOTS]; vec3_t p[IGH_SPOTS]; } igh_base[2], igh_high[2];
static int igh_built[2], igh_builtfor[2];	/* (our stand's area and the area count it was built for: a new map rebuilds) */
static float igh_builttime[2];
static struct { int area, overrun, from, mode, item; vec3_t p, fromp; float next, overrunsince, itemuntil; bot_goal_t itemgoal; } igh[MAX_CLIENTS];	/* from: the bot's last area on the ground; mode: IGH_* */
enum { IGH_NONE, IGH_ROAM, IGH_HOLD, IGH_OVERRUN };

static int IG_HoldCmpZ(const void *a, const void *b)
{
	float d = ((const float *) a)[1] - ((const float *) b)[1];
	return d < 0 ? 1 : d > 0 ? -1 : 0;	/* highest first */
}

/* the spots: base = areas within ig_holdbase (3) s of our stand; high = our half outside the base (nearer our stand
 * than theirs), its highest ig_holdhighpart (0.25) -- on q2ctf1 the stands sit near the top of each base, so "higher
 * than our stand" left a dozen ledges none could walk to */
static void IG_HoldSpots(bot_state_t *bs, int t, bot_goal_t *own, bot_goal_t *their)
{
	int a, n = IG_AASNumAreas(), nb = 0, nh = 0, tto, ttt, k, keep;
	static int ab[4096];
	static float ah[4096][2];	/* area, z */
	vec3_t p;
	float basemax = LibVarValue("ig_holdbase", "3") * 100;

	for (a = 1; a < n; a++) {
		if (!IG_AASStandPoint(a, p)) continue;
		tto = trap_AAS_AreaTravelTimeToGoalArea(a, p, own->areanum, TFL_DEFAULT);
		if (tto <= 0) continue;
		if (tto <= basemax) { if (nb < 4096) ab[nb++] = a; continue; }
		ttt = trap_AAS_AreaTravelTimeToGoalArea(a, p, their->areanum, TFL_DEFAULT);
		if (ttt > 0 && tto < ttt && nh < 4096) { ah[nh][0] = a; ah[nh][1] = p[2]; nh++; }
	}
	qsort(ah, nh, sizeof(ah[0]), IG_HoldCmpZ);
	keep = (int) (nh * LibVarValue("ig_holdhighpart", "0.25"));
	igh_base[t].n = igh_high[t].n = 0;
	for (k = 0; k < IGH_SPOTS && k < nb; k++) {
		a = ab[(int) ((float) k * nb / (nb < IGH_SPOTS ? nb : IGH_SPOTS))];
		igh_base[t].area[k] = a; IG_AASStandPoint(a, igh_base[t].p[k]); igh_base[t].n++;
	}
	for (k = 0; k < IGH_SPOTS && k < keep; k++) {
		a = (int) ah[(int) ((float) k * keep / (keep < IGH_SPOTS ? keep : IGH_SPOTS))][0];
		igh_high[t].area[k] = a; IG_AASStandPoint(a, igh_high[t].p[k]); igh_high[t].n++;
	}
	igh_built[t] = 1;
	igh_builtfor[t] = own->areanum * 65536 + n;
	igh_builttime[t] = FloatTime();
	if (LibVarValue("ig_holdlog", "0"))
		BotAI_Print(PRT_MESSAGE, "ighold spots team %d base %d (of %d) high %d (of %d in our half, z %.0f and up)\n", t, igh_base[t].n, nb,
			igh_high[t].n, nh, keep > 0 ? ah[keep - 1][1] : 0);
}

/* how many of the enemies the bot saw in the last maxage s could see point */
static int IG_HoldExposed(bot_state_t *bs, const vec3_t point, float maxage)
{
	igmem_t *m = IG_Mem(bs->client);
	vec3_t eye, them;
	bsp_trace_t tr;
	int i, n = 0;
	float now = FloatTime();

	VectorCopy(point, eye);
	eye[2] += 22;
	for (i = 0; i < m->enemies.num; i++) {
		igm_entry_t *e = &m->enemies.entry[i];
		if (e->type != IGS_ENEMY || now - e->when > maxage) continue;
		VectorCopy(e->where, them);
		them[2] += 22;
		BotAI_Trace(&tr, eye, NULL, NULL, them, bs->entitynum, CONTENTS_SOLID | CONTENTS_PLAYERCLIP);
		if (tr.fraction >= 1) n++;
	}
	return n;
}

/* nearest distance from point to an enemy (or mate) seen in the last maxage s; 9999 if none */
static float IG_HoldNearest(bot_state_t *bs, const vec3_t point, int type, float maxage)
{
	igmem_t *m = IG_Mem(bs->client);
	float d, best = 9999, now = FloatTime();
	int i;

	for (i = 0; i < m->enemies.num; i++) {
		igm_entry_t *e = &m->enemies.entry[i];
		if (e->type != type || now - e->when > maxage) continue;
		d = Distance(point, e->where);
		if (d < best) best = d;
	}
	return best;
}

/* our flag dropped (not on its stand, and no player carries it): the HUD shows players as much */
static int IG_OurFlagDropped(bot_state_t *bs)
{
	aas_entityinfo_t ent;
	int i, bit = BotTeam(bs) == TEAM_RED ? (1 << PW_REDFLAG) : (1 << PW_BLUEFLAG);

	for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {
		BotEntityInfo(i, &ent);
		if (ent.valid && !EntityIsDead(&ent) && (ent.powerups & bit)) return 0;
	}
	return 1;
}

int IG_StandoffGoal(bot_state_t *bs, bot_goal_t *goal)
{
	bot_goal_t *own, *their;
	int c = bs->client, t, i, best = -1, overrun, enemies, mates, tt, mode;
	float now = FloatTime(), score, bestscore = 0, seen = LibVarValue("ig_holdseen", "10");
	vec3_t *pts;
	int *areas, num;

	if (gametype != GT_CTF || !LibVarValue("ig_hold", "0") || c < 0 || c >= MAX_CLIENTS || !BotCTFCarryingFlag(bs)) return 0;
	if ((BotTeam(bs) == TEAM_RED ? bs->redflagstatus : bs->blueflagstatus) == 0) { igh[c].area = 0; igh[c].mode = IGH_NONE; return 0; }	/* our flag home: the dash */
	t = BotTeam(bs) == TEAM_RED ? 0 : 1;
	own = t == 0 ? &ctf_redflag : &ctf_blueflag;
	their = t == 0 ? &ctf_blueflag : &ctf_redflag;
	if (!own->areanum || !their->areanum) return 0;
	if (!igh_built[t] || now < igh_builttime[t] || igh_builtfor[t] != own->areanum * 65536 + IG_AASNumAreas()) IG_HoldSpots(bs, t, own, their);
	if (now < igh[c].next - 60 || now < igh[c].itemuntil - 60) igh[c].next = igh[c].itemuntil = 0;	/* a new map's clock */
	if (bs->areanum > 0) { igh[c].from = bs->areanum; VectorCopy(bs->origin, igh[c].fromp); }	/* (in the air: none) */
	/* overrun: seen in our base in the last 5 s */
	enemies = IG_MemSeenCount(bs, IGS_ENEMY, 5, 1);
	mates = IG_MemSeenCount(bs, IGS_MATE, 5, 1);
	overrun = LibVarValue("ig_overrun", "1") && enemies >= 2 && enemies > mates;
	if (overrun) { igh[c].overrun = 1; igh[c].overrunsince = now; }
	else if (igh[c].overrun && (now - igh[c].overrunsince > 10 || (mates >= enemies && mates > 0))) igh[c].overrun = 0;
	mode = igh[c].overrun ? IGH_OVERRUN : IG_OurFlagDropped(bs) ? IGH_HOLD : IGH_ROAM;
	if (mode != igh[c].mode) { igh[c].mode = mode; igh[c].next = 0; igh[c].item = 0; }	/* a new mode: choose at once (Phobos sat at his spot when the base was overrun, 27914) */
	/* not in our base yet and not overrun: the stock rush home */
	if (mode != IGH_OVERRUN && !IG_InOurBase(bs, bs->origin)) { igh[c].area = 0; return 0; }
	/* roam: re-arm from our base first */
	if (mode == IGH_ROAM) {
		if (igh[c].item && (now > igh[c].itemuntil || trap_BotTouchingGoal(bs->origin, &igh[c].itemgoal))) { igh[c].item = 0; igh[c].next = 0; }
		if (!igh[c].item && now >= igh[c].next && IG_ArmCarrierItem(bs, bs->tfl, &igh[c].itemgoal)) {
			igh[c].item = 1;
			igh[c].itemuntil = now + 8;
			if (LibVarValue("ig_holdlog", "0")) {
				char name[48];
				trap_BotGoalName(igh[c].itemgoal.number, name, sizeof(name));
				BotAI_Print(PRT_MESSAGE, "ighold %d %.1f re-arm %s\n", c, now, name);
			}
		}
		if (igh[c].item) { *goal = igh[c].itemgoal; return 1; }
		if (igh[c].area && Distance(bs->origin, igh[c].p) < 64) igh[c].next = 0;	/* there: on to the next */
	}
	if (!igh[c].area || now >= igh[c].next) {
		igh[c].next = now + (mode == IGH_ROAM ? LibVarValue("ig_roamtime", "4") : LibVarValue("ig_holdthink", "2"));
		pts = mode == IGH_OVERRUN ? igh_high[t].p : igh_base[t].p;
		areas = mode == IGH_OVERRUN ? igh_high[t].area : igh_base[t].area;
		num = mode == IGH_OVERRUN ? igh_high[t].n : igh_base[t].n;
		if (mode == IGH_OVERRUN && !num) { pts = igh_base[t].p; areas = igh_base[t].area; num = igh_base[t].n; }
		for (i = 0; i < num; i++) {
			if (areas[i] == own->areanum) continue;	/* never parked on the stand */
			score = 1000 * IG_HoldExposed(bs, pts[i], seen);
			if (mode == IGH_OVERRUN) {
				float ne = IG_HoldNearest(bs, pts[i], IGS_ENEMY, seen);
				score -= 0.5f * (ne < 9999 ? ne : 1500);
				if (IG_HoldNearest(bs, pts[i], IGS_MATE, seen) < 400) score -= 200;
				if (areas[i] == igh[c].area) score += LibVarValue("ig_overrunmove", "100");	/* move on */
			} else if (mode == IGH_HOLD) {
				tt = trap_AAS_AreaTravelTimeToGoalArea(areas[i], pts[i], own->areanum, TFL_DEFAULT);
				score += tt > 0 ? tt : 500;	/* near the stand, to capture at once */
				if (areas[i] == igh[c].area) score -= 150;	/* keep the spot unless another is clearly better */
			} else {
				score += 300 * random();	/* roam: a varied round of the base */
				if (Distance(pts[i], bs->origin) < 200) score += 300;	/* somewhere else */
			}
			/* from the bot's last ground area: mid-hop it has none, and every spot looked out of reach */
			tt = igh[c].from > 0 ? trap_AAS_AreaTravelTimeToGoalArea(igh[c].from, igh[c].fromp, areas[i], bs->tfl) : 0;	/* (the carrier's own travel flags: the grapple too) */
			if (tt <= 0) continue;
			score += 0.3f * tt;	/* (a spot it can reach soon) */
			if (best < 0 || score < bestscore) { best = i; bestscore = score; }
		}
		if (best < 0) {
			if (LibVarValue("ig_holdlog", "0") >= 2)
				BotAI_Print(PRT_MESSAGE, "ighold %d %.1f none of %d %s spots reachable from area %d\n", c, now, num, mode == IGH_OVERRUN ? "high" : "base", igh[c].from);
			igh[c].next = 0;	/* none reachable from here: look again next think */
			if (!igh[c].area) return 0;
		} else {
			if (LibVarValue("ig_holdlog", "0") && areas[best] != igh[c].area)
				BotAI_Print(PRT_MESSAGE, "ighold %d %.1f %s at %.0f %.0f %.0f to %.0f %.0f %.0f score %.0f seen %d/%d\n", c, now,
					mode == IGH_OVERRUN ? "overrun" : mode == IGH_HOLD ? "hold" : "roam", bs->origin[0], bs->origin[1], bs->origin[2],
					pts[best][0], pts[best][1], pts[best][2], bestscore, enemies, mates);
			igh[c].area = areas[best];
			VectorCopy(pts[best], igh[c].p);
		}
	}
	memset(goal, 0, sizeof(*goal));
	VectorCopy(igh[c].p, goal->origin);
	goal->areanum = igh[c].area;
	VectorSet(goal->mins, -8, -8, -8);
	VectorSet(goal->maxs, 8, 8, 8);
	return 1;
}

/* for the chase line (ai_ig_status.c): what the standoff carrier is doing, or NULL */
const char *IG_HoldState(int client)
{
	if (client < 0 || client >= MAX_CLIENTS || !igh[client].mode || (!igh[client].area && !igh[client].item)) return NULL;
	if (igh[client].mode == IGH_OVERRUN) return "standoff, overrun";
	if (igh[client].mode == IGH_HOLD) return "hold";
	return igh[client].item ? "standoff, re-arm" : "standoff, roam";
}

/* Returning our flag (B5 of the CTF Bot Ideas doc; libvar ig_returns; the stance table: "return our flag (dropped,
 * close): go, armed or not" and "our flag taken (hunt the carrier): engage; unarmed: re-arm first").
 *  - Dropped (IG_ReturnDropped, before the arm-up): our flag lying within ig_returnclose (5) s of route -- a free bot
 *    (not carrying their flag) goes to touch it, armed or not. Stock bots only took it as a nearby item.
 *  - The hunt (IG_HuntGoal, after the arm-up): an enemy carries our flag and the bot's task is to return it -- it makes
 *    for where it last saw that carrier (its memory's IGS_CARRIER, ig_huntseen 10 s); stock went to their stand. */
int IG_OurFlagCarried(bot_state_t *bs)
{
	return (BotTeam(bs) == TEAM_RED ? bs->redflagstatus : bs->blueflagstatus) != 0 && !IG_OurFlagDropped(bs);
}

static int igr_state[MAX_CLIENTS];	/* for the chase line: 1 dropped flag, 2 hunting the carrier */

int IG_ReturnDropped(bot_state_t *bs, bot_goal_t *goal)
{
	int c = bs->client, tt;

	if (c >= 0 && c < MAX_CLIENTS) igr_state[c] = 0;
	if (gametype != GT_CTF || !LibVarValue("ig_returns", "0") || BotCTFCarryingFlag(bs)) return 0;
	if ((BotTeam(bs) == TEAM_RED ? bs->redflagstatus : bs->blueflagstatus) == 0) return 0;
	if (!IG_DroppedItemGoal(BotTeam(bs) == TEAM_RED ? "item_flag_team1" : "item_flag_team2", goal)) return 0;
	tt = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, goal->areanum, bs->tfl);
	if (tt <= 0 || tt > LibVarValue("ig_returnclose", "5") * 100) return 0;
	if (c >= 0 && c < MAX_CLIENTS && LibVarValue("ig_droppednow", "0")) {	/* at it 2 s and not touched: not there, leave it 10 s */
		static float near[MAX_CLIENTS], skip[MAX_CLIENTS];
		float now = FloatTime();
		vec3_t d;
		if (now < skip[c] && now > skip[c] - 11) return 0;
		VectorSubtract(goal->origin, bs->origin, d);
		d[2] = 0;
		if (VectorLength(d) > 48) near[c] = 0;
		else if (!near[c] || now < near[c]) near[c] = now;
		else if (now - near[c] > 2) { near[c] = 0; skip[c] = now + 10; return 0; }
	}
	if (c >= 0 && c < MAX_CLIENTS) igr_state[c] = 1;
	return 1;
}

int IG_HuntGoal(bot_state_t *bs, bot_goal_t *goal)
{
	igmem_t *m;
	igm_entry_t *e, *best = NULL;
	int i, c = bs->client, area;
	float now = FloatTime();

	if (gametype != GT_CTF || !LibVarValue("ig_returns", "0") || BotCTFCarryingFlag(bs) || c < 0 || c >= MAX_CLIENTS) return 0;
	if ((bs->ltgtype != LTG_RETURNFLAG && IG_Role(c) != IGR_MID) || !IG_OurFlagCarried(bs)) return 0;	/* (a midfielder hunts too) */
	m = IG_Mem(c);
	for (i = 0; i < m->enemies.num; i++) {
		e = &m->enemies.entry[i];
		if (e->type == IGS_CARRIER && now - e->when <= LibVarValue("ig_huntseen", "10") && (!best || e->when > best->when)) best = e;
	}
	if (!best) return 0;
	area = BotPointAreaNum(best->where);
	if (area <= 0) return 0;
	memset(goal, 0, sizeof(*goal));
	VectorCopy(best->where, goal->origin);
	goal->areanum = area;
	VectorSet(goal->mins, -8, -8, -8);
	VectorSet(goal->maxs, 8, 8, 8);
	igr_state[c] = 2;
	return 1;
}

/* The search (ig_returns; Billy, 2026-12-02: stock returners went to their flag stand and camped it -- the enemy
 * carrier, roaming its base under the same rules, never came): a bot to return our flag, with no sighting of the
 * carrier in the last ig_huntseen (10) s, searches their base -- the spots their carrier hides in (the hold's spot
 * list, built for their team). It takes the spot it can reach soonest that it has not looked at in the last
 * ig_searchrecent (20) s and that no mate searching is heading for within 300 units (so two or three searchers come
 * from different sides), a new one on arrival or every ig_searchtime (8) s. A sighting turns the search into the
 * hunt. */
static struct { int spot; float until, looked[IGH_SPOTS]; } igs[MAX_CLIENTS];

int IG_SearchGoal(bot_state_t *bs, bot_goal_t *goal)
{
	bot_goal_t *own, *their;
	int c = bs->client, t, i, j, best = -1, tt;
	float now = FloatTime(), score, bestscore = 0;

	if (gametype != GT_CTF || !LibVarValue("ig_returns", "0") || BotCTFCarryingFlag(bs) || c < 0 || c >= MAX_CLIENTS) return 0;
	if (!((bs->ltgtype == LTG_RETURNFLAG || IG_Job(c) == IGJ_CUTOFF || IG_FCLocked(bs)) && IG_OurFlagCarried(bs)) && IG_Job(c) != IGJ_WAIT) {	/* (a defender locked on to the carrier searches too, ig_fclock) */ igs[c].spot = -1; return 0; }	/* (ig_rolejobs: a cut-off with no intercept searches; an attacker waits there) */
	t = BotTeam(bs) == TEAM_RED ? 1 : 0;	/* their team's index */
	own = t == 0 ? &ctf_redflag : &ctf_blueflag;	/* (their stand, as the hold's spots are built from a team's own) */
	their = t == 0 ? &ctf_blueflag : &ctf_redflag;
	if (!own->areanum || !their->areanum) return 0;
	if (!igh_built[t] || now < igh_builttime[t] || igh_builtfor[t] != own->areanum * 65536 + IG_AASNumAreas()) IG_HoldSpots(bs, t, own, their);
	if (!igh_base[t].n) return 0;
	if (now < igs[c].until - 60) { igs[c].until = 0; memset(igs[c].looked, 0, sizeof(igs[c].looked)); }	/* a new map's clock */
	if (igs[c].spot >= igh_base[t].n) igs[c].spot = -1;
	if (igs[c].spot >= 0 && Distance(bs->origin, igh_base[t].p[igs[c].spot]) < 96) {	/* there: looked */
		igs[c].looked[igs[c].spot] = now;
		igs[c].spot = -1;
	}
	if (igs[c].spot < 0 || now > igs[c].until) {
		for (i = 0; i < igh_base[t].n; i++) {
			tt = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum > 0 ? bs->areanum : igh_base[t].area[i], bs->origin, igh_base[t].area[i], bs->tfl);
			if (tt <= 0) continue;
			score = tt + 100 * random();
			if (igs[c].looked[i] && now - igs[c].looked[i] < LibVarValue("ig_searchrecent", "20")) score += 400;
			for (j = 0; j < MAX_CLIENTS; j++)	/* a mate already heading near it: another side */
				if (j != c && igs[j].spot >= 0 && igs[j].spot < igh_base[t].n && now <= igs[j].until && BotSameTeam(bs, j) &&
					Distance(igh_base[t].p[igs[j].spot], igh_base[t].p[i]) < 300) score += 600;
			if (best < 0 || score < bestscore) { best = i; bestscore = score; }
		}
		if (best < 0) return 0;
		igs[c].spot = best;
		igs[c].until = now + LibVarValue("ig_searchtime", "8");
	}
	memset(goal, 0, sizeof(*goal));
	VectorCopy(igh_base[t].p[igs[c].spot], goal->origin);
	goal->areanum = igh_base[t].area[igs[c].spot];
	VectorSet(goal->mins, -8, -8, -8);
	VectorSet(goal->maxs, 8, 8, 8);
	igr_state[c] = IG_Job(c) == IGJ_WAIT ? 4 : 3;
	return 1;
}

/* for the chase line */
const char *IG_ReturnState(int client)
{
	if (client < 0 || client >= MAX_CLIENTS) return NULL;
	return igr_state[client] == 1 ? "return: dropped flag" : igr_state[client] == 2 ? "hunt: carrier last seen" :
		igr_state[client] == 3 ? "search: their base" : igr_state[client] == 4 ? "wait: their base" : NULL;
}

/* A carrier's item detour gone wrong (libvar ig_fcdetour, off; Billy, 2026-12-06: the carrier went down the ramp, then
 * back toward their base). A carrier takes items within 0.5 s (stock), but on q2ctf1 the shards beside the middle
 * corridor share a long area with it: "1 away" by the route, the bot ran on past them and kept going for the shard
 * with home ever farther -- 9 of 19 carrier turn-backs in 3 matches (after the hook rule, ig_planfcback). Dropped when
 * the item is more than ig_fcdetour (100, in 1/100 s) away, or home is more than 1.5 x that farther than when the detour
 * began. Not within 3 s of home (the standoff's re-arming there) */
int IG_CarrierDetourOff(bot_state_t *bs, bot_goal_t *goal)
{
	static int num[MAX_CLIENTS], home0[MAX_CLIENTS];
	static float since[MAX_CLIENTS];
	int c = bs->client, home, tt;
	float lim = LibVarValue("ig_fcdetour", "0"), now = FloatTime();
	bot_goal_t *own;

	if (lim <= 0 || c < 0 || c >= MAX_CLIENTS || gametype != GT_CTF || !BotCTFCarryingFlag(bs) || bs->areanum <= 0 || goal->areanum <= 0) return 0;
	own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : &ctf_blueflag;
	if (own->areanum <= 0) return 0;
	home = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, own->areanum, bs->tfl);
	if (home <= 300) return 0;
	if (num[c] != goal->number || now < since[c] || now - since[c] > 15) { num[c] = goal->number; since[c] = now; home0[c] = home; }
	tt = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, goal->areanum, bs->tfl);
	if ((tt > 0 && tt <= lim) && home <= home0[c] + 1.5f * lim) return 0;
	if (LibVarValue("ig_fcdetourlog", "0"))
		BotAI_Print(PRT_MESSAGE, "igfcdetour %d %.1f item tt %d home %d (was %d) dropped\n", c, now, tt, home, home0[c]);
	num[c] = -1;
	trap_BotSetAvoidGoalTime(bs->gs, goal->number, 10);
	return 1;
}
