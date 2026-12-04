/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_mem.h -- a bot's memory (the 2026-12-01 design with Billy, CTF Bot Ideas doc: tasks, errands
 * and memory). One per bot, a framework because more entry types follow:
 *   self    -- needs (each with an urgency), the errand queue (what the bot goes for instead of its task, in
 *              order; resumed after a fight), the per-life choices and timers;
 *   items   -- what the bot learned about items (later: an item seen empty);
 *   enemies -- what it learned about enemies (later: last seen, damage dealt, the carrier).
 * Every entry of the item and enemy sections is the standard entry: what, where, when learned, owner, and
 * when it lapses. Own sightings only: owner is the bot itself until team sharing is switched on.
 * Everything in it can be shown (the chase line) and logged (libvar ig_memlog). */

#ifndef AI_IG_MEM_H
#define AI_IG_MEM_H

/* needs: urgency 0 (none) .. 1 */
enum { IGN_WEAPON, IGN_FIT, IGN_NUM };

/* entry types of the enemies section: a player seen (what: its client number; value: the way it faced, yaw) */
enum { IGS_NONE, IGS_ENEMY, IGS_MATE, IGS_CARRIER };	/* IGS_CARRIER: an enemy seen carrying our flag (B5) */

/* errand kinds: the arm-up proper, a top-up detour, the railgun trip */
enum { IGE_NONE, IGE_REARM, IGE_TOPUP, IGE_RAIL };

#define IGM_ERRANDS		4
#define IGM_ENTRIES		32

typedef struct igm_errand_s {
	int			kind;		/* IGE_* */
	bot_goal_t	goal;		/* the item gone for (number 0: none chosen yet) */
	float		since;		/* when the errand began */
	float		deadline;	/* the item given up after this */
	int			fresh;		/* an arm-up just begun: choose its item */
	int			got;		/* a top-up's item reached */
} igm_errand_t;

typedef struct igm_entry_s {
	int			what;		/* an item's goal number, a client, ... (per section) */
	int			type;		/* the entry's type within its section */
	vec3_t		where;
	float		when;		/* learned */
	float		until;		/* lapses (0: until cleared) */
	int			owner;		/* the bot that learned it */
	float		value;
} igm_entry_t;

typedef struct igm_section_s {
	igm_entry_t	entry[IGM_ENTRIES];
	int			num;
} igm_section_t;

typedef struct igmem_s {
	/* self */
	float			need[IGN_NUM];
	igm_errand_t	errand[IGM_ERRANDS];	/* errand[0]: the one under way */
	int				nerrands;
	int				lifeset, railwant;		/* this life's choices, made at its start */
	float			cool;					/* no arm-up before this (a spell that ran out) */
	float			nextlook;				/* the next look for a top-up */
	/* items, enemies */
	igm_section_t	items, enemies;
} igmem_t;

igmem_t *IG_Mem(int client);
void IG_MemNewLife(int client);
igm_errand_t *IG_MemErrand(int client);		/* the errand under way, or NULL */
igm_entry_t *IG_MemNote(igm_section_t *sec, int owner, int what, int type, const vec3_t where, float until, float value);
igm_entry_t *IG_MemFind(igm_section_t *sec, int what, int type);
void IG_MemExpire(igm_section_t *sec);
void IG_MemLog(int client);
const char *IG_MemErrandName(int kind);
/* sightings (B3: enemy memory; libvar ig_memsee, with ig_botarm): ai_ig_mem.c */
struct bot_state_s;
void IG_MemSee(struct bot_state_s *bs);
void IG_ChaseLog(struct bot_state_s *bs);	/* diagnostic, ig_chaselog */
int IG_InOurBase(struct bot_state_s *bs, const vec3_t point);
int IG_MemSeenCount(struct bot_state_s *bs, int type, float maxage, int inourbase);
float IG_MemLastSeen(struct bot_state_s *bs, int type);

#endif
