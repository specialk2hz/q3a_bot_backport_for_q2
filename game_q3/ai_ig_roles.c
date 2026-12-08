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
 * from the way people play: one defender, a middle, the rest on offense). Humans count in the team's size and play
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
int AAS_AreaRouteToGoalArea(int areanum, vec3_t origin, int goalareanum, int travelflags, int *traveltime, int *reachnum);
void AAS_ReachabilityFromNum(int num, struct aas_reachability_s *reach);
#include "ai_ig_mem.h"
#include "../botlib/be_ig_hook.h"
#include "ai_dmnet.h"
#include "inv.h"

extern bot_state_t *botstates[MAX_CLIENTS];
qboolean EntityCarriesFlag(aas_entityinfo_t *entinfo);

static int igrole[MAX_CLIENTS];	/* IGR_* */
static int igrole_size[2], igrole_hsig[2];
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

/* Humans' roles, read from what they do (libvar ig_rolehuman, off; Billy, 2026-12-04: the roles went round the
 * bots as if the human were not there -- with him defending, two defenders). Once a second, where each human is
 * between our stand (0) and theirs (1) by route, carrying their flag counting as 1, averaged over about the last
 * half minute (ig_rolehumanwindow, 30 s; 60 until 2026-12-05: Billy found the switch to the middle a minute late). Defense at ig_rolehumandef (0.3) or under, offense at ig_rolehumanoff (0.55)
 * or over, else the middle. A new reading comes ig_rolehumanhold (8) s after the last at the soonest; none in the first 20 s
 * of data (then the human counts as before: in the team's size, no role). The bots take the shares the humans leave.
 * A stand-in for the benches: ig_rolestandin <client + 1> treats that bot as a human, its own role pinned to
 * ig_rolestandinrole (1 defend, 2 middle, 3 attack). ig_rolehumanlog 1 logs each new reading, 2 the average too. */
static struct { float x, seen, since, told; int role, cand, toldrole; } igh_hum[MAX_CLIENTS];

static int IG_IsStandIn(int client)
{
	return (int) LibVarValue("ig_rolestandin", "0") == client + 1;
}

static int IG_RoleHuman(int client)
{
	return LibVarValue("ig_rolehuman", "0") && client >= 0 && client < MAX_CLIENTS ? igh_hum[client].role : IGR_NONE;
}

/* the role a human chose (IG-62: the game's My Role menu and `role` command): libvar ig_rolepicks, a digit per
 * client slot, 0 auto, 1 defense, 2 middle, 3 offense */
static int IG_RolePicked(int client)
{
	char *s = LibVarGetString("ig_rolepicks");
	int n = s ? (int) strlen(s) : 0;

	if (client < 0 || client >= n || s[client] < '1' || s[client] > '3') return IGR_NONE;
	return s[client] - '0';	/* IGR_DEFEND 1, IGR_MID 2, IGR_ATTACK 3 */
}

/* the reading, to the game (IG-62: `role`, the My Role row), sent by a bot on the human's team -- the brain speaks
 * only through bots: `ig_rolesaw <client> <role>` on a change and every 5 s */
static void IG_RoleHumanTell(bot_state_t *any, int i, float now)
{
	if (igh_hum[i].role == igh_hum[i].toldrole && now - igh_hum[i].told < 5 && now >= igh_hum[i].told) return;
	trap_EA_Command(any->client, va("ig_rolesaw %d %d", i, igh_hum[i].role));
	igh_hum[i].toldrole = igh_hum[i].role;
	igh_hum[i].told = now;
}

static void IG_RoleHumanTrack(bot_state_t *any, int i, float now)
{
	aas_entityinfo_t ent;
	bot_goal_t *own = BotTeam(any) == TEAM_RED ? &ctf_redflag : &ctf_blueflag, *their = BotTeam(any) == TEAM_RED ? &ctf_blueflag : &ctf_redflag;
	float tau = LibVarValue("ig_rolehumanwindow", "30"), w, x;
	int area, to, tt, cand;

	BotEntityInfo(i, &ent);
	if (!ent.valid || EntityIsDead(&ent) || !own->areanum || !their->areanum) return;
	if (now < igh_hum[i].since) memset(&igh_hum[i], 0, sizeof(igh_hum[i]));	/* a new map's clock */
	if (EntityCarriesFlag(&ent)) x = 1;
	else {
		if ((area = BotPointAreaNum(ent.origin)) <= 0) return;
		to = trap_AAS_AreaTravelTimeToGoalArea(area, ent.origin, own->areanum, TFL_DEFAULT);
		tt = trap_AAS_AreaTravelTimeToGoalArea(area, ent.origin, their->areanum, TFL_DEFAULT);
		if (to <= 0 || tt <= 0) return;
		x = (float) to / (to + tt);	/* 0 at our stand, 1 at theirs, by route */
	}
	w = tau > 1 ? exp(-1.0 / tau) : 0;
	igh_hum[i].x = igh_hum[i].seen < 1 ? x : igh_hum[i].x * w + (1 - w) * x;
	igh_hum[i].seen += 1;
	if (LibVarValue("ig_rolehumanlog", "0") >= 2 && ((int) igh_hum[i].seen) % 15 == 0)
		BotAI_Print(PRT_MESSAGE, "igrolehumanshare %d %.1f x %.2f (now %.2f)\n", i, now, igh_hum[i].x, x);
	if (igh_hum[i].seen < 20) return;
	cand = igh_hum[i].x >= LibVarValue("ig_rolehumanoff", "0.55") ? IGR_ATTACK :
		igh_hum[i].x <= LibVarValue("ig_rolehumandef", "0.3") ? IGR_DEFEND : IGR_MID;
	if (cand != igh_hum[i].cand) { igh_hum[i].cand = cand; igh_hum[i].since = now; }
	IG_RoleHumanTell(any, i, now);
	if (cand != igh_hum[i].role && (!igh_hum[i].role || now - igh_hum[i].since >= LibVarValue("ig_rolehumanhold", "8"))) {
		igh_hum[i].role = cand;
		IG_RoleHumanTell(any, i, now);
		if (LibVarValue("ig_rolehumanlog", "0") || LibVarValue("ig_rolelog", "0"))
			BotAI_Print(PRT_MESSAGE, "igrolehuman %d %.1f now %s (x %.2f: 0 our stand, 1 theirs)\n", i, now, IG_RoleName(cand), igh_hum[i].x);
	}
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
		int hum[4] = {0, 0, 0, 0}, sig = 0;

		for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {
			if (botstates[i] && botstates[i]->inuse && BotTeam(botstates[i]) == team) {
				any = botstates[i];
				if (IG_IsStandIn(i)) { igrole[i] = (int) LibVarValue("ig_rolestandinrole", "1"); continue; }	/* (pinned, counted as a human) */
				bots[nb++] = i;
			}
		}
		if (!any) continue;
		for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {	/* the team's size, humans included */
			BotEntityInfo(i, &ent);
			if (!ent.valid) continue;
			if (i != any->client && !BotSameTeam(any, i)) continue;
			n++;
			if (!botstates[i] || !botstates[i]->inuse || IG_IsStandIn(i)) {	/* a human: what is it playing? */
				r = IG_RolePicked(i);	/* chosen in the menu (the game's ig_botrolemenu) */
				if (LibVarValue("ig_rolehuman", "0")) {	/* or read from play */
					IG_RoleHumanTrack(any, i, FloatTime());
					if (!r) r = IG_RoleHuman(i);
				}
				if (r > IGR_NONE && r <= IGR_ATTACK) { hum[r]++; sig = sig * 4 + r; }
			}
		}
		want[IGR_DEFEND] = (int) (n * LibVarValue("ig_roledefend", "0.25") + 0.5);
		want[IGR_MID] = (int) (n * LibVarValue("ig_rolemid", "0.25") + 0.5);
		if (n >= 3 && want[IGR_MID] < 1) want[IGR_MID] = 1;
		/* the humans' roles are taken: the bots fill the rest (ig_rolehuman) */
		want[IGR_DEFEND] = want[IGR_DEFEND] > hum[IGR_DEFEND] ? want[IGR_DEFEND] - hum[IGR_DEFEND] : 0;
		want[IGR_MID] = want[IGR_MID] > hum[IGR_MID] ? want[IGR_MID] - hum[IGR_MID] : 0;
		if (sig != igrole_hsig[t]) { igrole_hsig[t] = sig; igrole_size[t] = -1; }	/* a human's role changed: recount */
		if (want[IGR_DEFEND] + want[IGR_MID] > nb) {	/* fewer bots than support roles: defense first */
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
		for (i = 0; i < nb; i++) {	/* fill: defense, the middle, then attack */
			if (igrole[bots[i]]) continue;
			for (r = IGR_DEFEND; r <= IGR_ATTACK; r++)
				if (have[r] < want[r]) { igrole[bots[i]] = r; have[r]++; break; }
			if (!igrole[bots[i]]) igrole[bots[i]] = IGR_ATTACK;
		}
		if (LibVarValue("ig_rolelog", "0"))
			BotAI_Print(PRT_MESSAGE, "igroles team %d size %d bots %d: defend %d mid %d attack %d (humans: defend %d mid %d attack %d)\n", team, n, nb,
				want[IGR_DEFEND], want[IGR_MID], want[IGR_ATTACK], hum[IGR_DEFEND], hum[IGR_MID], hum[IGR_ATTACK]);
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

/* The second defender (ig_basehelp; Billy, 2026-12-05: one defender alone while our base fills up): our flag on its
 * stand and ig_basehelpmin (2) or more different enemies seen in our base by the team within the last ig_basehelpmem
 * (3) s -- what its bots saw themselves (each bot's memory, ai_ig_mem.c), as a defender calling it out would -- one
 * bot comes home to defend: the midfielder nearest our flag, or with no midfielder the nearest attacker
 * (ig_basehelpattack, 1) not in their base. It stays ig_basehelphold (10) s after the last such sighting; our flag
 * taken, the usual jobs (cut off, return) follow. ig_basehelpteam 1/2: one team only. */
static int IG_InTheirBase(bot_state_t *bs, const vec3_t point)
{
	bot_goal_t *their = BotTeam(bs) == TEAM_RED ? &ctf_blueflag : &ctf_redflag;
	int area = BotPointAreaNum((float *) point), tt;

	if (area <= 0 || !their->areanum) return 0;
	tt = trap_AAS_AreaTravelTimeToGoalArea(area, (float *) point, their->areanum, TFL_DEFAULT);
	return tt > 0 && tt <= LibVarValue("ig_basetime", "4") * 100;
}

/* Task focus (ig_taskfocus; Billy, 2026-12-06: returners stopped to deathmatch instead of going after our flag): a bot
 * returning our flag whose enemy is not the one carrying it keeps to its task -- the retreat node, which shoots on the
 * way -- and never chases it. Quake III has the rule for bots getting the flag, not for returners: on q2ctf1 they spent
 * about 10% of their time in fights, 97% of them with someone else than the carrier. ig_taskfocusteam 1/2: one team. */
int IG_TaskFocus(bot_state_t *bs)
{
	aas_entityinfo_t ent;

	if (gametype != GT_CTF || !LibVarValue("ig_taskfocus", "0") || !IG_TeamOnly(bs, "ig_taskfocusteam")) return 0;
	if (bs->ltgtype != LTG_RETURNFLAG || BotCTFCarryingFlag(bs) || bs->enemy < 0) return 0;
	BotEntityInfo(bs->enemy, &ent);
	return ent.valid && !EntityCarriesFlag(&ent);
}

/* Carrier focus (ig_carrierfocus; Billy, 2026-12-06: a defender chasing the enemy carrier dropped it for others in our
 * base): our flag carried, a bot that is after its carrier -- its enemy is the carrier, or it saw the carrier within the
 * last ig_carrierfocustime (5) s -- takes up no other enemy (BotFindEnemy). The stock search let any enemy in sight
 * replace a carrier that had gone out of view for a moment. ig_carrierfocusteam 1/2: one team only. */
int IG_CarrierOnly(bot_state_t *bs)
{
	aas_entityinfo_t ent;
	float seen;

	if (gametype != GT_CTF || !LibVarValue("ig_carrierfocus", "0") || !IG_TeamOnly(bs, "ig_carrierfocusteam")) return 0;
	if (BotCTFCarryingFlag(bs) || !IG_OurFlagCarried(bs)) return 0;
	if (bs->enemy >= 0) {
		BotEntityInfo(bs->enemy, &ent);
		if (ent.valid && EntityCarriesFlag(&ent)) return 1;
	}
	seen = IG_MemLastSeen(bs, IGS_CARRIER);
	return seen >= 0 && FloatTime() - seen <= LibVarValue("ig_carrierfocustime", "5");
}

static float ighelp_until[2], ighelp_check[2];
static int ighelp_who[2] = {-1, -1};

static int IG_BaseHelpPressure(bot_state_t *bs)
{
	float now = FloatTime(), mem = LibVarValue("ig_basehelpmem", "3");
	unsigned char seen[MAX_CLIENTS];
	int i, k, n = 0;

	memset(seen, 0, sizeof(seen));
	for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {
		igmem_t *m;
		if (!botstates[i] || !botstates[i]->inuse || BotTeam(botstates[i]) != BotTeam(bs)) continue;
		m = IG_Mem(i);
		for (k = 0; k < m->enemies.num; k++) {
			igm_entry_t *e = &m->enemies.entry[k];
			if ((e->type != IGS_ENEMY && e->type != IGS_CARRIER) || now - e->when > mem || e->when > now) continue;
			if (e->what < 0 || e->what >= MAX_CLIENTS || seen[e->what]) continue;
			if (!IG_InOurBase(bs, e->where)) continue;
			seen[e->what] = 1;
			n++;
		}
	}
	return n;
}

/* is this bot the team's helper? (worked out once a team a think-second) */
static int IG_BaseHelp(bot_state_t *bs, int ourflag)
{
	int t = BotTeam(bs) == TEAM_RED ? 0 : 1, i, best = -1, pass;
	float now = FloatTime(), d, bestd = 0;
	bot_goal_t *own = t == 0 ? &ctf_redflag : &ctf_blueflag;

	if (!LibVarValue("ig_basehelp", "0") || !IG_TeamOnly(bs, "ig_basehelpteam") || ourflag) { ighelp_who[t] = -1; return 0; }
	if (now < ighelp_check[t] - 60) { ighelp_check[t] = ighelp_until[t] = 0; }	/* a new map's clock */
	if (now - ighelp_check[t] >= 0.5f) {
		int was = ighelp_who[t];
		ighelp_check[t] = now;
		if (IG_BaseHelpPressure(bs) >= LibVarValue("ig_basehelpmin", "2")) ighelp_until[t] = now + LibVarValue("ig_basehelphold", "10");
		ighelp_who[t] = -1;
		if (now < ighelp_until[t]) {
			/* keep the helper while it lives; else the nearest midfielder, then attacker */
			if (was >= 0 && botstates[was] && botstates[was]->inuse && !BotIsDead(botstates[was]) && BotTeam(botstates[was]) == BotTeam(bs) &&
				!BotCTFCarryingFlag(botstates[was]) && igrole[was] != IGR_DEFEND) ighelp_who[t] = was;
			for (pass = 0; ighelp_who[t] < 0 && pass < 2; pass++) {
				if (pass == 1 && !LibVarValue("ig_basehelpattack", "1")) break;
				for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {
					bot_state_t *m = botstates[i];
					if (!m || !m->inuse || BotIsDead(m) || BotTeam(m) != BotTeam(bs) || BotCTFCarryingFlag(m)) continue;
					if (igrole[i] != (pass == 0 ? IGR_MID : IGR_ATTACK)) continue;
					if (pass == 1 && IG_InTheirBase(m, m->origin)) continue;
					d = Distance(m->origin, own->origin);
					if (best < 0 || d < bestd) { best = i; bestd = d; }
				}
				ighelp_who[t] = best;
			}
			if (ighelp_who[t] != was && ighelp_who[t] >= 0 && LibVarValue("ig_basehelplog", "0"))
				BotAI_Print(PRT_MESSAGE, "igbasehelp %d %.1f team %d helper %d role %d pressure %d\n", bs->client, now, t, ighelp_who[t], igrole[ighelp_who[t]], IG_BaseHelpPressure(bs));
		}
	}
	return ighelp_who[t] == bs->client;
}

/* the job for this think; -1: leave the stock choice */
static int IG_ChooseJob(bot_state_t *bs, int carrier, int ourflag, int theirflag)
{
	int c = bs->client, i, near = -1, mids = 0;
	float d, best = 0;
	aas_entityinfo_t ent;

	if (igrole[c] == IGR_ATTACK) {
		if (IG_OurFlagCarried(bs) && (theirflag || (LibVarValue("ig_rolechase", "0") && IG_TeamOnly(bs, "ig_chaseteam")))) return IGJ_RETURN;
		if (IG_BaseHelp(bs, ourflag)) return IGJ_HELPDEF;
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
	if (IG_BaseHelp(bs, ourflag)) return IGJ_HELPDEF;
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
	if (LibVarValue("ig_prefiredrill", "0")) igrole[c] = BotTeam(bs) == TEAM_RED ? IGR_DEFEND : IGR_ATTACK;	/* the pre-fire drill */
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
	if (LibVarValue("ig_nodelog", "0") && !BotIsDead(bs)) {	/* diagnostic (2026-12-06): each second, task, AI node, enemy */
		static float nodelogged[MAX_CLIENTS];
		if (now - nodelogged[c] >= 1 || now < nodelogged[c]) {
			aas_entityinfo_t en;
			int carrier = 0;
			char errbuf[64];
			nodelogged[c] = now;
			if (bs->enemy >= 0) { BotEntityInfo(bs->enemy, &en); carrier = en.valid && EntityCarriesFlag(&en); }
			BotAI_Print(PRT_MESSAGE, "ignode %d %.1f role %d job %d ltg %d carry %d node %s enemy %d enemycarrier %d armed %d errand %d visible %d\n", c, now, igrole[c], igjob[c], bs->ltgtype,
				BotCTFCarryingFlag(bs), bs->ainode == AINode_Battle_Fight ? "fight" : bs->ainode == AINode_Battle_Chase ? "chase" : bs->ainode == AINode_Battle_Retreat ? "retreat" :
				bs->ainode == AINode_Battle_NBG ? "fight-item" : bs->ainode == AINode_Seek_NBG ? "nearby" : bs->ainode == AINode_Seek_LTG ? "seek" : "other",
				bs->enemy, carrier, IG_ArmArmed(bs), IG_ArmStatus(bs, errbuf, sizeof(errbuf)) ? 1 : 0, bs->enemy >= 0 && bs->enemyvisible_time > now - 0.5f);
		}
	}
	if (BotIsDead(bs) || BotCTFCarryingFlag(bs)) return;
	own = t == 0 ? &ctf_redflag : &ctf_blueflag;
	job = IG_JobsOn(bs) ? IG_ChooseJob(bs, BotTeamFlagCarrier(bs), ourflag, theirflag) : -1;
	if (job >= 0) igjob[c] = job;
	switch (job == IGJ_HELPDEF ? IGR_DEFEND : igrole[c]) {	/* the second defender: a defender's task */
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
			bs->altroutegoal.areanum = 0;
			BotGetAlternateRouteGoal(bs, BotOppositeTeam(bs));	/* as the stock get-flag order: a route (ig_altroutes 2) */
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

static int igcut_src[MAX_CLIENTS], igcut_cr[MAX_CLIENTS], igcut_who[MAX_CLIENTS];	/* (and the carrier's time to the spot, the carrier) */	/* for the log: what the cut-off went on -- 0 the flag's taking, 1 its own sighting, 2 a call */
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
	igcut_who[c] = seen ? seen->what : -1;
	if (seen && (parea = BotPointAreaNum(seen->where)) > 0) { VectorCopy(seen->where, p); age = now - seen->when; igcut_src[c] = seen->owner == c ? 1 : 2; }
	else if (igflag_taken[t] > 0 && now - igflag_taken[t] <= window) { VectorCopy(own->origin, p); parea = own->areanum; age = now - igflag_taken[t]; igcut_src[c] = 0; }
	else return 0;
	cf = trap_AAS_AreaTravelTimeToGoalArea(parea, p, their->areanum, TFL_DEFAULT);
	if (cf <= 0) return 0;
	/* along its route (ig_cutoffroute; Billy, 2026-12-07): the steps of the carrier's own route to their stand, not the
	 * middle's roaming spots (off its line, the cut-off ran 3% of a midfielder's time and made 1 of 135 carrier kills):
	 * the earliest step the bot gets to first */
	if (LibVarValue("ig_cutoffroute", "0")) {
		int area = parea, k, tt, rn, cx2, me2, found = 0;
		vec3_t at;
		aas_reachability_t r;

		VectorCopy(p, at);
		for (k = 0; k < 96 && area != their->areanum; k++) {
			if (!AAS_AreaRouteToGoalArea(area, at, their->areanum, TFL_DEFAULT, &tt, &rn) || !rn) break;
			AAS_ReachabilityFromNum(rn, &r);
			area = r.areanum;
			VectorCopy(r.end, at);
			cx2 = area == their->areanum ? 0 : trap_AAS_AreaTravelTimeToGoalArea(area, at, their->areanum, TFL_DEFAULT);
			if (cx2 < 0) break;
			me2 = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, area, bs->tfl);
			if (me2 <= 0 && bs->areanum != area) continue;
			if (me2 <= (cf - cx2) - age * 100 + LibVarValue("ig_cutoffslack", "50")) { found = 1; igcut_cr[c] = (int) ((cf - cx2) - age * 100); break; }	/* the first we beat it to */
		}
		if (!found) return 0;
		VectorCopy(at, out);
		*outarea = area;
		return 1;
	}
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

/* B6, the escort meets our carrier ahead of it (libvar ig_escortahead, off; Billy, 2026-12-07: helpers meet the carrier
 * on its way home). Measured first (q2ctf1, 12 matches): our carrier had a mate in sight within 800 units 31% of its
 * time, half of them defenders at home; escorting midfielders were 2% of those mates -- they trailed it, from behind.
 * Now the escort walks the carrier's own way home -- the way it chose (ig_altroutes), then our stand -- and goes to the
 * first step at least ig_escortlead (1) s ahead of the carrier that it reaches no later than the carrier (+
 * ig_escortslack, 50 hundredths); none (it is behind): it follows the carrier as before. Every 0.5 s. */
static struct { float until; int area; vec3_t p; } igescs[MAX_CLIENTS];

static int IG_EscortSpot(bot_state_t *bs, int carrier, vec3_t cp, int carea, vec3_t out, int *outarea)
{
	bot_goal_t *own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : &ctf_blueflag;
	bot_state_t *cb = carrier >= 0 && carrier < MAX_CLIENTS ? botstates[carrier] : NULL;
	int target, area = carea, k, tt, rn, ct, me, leg = 0;
	float lead = LibVarValue("ig_escortlead", "1") * 100, slack = LibVarValue("ig_escortslack", "50");
	vec3_t at;
	aas_reachability_t r;

	if (!own->areanum || bs->areanum <= 0) return 0;
	if (cb && cb->inuse && cb->altroutegoal.areanum > 0 && !cb->reachedaltroutegoal_time) target = cb->altroutegoal.areanum;
	else { target = own->areanum; leg = 1; }
	VectorCopy(cp, at);
	for (k = 0; k < 128; k++) {
		if (area == target) {
			if (leg) break;
			leg = 1;
			target = own->areanum;
			continue;
		}
		if (!AAS_AreaRouteToGoalArea(area, at, target, TFL_DEFAULT, &tt, &rn) || !rn) break;
		AAS_ReachabilityFromNum(rn, &r);
		area = r.areanum;
		VectorCopy(r.end, at);
		ct = trap_AAS_AreaTravelTimeToGoalArea(carea, cp, area, TFL_DEFAULT);
		if (ct < lead) continue;	/* (at least the lead ahead of it) */
		me = area == bs->areanum ? 0 : trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, area, bs->tfl);
		if (me <= 0 && area != bs->areanum) continue;
		if (me <= ct + slack) {
			VectorCopy(at, out);
			*outarea = area;
			return 1;
		}
	}
	return 0;
}

/* the escort's goal: the spot ahead (ig_escortahead, every 0.5 s), else the carrier */
static void IG_EscortPoint(bot_state_t *bs, int carrier, vec3_t cp, int carea, bot_goal_t *goal)
{
	int c = bs->client;
	float now = FloatTime();

	if (LibVarValue("ig_escortahead", "0")) {
		if (now < igescs[c].until - 60) igescs[c].until = 0;	/* (a new map's clock) */
		if (now > igescs[c].until) {
			igescs[c].until = now + 0.5f;
			if (!IG_EscortSpot(bs, carrier, cp, carea, igescs[c].p, &igescs[c].area)) igescs[c].area = 0;
		}
		if (igescs[c].area > 0) {
			IG_PointGoal(goal, igescs[c].p, igescs[c].area);
			return;
		}
	}
	IG_PointGoal(goal, cp, carea);
}

/* B6, escort first (libvar ig_escortfirst, off; Billy, 2026-12-07): on the escort job, an armed bot escorts before
 * any top-up or railgun trip -- the job's midfielders spent 22% of its time escorting, 54% on item errands. Unarmed, it
 * re-arms first as before. From BotLongTermGoal, ahead of the arm-up. */
int IG_EscortFirst(bot_state_t *bs)
{
	int c = bs->client;

	return c >= 0 && c < MAX_CLIENTS && LibVarValue("ig_escortfirst", "0") && igjob[c] == IGJ_ESCORT && IG_ArmArmed(bs);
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
		IG_EscortPoint(bs, carrier, ent.origin, area, goal);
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
	if (igjob[client] == IGJ_HELPDEF) return "help: our base";
	return igjobgoal[client] == IGJ_ESCORT ? "escort: our carrier" : igjobgoal[client] == IGJ_CUTOFF ? "cut off: their carrier" : NULL;
}

/* The interceptors (libvar ig_interceptors N, 0 = off; Billy, 2026-12-07: whoever is armed and best placed cuts the
 * carrier off, as human teams do, while one defender stays home). While an enemy carries our flag, every second each
 * team picks the N armed bots that get to a cut-off spot on the carrier's way home (IG_CutOffSpot, from what each knows
 * of the carrier: its own sightings and the call-outs) soonest -- any role but Defense and the second defender's job,
 * never our carrier. They head there before any errand; the rest keep to their tasks. ig_interceptlog 1: igintercept.
 * Someone still goes for their flag (Billy, 2026-12-07: else whoever grabs first captures): never the flag runner
 * (ig_runner), at least one attacker left on its task, and an attacker counts ig_interceptattack (1) s slower, so
 * midfielders go first (12 matches before: attackers picked 2474 times, midfielders 1021). */
static struct { float until; int n, who[MAX_CLIENTS]; } igint[2];
static int IG_InterceptChosen(bot_state_t *bs)
{
	int want = (int) LibVarValue("ig_interceptors", "0"), t = BotTeam(bs) == TEAM_RED ? 0 : 1, i, k, j, me[MAX_CLIENTS], area, n, attackers = 0, taken = 0;
	float now = FloatTime();
	vec3_t sp;

	if (now > igint[t].until || now < igint[t].until - 5) {
		igint[t].until = now + 1;
		igint[t].n = 0;
		if (IG_OurFlagCarried(bs)) {
			for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {
				bot_state_t *b = botstates[i];
				if (!b || !b->inuse || BotIsDead(b) || BotTeam(b) != BotTeam(bs) || BotCTFCarryingFlag(b) || b->areanum <= 0) continue;
				if (igrole[i] == IGR_ATTACK) attackers++;
				if (igrole[i] == IGR_DEFEND || igjob[i] == IGJ_HELPDEF || !IG_ArmArmed(b) || IG_Runner(b)) continue;
				if (!IG_CutOffSpot(b, sp, &area)) continue;
				k = area == b->areanum ? 1 : trap_AAS_AreaTravelTimeToGoalArea(b->areanum, b->origin, area, b->tfl);
				if (k <= 0) continue;
				if (igrole[i] == IGR_ATTACK) k += LibVarValue("ig_interceptattack", "1") * 100;
				for (j = igint[t].n; j > 0 && me[j - 1] > k; j--) { me[j] = me[j - 1]; igint[t].who[j] = igint[t].who[j - 1]; }
				me[j] = k; igint[t].who[j] = i; igint[t].n++;
				VectorCopy(sp, igcut[i].p); igcut[i].area = area; igcut[i].until = now + 1;
			}
			for (j = n = 0; j < igint[t].n && n < want; j++) {	/* in order, leaving one attacker on its task */
				if (igrole[igint[t].who[j]] == IGR_ATTACK) { if (taken + 1 >= attackers) continue; taken++; }
				igint[t].who[n] = igint[t].who[j]; me[n] = me[j]; n++;
			}
			igint[t].n = n;
			if (LibVarValue("ig_interceptlog", "0") >= 2)	/* one line per interceptor: igcut <bot> <t> carrier <c> src spot me cr at */
				for (j = 0; j < igint[t].n; j++) {
					int w = igint[t].who[j];
					BotAI_Print(PRT_MESSAGE, "igcut %d %.1f carrier %d src %d spot %.0f %.0f %.0f me %d cr %d at %.0f %.0f %.0f\n", w, now, igcut_who[w], igcut_src[w],
						igcut[w].p[0], igcut[w].p[1], igcut[w].p[2], me[j], igcut_cr[w], botstates[w]->origin[0], botstates[w]->origin[1], botstates[w]->origin[2]);
				}
			if (LibVarValue("ig_interceptlog", "0") && igint[t].n > 0) {
				char line[256] = "";
				for (j = 0; j < igint[t].n; j++) Q_strcat(line, sizeof(line), va(" %d(role %d, %d, src %d)", igint[t].who[j], igrole[igint[t].who[j]], me[j], igcut_src[igint[t].who[j]]));
				BotAI_Print(PRT_MESSAGE, "igintercept team %d %.1f:%s\n", t + 1, now, line);
			}
		}
	}
	for (j = 0; j < igint[t].n; j++) if (igint[t].who[j] == bs->client) return 1;
	return 0;
}

int IG_InterceptGoal(bot_state_t *bs, bot_goal_t *goal)
{
	int c = bs->client;

	if (c >= 0 && c < MAX_CLIENTS && gametype == GT_CTF && LibVarValue("ig_interceptors", "0") > 0) {
		if (BotCTFCarryingFlag(bs) || !IG_InterceptChosen(bs) || igcut[c].area <= 0) return 0;
		IG_PointGoal(goal, igcut[c].p, igcut[c].area);
		igjobgoal[c] = IGJ_CUTOFF;
		return 1;
	}
	return 0;
}

/* IG-74: the bot's role and what it does for the team, to the game's team panel (`ig_hudteam`, src/ig/ig_hud.c) --
 * `ig_myrole <role> <tag>` on a change and every 5 s. Tags: 0 none, 1 runner, 2 carrier, 3 escort, 4 cut off (a job's
 * or an interceptor's), 5 return, 6 wait, 7 help D. */
static struct { int role, tag; float told; } igrep[MAX_CLIENTS];
void IG_RoleReport(bot_state_t *bs)
{
	int c = bs->client, r, tag = 0;
	float now = FloatTime();

	if (!IG_RolesOn() || c < 0 || c >= MAX_CLIENTS) return;
	r = igrole[c];
	if (BotCTFCarryingFlag(bs)) tag = 2;
	else if (IG_Runner(bs)) tag = 1;	/* (whatever its role: a midfielder getting their flag may run) */
	else if (LibVarValue("ig_interceptors", "0") > 0 && IG_InterceptChosen(bs) && igcut[c].area > 0) tag = 4;
	else if (IG_EscortJoined(c)) tag = 3;	/* (a helper with our carrier, ig_escortjoin) */
	else switch (igjob[c]) {
		case IGJ_ESCORT: tag = 3; break;
		case IGJ_CUTOFF: tag = 4; break;
		case IGJ_RETURN: tag = 5; break;
		case IGJ_WAIT: tag = 6; break;
		case IGJ_HELPDEF: tag = 7; break;
	}
	if (r == igrep[c].role && tag == igrep[c].tag && now - igrep[c].told < 5 && now >= igrep[c].told) return;
	igrep[c].role = r; igrep[c].tag = tag; igrep[c].told = now;
	trap_EA_Command(c, va("ig_myrole %d %d", r, tag));
}

/* B6, a free bot joins our carrier (libvar ig_escortjoin, s, 0 = off; Billy, 2026-12-07: helpers meet the carrier on
 * its way home -- it is the cooperation he wants to see, whatever the numbers). Measured first: the escort job is
 * rare -- two thirds of our carrier's time is a standoff, when the midfielder returns our flag, and a team has about
 * one midfielder -- so the carrier ran home alone (0.19 escorts with it at a time). Once a second a team picks up to
 * ig_escortjoinmax (1) helpers for its carrier while it is out of our base: an armed bot -- not a defender, the runner,
 * an interceptor or the base helper, on no job or the wait job (returners keep returning) -- that reaches a spot ahead of the carrier
 * on its way home (IG_EscortSpot) within ig_escortjoinreach (5) s, the soonest. The helper keeps with the carrier for
 * ig_escortjoin s, or till the carrier is home or gone; then its own task again. Ahead of errands: it is armed.
 * ig_escortjoinlog 1: igjoin lines. */
static float igjoin_end[MAX_CLIENTS], igjoin_check[2];
static int igjoin_car[MAX_CLIENTS];

static int IG_Joined(int i, int carrier, float now, float len)
{
	return igjoin_end[i] > now && igjoin_end[i] - now <= len + 1 && igjoin_car[i] == carrier;
}

int IG_EscortJoined(int client)
{
	float len = LibVarValue("ig_escortjoin", "0");
	return len > 0 && client >= 0 && client < MAX_CLIENTS && igjoin_end[client] > FloatTime() && igjoin_end[client] - FloatTime() <= len + 1;
}

int IG_EscortJoinGoal(bot_state_t *bs, bot_goal_t *goal)
{
	int c = bs->client, t, carrier, carea, i, n, best = -1, bestme = 0;
	float now = FloatTime(), len = LibVarValue("ig_escortjoin", "0");
	aas_entityinfo_t ent;

	if (len <= 0 || gametype != GT_CTF || c < 0 || c >= MAX_CLIENTS || BotCTFCarryingFlag(bs) || BotIsDead(bs)) return 0;
	carrier = BotTeamFlagCarrier(bs);
	if (carrier < 0) { igjoin_end[c] = 0; return 0; }
	BotEntityInfo(carrier, &ent);
	carea = BotPointAreaNum(ent.origin);
	if (carea <= 0 && botstates[carrier] && botstates[carrier]->inuse) carea = botstates[carrier]->areanum;
	if (carea <= 0) return 0;
	if (IG_InOurBase(bs, ent.origin)) { igjoin_end[c] = 0; return 0; }	/* home: the defender takes over */
	t = BotTeam(bs) == TEAM_RED ? 0 : 1;
	if (now >= igjoin_check[t] || igjoin_check[t] - now > 2) {
		igjoin_check[t] = now + 1;
		for (i = n = 0; i < maxclients && i < MAX_CLIENTS; i++) {
			bot_state_t *b = botstates[i];
			if (b && b->inuse && !BotIsDead(b) && BotTeam(b) == BotTeam(bs) && IG_Joined(i, carrier, now, len)) n++;
		}
		for (i = 0; n < LibVarValue("ig_escortjoinmax", "1") && i < maxclients && i < MAX_CLIENTS; i++) {
			bot_state_t *b = botstates[i];
			vec3_t p;
			int a, me;

			if (!b || !b->inuse || BotIsDead(b) || BotTeam(b) != BotTeam(bs) || BotCTFCarryingFlag(b) || b->areanum <= 0) continue;
			if (IG_Joined(i, carrier, now, len) || !IG_ArmArmed(b) || igrole[i] == IGR_DEFEND || IG_Runner(b)) continue;
			if (igjob[i] != IGJ_NONE && igjob[i] != IGJ_WAIT) continue;	/* (returners too: returns 12.8 -> 10.1 / 10 min) */
			if (LibVarValue("ig_interceptors", "0") > 0 && IG_InterceptChosen(b)) continue;
			if (!IG_EscortSpot(b, carrier, ent.origin, carea, p, &a)) continue;
			me = a == b->areanum ? 1 : trap_AAS_AreaTravelTimeToGoalArea(b->areanum, b->origin, a, b->tfl);
			if (me <= 0 || me > LibVarValue("ig_escortjoinreach", "5") * 100) continue;
			if (best < 0 || me < bestme) { best = i; bestme = me; }
		}
		if (best >= 0) {
			igjoin_end[best] = now + len;
			igjoin_car[best] = carrier;
			if (LibVarValue("ig_escortjoinlog", "0"))
				BotAI_Print(PRT_MESSAGE, "igjoin %d %.1f carrier %d role %d job %d me %d\n", best, now, carrier, igrole[best], igjob[best], bestme);
		}
	}
	if (!IG_Joined(c, carrier, now, len)) return 0;
	if (!IG_ArmArmed(bs)) { igjoin_end[c] = 0; return 0; }
	IG_EscortPoint(bs, carrier, ent.origin, carea, goal);
	igjobgoal[c] = IGJ_ESCORT;
	return 1;
}
