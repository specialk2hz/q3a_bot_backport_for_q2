/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_mem.c -- a bot's memory: the framework (ai_ig_mem.h). Holds the needs and the errand queue the
 * arm-up runs on (ai_ig_arm.c); the item and enemy sections wait for their first entries (items seen empty,
 * enemies last seen). Moving the arm-up's state here changed nothing it does: 12 seeded q2ctf1 matches came
 * out the same, frame for frame (2026-12-01). */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_dmnet.h"
#include "ai_ig_mem.h"
#include "ai_ig.h"

float LibVarValue(const char *var_name, const char *value);

static igmem_t igmem[MAX_CLIENTS];

igmem_t *IG_Mem(int client)
{
	return &igmem[client >= 0 && client < MAX_CLIENTS ? client : 0];
}

/* a death: this life's errands, choices and timers go; what was learned of items and enemies stays (it lapses
 * on its own clock) */
void IG_MemNewLife(int client)
{
	igmem_t *m;

	if (client < 0 || client >= MAX_CLIENTS) return;
	m = &igmem[client];
	m->lifeset = 0;
	m->nerrands = 0;
	m->errand[0].kind = IGE_NONE;
	m->errand[0].goal.number = 0;
	m->cool = m->nextlook = 0;
}

igm_errand_t *IG_MemErrand(int client)
{
	igmem_t *m = IG_Mem(client);

	return m->nerrands > 0 ? &m->errand[0] : NULL;
}

const char *IG_MemErrandName(int kind)
{
	switch (kind) {
	case IGE_REARM: return "re-arm";
	case IGE_TOPUP: return "top-up";
	case IGE_RAIL: return "railgun trip";
	}
	return "";
}

/* the standard entry: noted (or refreshed, when the same what and type is there), the oldest replaced when full */
igm_entry_t *IG_MemNote(igm_section_t *sec, int owner, int what, int type, const vec3_t where, float until, float value)
{
	igm_entry_t *e = IG_MemFind(sec, what, type);
	int i;

	if (!e) {
		if (sec->num < IGM_ENTRIES) e = &sec->entry[sec->num++];
		else
			for (e = &sec->entry[0], i = 1; i < sec->num; i++)
				if (sec->entry[i].when < e->when) e = &sec->entry[i];
	}
	e->what = what;
	e->type = type;
	VectorCopy(where, e->where);
	e->when = FloatTime();
	e->until = until;
	e->owner = owner;
	e->value = value;
	return e;
}

igm_entry_t *IG_MemFind(igm_section_t *sec, int what, int type)
{
	int i;

	for (i = 0; i < sec->num; i++)
		if (sec->entry[i].what == what && sec->entry[i].type == type) return &sec->entry[i];
	return NULL;
}

void IG_MemExpire(igm_section_t *sec)
{
	int i;
	float now = FloatTime();

	for (i = 0; i < sec->num; )
		if (sec->entry[i].until > 0 && sec->entry[i].until < now) sec->entry[i] = sec->entry[--sec->num];
		else i++;
}

/* libvar ig_memlog 1: the self section, when it changes -- `igmem <client> need weapon 1 fit 0 errands 1:
 * top-up <item>` */
void IG_MemLog(int client)
{
	static char last[MAX_CLIENTS][160];
	char line[160], name[48];
	igmem_t *m = IG_Mem(client);
	int i;

	if (client < 0 || client >= MAX_CLIENTS || !LibVarValue("ig_memlog", "0")) return;
	Com_sprintf(line, sizeof(line), "need weapon %g fit %g errands %d", m->need[IGN_WEAPON], m->need[IGN_FIT], m->nerrands);
	for (i = 0; i < m->nerrands; i++) {
		name[0] = 0;
		if (m->errand[i].goal.number) trap_BotGoalName(m->errand[i].goal.number, name, sizeof(name));
		Q_strcat(line, sizeof(line), va(": %s %s", IG_MemErrandName(m->errand[i].kind), name[0] ? name : "?"));
	}
	if (!strcmp(line, last[client])) return;
	Q_strncpyz(last[client], line, sizeof(last[client]));
	BotAI_Print(PRT_MESSAGE, "igmem %d %.1f %s\n", client, FloatTime(), line);
}

/* Sightings -- the enemy memory of B3 (libvar ig_memsee, pushed with ig_botarm; the 2026-12-01 design: "enemy last
 * seen: place, time, heading; 10 s"). Every think the bot notes each player it can see -- in its view
 * (ig_memseefov, 140 degrees) and not behind a wall -- in its enemies section: an enemy or a mate, where, when, the
 * way it faced. Kept ig_memseenlife (10) s. Own sightings only: what the bot itself saw, as a player would. It
 * changes nothing on its own; the carrier's stances read it (safe, overrun). libvar ig_seelog 1: a line a bot
 * every 2 s -- `igsee <client> <t> enemies <n> (<in our base>) mates <n> (<in our base>) last enemy <s ago>`. */
void IG_ArmErrThink(bot_state_t *bs);
/* Diagnostic (libvar ig_chaselog, off): once a second, a bot that sees the enemy carrying our flag within 2000 units
 * logs `igchase <client> <seconds> <node> <its speed> <the carrier's speed> <distance> <closing u/s>` -- are
 * chasers slower than the carrier they chase, and in which AI node */
qboolean EntityCarriesFlag(aas_entityinfo_t *entinfo);
int IG_FCChaseMoving(bot_state_t *bs);
static float igch_next[MAX_CLIENTS], igch_dist[MAX_CLIENTS];
void IG_ChaseLog(bot_state_t *bs)
{
	int c = bs->client, i;
	aas_entityinfo_t e;
	float now = FloatTime(), d, sp, csp;
	const char *node;

	if (c < 0 || c >= MAX_CLIENTS || !LibVarValue("ig_chaselog", "0") || gametype != GT_CTF) return;
	if (now < igch_next[c] && igch_next[c] - now < 5) return;
	igch_next[c] = now + 1;
	for (i = 0; i < MAX_CLIENTS; i++) {
		if (i == c || BotSameTeam(bs, i)) continue;
		BotEntityInfo(i, &e);
		if (!e.valid || !EntityCarriesFlag(&e)) continue;
		d = Distance(bs->origin, e.origin);
		if (d > 2000 || !BotEntityVisible(bs->entitynum, bs->eye, bs->viewangles, 360, i)) { igch_dist[c] = 0; return; }
		sp = sqrt(bs->cur_ps.velocity[0] * bs->cur_ps.velocity[0] + bs->cur_ps.velocity[1] * bs->cur_ps.velocity[1]);
		csp = sqrt((e.origin[0] - e.lastvisorigin[0]) * (e.origin[0] - e.lastvisorigin[0]) + (e.origin[1] - e.lastvisorigin[1]) * (e.origin[1] - e.lastvisorigin[1]));
		csp = e.update_time > 0 ? csp / e.update_time : 0;
		node = bs->ainode == AINode_Battle_Fight ? "fight" : bs->ainode == AINode_Battle_Chase ? "chase" : bs->ainode == AINode_Battle_Retreat ? "retreat" :
			bs->ainode == AINode_Seek_LTG ? "seek" : bs->ainode == AINode_Battle_NBG || bs->ainode == AINode_Seek_NBG ? "item" : "other";
		BotAI_Print(PRT_MESSAGE, "igchase %d %.1f %s %.0f %.0f %.0f %.0f %s %d\n", c, now, node, sp, csp, d, igch_dist[c] > 0 ? igch_dist[c] - d : 0,
			bs->enemy == i ? "on-it" : bs->enemy >= 0 ? "other" : "none", IG_FCChaseMoving(bs));
		igch_dist[c] = d;
		return;
	}
	igch_dist[c] = 0;
}

extern bot_state_t *botstates[MAX_CLIENTS];

void IG_MemSee(bot_state_t *bs)
{
	static float logged[MAX_CLIENTS];
	igmem_t *m;
	aas_entityinfo_t ent;
	int i, c = bs->client;
	float now = FloatTime(), life, fov, last;

	if (c < 0 || c >= MAX_CLIENTS) return;
	IG_ArmErrThink(bs);	/* (diagnostic, ig_armerrlog: ai_ig_arm.c) */
	IG_ChaseLog(bs);	/* (diagnostic, ig_chaselog: below) */
	IG_RouteThink(bs);	/* (ig_routelog: ai_ig_route.c) */
	IG_StillWatch(bs);	/* (diagnostic, ig_stilllog: ai_ig_still.c) */
	IG_CallThink(bs);	/* a queued carrier call goes out (ig_calls: ai_ig_callout.c) */
	if (!LibVarValue("ig_memsee", "0")) return;
	m = IG_Mem(c);
	for (i = 0; i < m->enemies.num; i++)	/* a new map's clock: what was seen before it is gone */
		if (m->enemies.entry[i].when > now) { m->enemies.num = 0; break; }
	IG_MemExpire(&m->enemies);
	if (BotIsDead(bs)) return;
	life = LibVarValue("ig_memseenlife", "10");
	fov = LibVarValue("ig_memseefov", "140");
	for (i = 0; i < maxclients && i < MAX_CLIENTS; i++) {	/* the players' slots only */
		if (i == c) continue;
		BotEntityInfo(i, &ent);
		if (!ent.valid || EntityIsDead(&ent)) continue;
		if (BotEntityVisible(bs->entitynum, bs->eye, bs->viewangles, fov, i) <= 0) continue;
		IG_MemNote(&m->enemies, c, i, BotSameTeam(bs, i) ? IGS_MATE : IGS_ENEMY, ent.origin, now + life, ent.angles[YAW]);
		if (!BotSameTeam(bs, i) && (ent.powerups & (BotTeam(bs) == TEAM_RED ? (1 << PW_REDFLAG) : (1 << PW_BLUEFLAG))))
		{
			IG_MemNote(&m->enemies, c, i, IGS_CARRIER, ent.origin, now + life, ent.angles[YAW]);	/* carrier last seen (B5) */
			IG_CallSee(bs, i, ent.origin);	/* the bind-style call (ig_calls): ai_ig_callout.c */
		}
	}
	if (LibVarValue("ig_seelog", "0") && (now - logged[c] >= 2 || now < logged[c])) {
		logged[c] = now;
		last = IG_MemLastSeen(bs, IGS_ENEMY);
		BotAI_Print(PRT_MESSAGE, "igsee %d %.1f enemies %d (%d) mates %d (%d) last enemy %.1f\n", c, now,
			IG_MemSeenCount(bs, IGS_ENEMY, life, 0), IG_MemSeenCount(bs, IGS_ENEMY, life, 1),
			IG_MemSeenCount(bs, IGS_MATE, life, 0), IG_MemSeenCount(bs, IGS_MATE, life, 1), last >= 0 ? now - last : -1);
	}
}

/* our base: within ig_basetime (4) s of route from our flag stand (the design: no hand-marking per map) */
int IG_InOurBase(bot_state_t *bs, const vec3_t point)
{
	bot_goal_t *own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : BotTeam(bs) == TEAM_BLUE ? &ctf_blueflag : NULL;
	int area, tt;

	if (gametype != GT_CTF || !own || !own->areanum) return 0;
	area = BotPointAreaNum((float *) point);
	if (area <= 0) return 0;
	tt = trap_AAS_AreaTravelTimeToGoalArea(area, (float *) point, own->areanum, TFL_DEFAULT);
	return tt > 0 && tt <= LibVarValue("ig_basetime", "4") * 100;
}

/* how many players of a type the bot saw within maxage s (in our base only, if asked) */
int IG_MemSeenCount(bot_state_t *bs, int type, float maxage, int inourbase)
{
	igmem_t *m = IG_Mem(bs->client);
	float now = FloatTime();
	int i, n = 0;

	for (i = 0; i < m->enemies.num; i++) {
		igm_entry_t *e = &m->enemies.entry[i];
		if (e->type != type || now - e->when > maxage) continue;
		if (inourbase && !IG_InOurBase(bs, e->where)) continue;
		n++;
	}
	return n;
}

/* when the bot last saw a player of the type (-1: not in memory) */
float IG_MemLastSeen(bot_state_t *bs, int type)
{
	igmem_t *m = IG_Mem(bs->client);
	float last = -1;
	int i;

	for (i = 0; i < m->enemies.num; i++)
		if (m->enemies.entry[i].type == type && m->enemies.entry[i].when > last) last = m->enemies.entry[i].when;
	return last;
}
