/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_callout.c -- carrier call-outs like the old team binds (libvar ig_calls, off; Billy, 2026-12-07: in
 * the 56k days call-outs were binds, and he likes them made automatically, no hand-marked maps).
 *
 * The words are Threewave CTF's own `%l` (CTFSay_Team_Location, src/ctf/g_ctf.c), said of the carrier's spot instead of
 * the speaker's: the landmark item nearest it within 1024 units -- one it can see before one it cannot, the more
 * important first (the flags, then the quad, the BFG, the weapons, power armour, armour) -- "above" or "below" it when
 * the spot is more over or under than beside it, else "near", "the red"/"the blue" when the map has more than one, and
 * "in the water" first: `FC near the red Railgun`, `FC above the Quad Damage`. Zones and heights were tried first --
 * `FC mid low left`, from thirds of the map's heights -- and read wrong to Billy (q2ctf1's middle floor came out "low",
 * the bases standing higher).
 * A call: a bot that sees the enemy carrier says it ig_calldelay (0.7) s later, at most one call every ig_calls s per
 * team. Its mates take it as a sighting at the landmark (unless they saw the carrier themselves since), which the
 * cut-off (interceptors) and the returners' hunt use. Human teammates read the same chat line. ig_calllog 1: igcall
 * (the call, its spot, how far that is from where the carrier was seen).
 * Not Threewave's: the flags are no landmarks, and no call while the carrier is within ig_callstand (512) units of our
 * stand (Billy, 2026-12-07: the first call was always "FC near the Red Flag" -- pointless, the grab is announced; and
 * near their flag the base's items say as much). Nor Threewave's pick: the landmark nearest by route within
 * ig_callnear (3) s wins, one in sight before one out of it, importance only between two within ig_calltie (0.5) s
 * (Billy, 2026-12-07: a carrier on q2ctf1's centre floor was called "near the BFG10K", which lies in the pool below --
 * seen through the water, 500 units off, the BFG outranking every other weapon). */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_ig.h"
#include "ai_ig_mem.h"
#include "../botlib/be_ig_hook.h"

extern bot_state_t *botstates[MAX_CLIENTS];

static const struct { const char *cls, *name; int prio; } igc_names[] = {	/* Threewave's loc_names, baseq2's items */
	{ "item_quad", "Quad Damage", 2 }, { "item_invulnerability", "Invulnerability", 2 },
	{ "weapon_bfg", "BFG10K", 3 },
	{ "weapon_railgun", "Railgun", 4 }, { "weapon_rocketlauncher", "Rocket Launcher", 4 },
	{ "weapon_hyperblaster", "HyperBlaster", 4 }, { "weapon_chaingun", "Chaingun", 4 },
	{ "weapon_grenadelauncher", "Grenade Launcher", 4 }, { "weapon_machinegun", "Machinegun", 4 },
	{ "weapon_supershotgun", "Super Shotgun", 4 }, { "weapon_shotgun", "Shotgun", 4 },
	{ "item_power_screen", "Power Screen", 5 }, { "item_power_shield", "Power Shield", 5 },
	/* armour by its colour (Billy, 2026-12-07), a team's after it: "the Yellow Armor in the red base", not "the red Red Armor" */
	{ "item_armor_body", "Red Armor", 6 }, { "item_armor_combat", "Yellow Armor", 6 }, { "item_armor_jacket", "Green Armor", 6 },
	{ NULL, NULL, 0 }
};

#define IGC_MAX	128
static struct { int builtfor, n; struct { int kind, team, area; vec3_t o; } m[IGC_MAX]; } igc;	/* team: 0 one of its kind, 1 red, 2 blue */
static struct { int pending, caller, carrier; float due; vec3_t where; float last; } igcq[2];

static void IGC_Build(void)
{
	int ent, k, i, j;
	char cls[128];
	vec3_t o;

	igc.n = 0;
	for (ent = trap_AAS_NextBSPEntity(0); ent && igc.n < IGC_MAX; ent = trap_AAS_NextBSPEntity(ent)) {
		if (!trap_AAS_ValueForBSPEpairKey(ent, "classname", cls, sizeof(cls)) || !trap_AAS_VectorForBSPEpairKey(ent, "origin", o)) continue;
		for (k = 0; igc_names[k].cls && strcmp(igc_names[k].cls, cls); k++) ;
		if (!igc_names[k].cls) continue;
		igc.m[igc.n].kind = k;
		igc.m[igc.n].team = 0;
		VectorCopy(o, igc.m[igc.n].o);
		igc.m[igc.n].area = BotPointAreaNum(o);
		igc.n++;
	}
	for (i = 0; i < igc.n; i++)	/* more than one of a kind: the team whose flag it is nearer */
		for (j = 0; j < igc.n; j++)
			if (j != i && igc.m[j].kind == igc.m[i].kind && ctf_redflag.areanum && ctf_blueflag.areanum) {
				float dr = Distance(igc.m[i].o, ctf_redflag.origin), db = Distance(igc.m[i].o, ctf_blueflag.origin);
				igc.m[i].team = dr < db ? 1 : dr > db ? 2 : 0;
				break;
			}
	igc.builtfor = ctf_redflag.areanum * 65536 + IG_AASNumAreas();
}

static int IGC_Ready(void)
{
	if (igc.builtfor != ctf_redflag.areanum * 65536 + IG_AASNumAreas()) IGC_Build();
	return igc.n > 0;
}

static int IGC_Sees(const vec3_t from, const vec3_t to)
{
	bsp_trace_t tr;
	vec3_t a, b;

	VectorCopy(from, a); a[2] += 16;
	VectorCopy(to, b); b[2] += 8;
	BotAI_Trace(&tr, a, NULL, NULL, b, ENTITYNUM_NONE, CONTENTS_SOLID);
	return tr.fraction >= 1;
}

/* the location, for a spot: the phrase and the landmark (-1 none) */
static int IGC_Phrase(const vec3_t p, char *out, int size)
{
	int i, hot = -1, hotsee = 0, see, pa = BotPointAreaNum((float *) p), tt, hottt = 0;
	float near = LibVarValue("ig_callnear", "3") * 100, tie = LibVarValue("ig_calltie", "0.5") * 100;
	vec3_t v;

	if (pa <= 0) return -1;
	for (i = 0; i < igc.n; i++) {
		if (igc.m[i].area <= 0) continue;
		tt = igc.m[i].area == pa ? 1 : trap_AAS_AreaTravelTimeToGoalArea(pa, (float *) p, igc.m[i].area, TFL_DEFAULT);
		if (tt <= 0 || tt > near) continue;
		see = IGC_Sees(p, igc.m[i].o);
		if (hot >= 0) {
			if (hotsee && !see) continue;
			if (see == hotsee) {
				if (tt > hottt + tie) continue;
				if (tt >= hottt - tie && igc_names[igc.m[i].kind].prio >= igc_names[igc.m[hot].kind].prio && tt >= hottt) continue;
			}
		}
		hot = i; hottt = tt; hotsee = see;
	}
	if (hot < 0) return -1;
	VectorSubtract(p, igc.m[hot].o, v);
	{
		int armour = !strncmp(igc_names[igc.m[hot].kind].cls, "item_armor_", 11);
		const char *team = igc.m[hot].team == 1 ? "red" : igc.m[hot].team == 2 ? "blue" : NULL;
		Com_sprintf(out, size, "FC %s%s the %s%s%s%s%s", (trap_AAS_PointContents((float *) p) & CONTENTS_WATER) ? "in the water " : "",
			fabs(v[2]) > fabs(v[0]) && fabs(v[2]) > fabs(v[1]) ? (v[2] > 0 ? "above" : "below") : "near",
			team && !armour ? team : "", team && !armour ? " " : "", igc_names[igc.m[hot].kind].name,
			team && armour ? " in the " : "", team && armour ? va("%s base", team) : "");
	}
	return hot;
}

/* IG_MemSee: this bot sees the enemy carrier at where -- queue a call for its team */
void IG_CallSee(bot_state_t *bs, int carrier, const vec3_t where)
{
	int t = BotTeam(bs) == TEAM_RED ? 0 : 1;
	float now = FloatTime(), every = LibVarValue("ig_calls", "0");

	if (every <= 0 || gametype != GT_CTF) return;
	if (Distance(where, (t == 0 ? ctf_redflag : ctf_blueflag).origin) < LibVarValue("ig_callstand", "512")) return;	/* just grabbed: announced */
	if (now < igcq[t].last) igcq[t].last = igcq[t].pending = 0;	/* a new map's clock */
	if (igcq[t].pending || now - igcq[t].last < every) return;
	igcq[t].pending = 1;
	igcq[t].caller = bs->client;
	igcq[t].carrier = carrier;
	igcq[t].due = now + LibVarValue("ig_calldelay", "0.7");
	VectorCopy(where, igcq[t].where);
}

/* IG_MemSee, every think: the caller's queued call goes out when due */
void IG_CallThink(bot_state_t *bs)
{
	int t = BotTeam(bs) == TEAM_RED ? 0 : 1, s, j;
	float now = FloatTime();
	char say[96];
	vec3_t spot;
	aas_entityinfo_t ent;

	if (!igcq[t].pending || igcq[t].caller != bs->client || now < igcq[t].due) return;
	igcq[t].pending = 0;
	if (BotIsDead(bs) || !IGC_Ready()) return;
	s = IGC_Phrase(igcq[t].where, say, sizeof(say));
	if (s < 0) return;
	igcq[t].last = now;
	trap_EA_SayTeam(bs->client, say);
	VectorCopy(igc.m[s].o, spot);
	if (LibVarValue("ig_calllog", "0")) {
		BotEntityInfo(igcq[t].carrier, &ent);
		BotAI_Print(PRT_MESSAGE, "igcall %d %.1f team %d \"%s\" seen %.0f %.0f %.0f spot %.0f %.0f %.0f off %.0f (carrier now %.0f)\n", bs->client, now, t + 1, say,
			igcq[t].where[0], igcq[t].where[1], igcq[t].where[2], spot[0], spot[1], spot[2], Distance(spot, igcq[t].where),
			ent.valid ? Distance(spot, ent.origin) : -1);
	}
	if (BotPointAreaNum(spot) <= 0) return;
	for (j = 0; j < maxclients && j < MAX_CLIENTS; j++) {
		igm_entry_t *e;
		if (j == bs->client || !botstates[j] || !botstates[j]->inuse || BotIsDead(botstates[j]) || BotTeam(botstates[j]) != BotTeam(bs)) continue;
		e = IG_MemFind(&IG_Mem(j)->enemies, igcq[t].carrier, IGS_CARRIER);
		if (e && e->when > igcq[t].due - LibVarValue("ig_calldelay", "0.7")) continue;	/* saw it itself since */
		IG_MemNote(&IG_Mem(j)->enemies, bs->client, igcq[t].carrier, IGS_CARRIER, spot, now + LibVarValue("ig_memseenlife", "10"), 0);
	}
}

/* how far along the line from the bot's stand to theirs a point lies: 0 at ours, 1 at theirs (the defender's leash to
 * mid uses it, ai_ig_fclock.c) */
float IG_CallAlong(bot_state_t *bs, const vec3_t p)
{
	bot_goal_t *own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : &ctf_blueflag, *their = BotTeam(bs) == TEAM_RED ? &ctf_blueflag : &ctf_redflag;
	vec3_t axis, d;
	float len;

	VectorSubtract(their->origin, own->origin, axis); axis[2] = 0;
	len = VectorNormalize(axis);
	if (len <= 0) return 0.5f;
	VectorSubtract(p, own->origin, d); d[2] = 0;
	return DotProduct(d, axis) / len;
}
