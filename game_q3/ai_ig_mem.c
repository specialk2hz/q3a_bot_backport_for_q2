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
#include "ai_ig_mem.h"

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
