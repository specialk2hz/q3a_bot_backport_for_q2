/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_arm.c -- B2 of the CTF behaviour plan (Billy, 2026-11-29): arm up, and fight only
 * when armed. Libvar ig_arm (game cvar ig_botarm), off = the stock Q3 brain.
 *
 * - Armed: a power weapon with ammo to fight (Billy, 2026-11-30) -- the rocket launcher (5 rockets),
 *   railgun (5 slugs), chaingun (50 bullets), hyperblaster (50 cells); the BFG (Billy, 2026-12-01: not a
 *   power weapon; it kept q2ctf1's bots in the water), super shotgun, shotgun, machinegun, grenade launcher
 *   and blaster are lower tier. Weapons stay in
 *   CTF, so every spawn can take its base's rocket launcher. Fit: health + armour of ig_armfit (80).
 * - Arming up: a bot that is not armed, or not fit, drops its long-term goal (a team task included:
 *   attacking, escorting, returning) for the nearest strong weapon, its ammo, armour or health, then
 *   picks the task up again (Billy: re-arm every time; a bot is nearly useless without proper guns,
 *   armour or health). Not a carrier (its own step, B3), not a defender at its stand. A spell of arming
 *   lasts at most ig_armmax (30) s, then ig_armcool (15) s off, so a map with no guns up does not
 *   hold a bot back for good.
 * - Unarmed bots run (Billy: almost always): they retreat from every fight and never chase -- but with
 *   the super shotgun they fight back against an enemy within ig_armssgfight (250) units.
 * - No blaster spam: with the blaster the bot holds its fire unless the enemy is within ig_armclose
 *   (160) units (the shotgun and machinegun fire as before).
 * - The super shotgun closes in (Billy: it is strong up close): its fighting distance is
 *   ig_armssgdist (70) units, the stock bots' 140 for every weapon.
 * - Top-ups (ig_armtopup; Billy: more railgun, and the power shield and yellow armour when not on full
 *   armour): an armed, fit bot takes what it still lacks -- a railgun within ig_armraildist (1200)
 *   units in a straight line; else, within ig_armtopdist (600), the power shield, body armour under
 *   150, combat under 100, jacket under 50, a megahealth under 100 health; both within ig_armtoptt
 *   (45) s of route -- then goes back to its task. q2ctf1's railguns lie down a lift off each flag room, its rocket launchers by the
 *   flags, so arming up ended at the rocket launcher and the railgun was taken 0.17 times in 10 minutes.
 *   The route time is loose on purpose: the navigation prices a lift at 50 + height x 100 / speed,
 *   baked into the map's file -- 39 s from the blue flag to its railgun, which a bot runs in 8 s.
 *   Looked for every ig_armtopwait (4) s; one item a detour, at most 15 s.
 */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_dmnet.h"
#include "ai_ig.h"
#include "chars.h"
#include "inv.h"
#include "ai_ig_mem.h"

#define IGW_BLASTER     1
#define IGW_SHOTGUN     2
#define IGW_SSG         3
#define IGW_MACHINEGUN  4

float IG_BotWeaponWeight(int weaponstate, int *inventory, int weapon);
int IG_BotChooseArmItem(int goalstate, vec3_t origin, int travelflags, float (*want)(const char *classname, const vec3_t origin, void *ctx), void *ctx, int maxtt, float maxdist);
int IG_BotChooseArmItemDetour(int goalstate, vec3_t origin, int travelflags, float (*want)(const char *classname, const vec3_t origin, void *ctx), void *ctx,
							  int goalarea, const float *goalorigin, int maxdetour);
float LibVarValue(const char *var_name, const char *value);
int BotReachedGoal(bot_state_t *bs, bot_goal_t *goal);
int BotGetItemLongTermGoal(bot_state_t *bs, int tfl, bot_goal_t *goal);

/* The arm-up's state lives in the bot's memory (ai_ig_mem.c, 2026-12-01): its needs, its errand queue (the
 * errand under way at its head: an arm-up, a top-up detour or the railgun trip, with the item gone for -- put
 * back after a nearby item's detour), this life's choices (the railgun roll) and its timers. */
#define MEM(c)		IG_Mem(c)
#define ERR(c)		(IG_Mem(c)->errand[0])	/* the errand under way, or the last one */
#define ONERRAND(c)	(IG_Mem(c)->nerrands > 0)
static void IG_ArmErrLog(bot_state_t *bs, const char *kind, const char *why, float since);
void IG_ArmSpellLog(bot_state_t *bs, const char *why);
static float igel_itemstart[MAX_CLIENTS];
static float igstack_life[MAX_CLIENTS];	/* when this life's arm-up first looked (ig_stack) */
static int IG_ArmOwnHalf(bot_state_t *bs, const vec3_t org);

/* The stack (libvar ig_stack, off; Billy, 2026-12-06: flag runners went in with no armour and hardly a gun -- turtling
 * is a worry, but that is not how a player plays). q2ctf1, 3 x 10 min: as the runner committed to their flag, 42% had no
 * power weapon, 44% no armour (26 on average). An attacker getting their flag, still in its own half, with armour under
 * ig_stackarmor (50), counts as not fit, so its arm-up takes armour too (the arm-up's own reach and 30 s limits) -- for
 * the first ig_stackmax (25) s of its life only, so it never hangs about at home. */
int IG_StackNeed(bot_state_t *bs)
{
	int c = bs->client;

	int only = (int) LibVarValue("ig_stackteam", "0");

	if (gametype != GT_CTF || !LibVarValue("ig_stack", "0") || c < 0 || c >= MAX_CLIENTS) return 0;
	if (only && (only == 1) != (BotTeam(bs) == TEAM_RED)) return 0;	/* ig_stackteam 1/2: one team (and ig_runnerarmed with it) */
	if (bs->ltgtype != LTG_GETFLAG || IG_Role(c) != IGR_ATTACK) return 0;
	if (FloatTime() - igstack_life[c] > LibVarValue("ig_stackmax", "25")) return 0;
	if (!IG_ArmOwnHalf(bs, bs->origin)) return 0;
	return bs->inventory[INVENTORY_ARMOR] < LibVarValue("ig_stackarmor", "50");
}

int IG_ArmOn(void)
{
	return LibVarValue("ig_arm", "0") != 0;
}

#define INV(x) (bs->inventory[x])

int IG_ArmArmed(bot_state_t *bs)
{
	/* the power weapons (Billy, 2026-11-30: the rocket launcher, railgun, chaingun and hyperblaster;
	 * everything else is lower tier -- the super shotgun no longer arms a bot; the BFG neither, 2026-12-01) */
	return (INV(INVENTORY_ROCKETLAUNCHER) > 0 && INV(INVENTORY_ROCKETS) >= 5) ||
		   (INV(INVENTORY_RAILGUN) > 0 && INV(INVENTORY_SLUGS) >= 5) ||
		   (INV(INVENTORY_CHAINGUN) > 0 && INV(INVENTORY_BULLETS) >= 50) ||
		   (INV(INVENTORY_HYPERBLASTER) > 0 && INV(INVENTORY_CELLS) >= 50);
}

/* The ready rule (libvar ig_armready, 0 -- off: attackers waited, captures 4.3 -> 3.4 / 10 min over 24 x 10 min; the 2026-12-01 design): an attacker leaves only ready -- a power weapon
 * with ammo, health ig_armreadyhealth (90), armour ig_armreadyarmour (25); not maxed. Everyone else is fit at
 * health + armour of ig_armfit (80), as before. */
static int IG_ArmReadyRule(bot_state_t *bs)
{
	return LibVarValue("ig_armready", "0") && (bs->ltgtype == LTG_GETFLAG || bs->ltgtype == LTG_ATTACKENEMYBASE);
}

static int IG_ArmFit(bot_state_t *bs)
{
	if (IG_ArmReadyRule(bs))
		return INV(INVENTORY_HEALTH) >= LibVarValue("ig_armreadyhealth", "90") && INV(INVENTORY_ARMOR) >= LibVarValue("ig_armreadyarmour", "25");
	return INV(INVENTORY_HEALTH) + INV(INVENTORY_ARMOR) >= LibVarValue("ig_armfit", "80");
}

/* how much an arming-up bot wants an item (0: not at all); weapons stay in CTF, so a gun it has is ammo only */
static int IG_ArmOwnHalf(bot_state_t *bs, const vec3_t org);
static float IG_ArmWant(const char *cls, const vec3_t org, void *ctx)
{
	bot_state_t *bs = ctx;
	int armed = IG_ArmArmed(bs), bare = INV(INVENTORY_ARMOR) < 50;
	int hurt = INV(INVENTORY_HEALTH) < (IG_ArmReadyRule(bs) ? LibVarValue("ig_armreadyhealth", "90") : 80);	/* (an attacker under the ready rule's health) */
	float body = armed ? 1 : 0.5f;	/* unarmed: guns first -- but body and combat armour come before the
									 * hyperblaster and its cells (Billy, 2026-12-01: bots in q2ctf1's water took
									 * those and swam past the body armour) */

	if (bs->ltgtype == LTG_DEFENDKEYAREA && !IG_ArmOwnHalf(bs, org)) return 0;	/* a defender: its own half's */

	if (!strcmp(cls, "weapon_rocketlauncher")) return INV(INVENTORY_ROCKETLAUNCHER) ? 0 : 1.0f;
	if (!strcmp(cls, "weapon_railgun")) return INV(INVENTORY_RAILGUN) ? 0 : 1.0f;
	if (!strcmp(cls, "weapon_hyperblaster")) return INV(INVENTORY_HYPERBLASTER) ? 0 : 0.9f;
	if (!strcmp(cls, "weapon_chaingun")) return INV(INVENTORY_CHAINGUN) ? 0 : 0.9f;
	if (!strcmp(cls, "weapon_supershotgun")) return INV(INVENTORY_SUPERSHOTGUN) ? 0 : 0.2f;	/* lower tier: only when nothing better is near */
	if (!strcmp(cls, "ammo_rockets")) return INV(INVENTORY_ROCKETLAUNCHER) && INV(INVENTORY_ROCKETS) < 20 ? 0.7f : 0;
	if (!strcmp(cls, "ammo_slugs")) return INV(INVENTORY_RAILGUN) && INV(INVENTORY_SLUGS) < 10 ? 0.7f : 0;
	if (!strcmp(cls, "ammo_cells")) return INV(INVENTORY_HYPERBLASTER) && INV(INVENTORY_CELLS) < 100 ? 0.7f : 0;
	if (!strcmp(cls, "ammo_bullets")) return INV(INVENTORY_CHAINGUN) && INV(INVENTORY_BULLETS) < 100 ? 0.6f : 0;
	if (!strcmp(cls, "ammo_shells")) return 0;
	if (bare) {
		if (!strcmp(cls, "item_armor_body")) return 1.0f;
		if (!strcmp(cls, "item_armor_combat")) return 0.95f;
		if (!strcmp(cls, "item_power_shield")) return 0.6f * body;
		if (!strcmp(cls, "item_armor_jacket")) return 0.5f * body;
		if (!strcmp(cls, "item_armor_shard")) return 0.1f * body;
	}
	if (hurt) {
		if (!strcmp(cls, "item_health_mega")) return 1.0f * body;
		if (!strcmp(cls, "item_health_large")) return 0.5f * body;
		if (!strcmp(cls, "item_health")) return 0.3f * body;
		if (!strcmp(cls, "item_health_small")) return 0.05f * body;
	}
	return 0;
}

/* the railgun detour: only the railgun, from further off */
/* top-ups only on the bot's own half (Billy, 2026-11-30): q2ctf1's railgun rooms lie under each base,
 * close to the middle through the walls but reached only through that base's flag room, so an attacker
 * went down the enemy's lift for its railgun and back up, attack after attack (Klesk) */
static int IG_ArmOwnHalf(bot_state_t *bs, const vec3_t org)
{
	bot_goal_t *own, *enemy;

	if (gametype != GT_CTF || !LibVarValue("ig_armownhalf", "1")) return 1;
	switch (BotTeam(bs)) {
		case TEAM_RED: own = &ctf_redflag; enemy = &ctf_blueflag; break;
		case TEAM_BLUE: own = &ctf_blueflag; enemy = &ctf_redflag; break;
		default: return 1;
	}
	if (!own->areanum || !enemy->areanum) return 1;
	return Distance(org, own->origin) <= Distance(org, enemy->origin);
}

/* the bot at its own base: within ig_armrailbase (900) units of its flag (Billy: the rail room is off the flag
 * room, down the lift) -- railgun trips begun from the water or the middle, near it only through the walls,
 * ran out of time on the long way round */
static int IG_ArmAtBase(bot_state_t *bs)
{
	bot_goal_t *own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : BotTeam(bs) == TEAM_BLUE ? &ctf_blueflag : NULL;

	if (gametype != GT_CTF || !own || !own->areanum) return 1;
	return Distance(bs->origin, own->origin) < LibVarValue("ig_armrailbase", "900");
}

static float IG_ArmWantRail(const char *cls, const vec3_t org, void *ctx)
{
	bot_state_t *bs = ctx;
	return !strcmp(cls, "weapon_railgun") && !INV(INVENTORY_RAILGUN) && MEM(bs->client)->railwant && IG_ArmOwnHalf(bs, org) && IG_ArmAtBase(bs) ? 1.0f : 0;
}

/* the top-up detour (Billy, 2026-11-29: bots walked past the flag room's power shield and yellow armour
 * when not on full armour; and more railgun): what an armed, fit bot still lacks, when it is near */
/* the base's rocket launcher, armed or not, before the railgun (Billy, 2026-11-30: weapons stay, so every
 * spawn and every pass through the base should take it; a bot armed by a railgun or chaingun on its way
 * walked by it) */
/* an item in the bot's own base: within ig_armrailbase (900) of its flag -- "its own half" took q2ctf1 bots from
 * the rail room to the cells under the middle pool, where they swam and hooked about (Billy on 27913, 2026-11-30:
 * all the bots stuck) */
static int igarm_anywhere;	/* the base-only rule off while the detour choosers run (IG_ArmDetourChoose) */
static int IG_ArmBaseItem(bot_state_t *bs, const vec3_t org)
{
	bot_goal_t *own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : BotTeam(bs) == TEAM_BLUE ? &ctf_blueflag : NULL;

	if (igarm_anywhere) return 1;

	if (gametype != GT_CTF || !own || !own->areanum) return IG_ArmOwnHalf(bs, org);
	return Distance(org, own->origin) < LibVarValue("ig_armrailbase", "900");
}

/* the power weapons only, for an unarmed bot (ig_armreachpower; Billy, 2026-12-05: bots fought with shotguns,
 * unarmed 70% of the time on 27914 -- the reach limit sent them past power weapons more than 6 s away): a power
 * weapon it lacks, or ammo for one it holds empty */
static float IG_ArmWantPower(const char *cls, const vec3_t org, void *ctx)
{
	bot_state_t *bs = ctx;

	if (IG_ArmArmed(bs)) return 0;
	if (bs->ltgtype == LTG_DEFENDKEYAREA && !IG_ArmOwnHalf(bs, org)) return 0;
	if (!strcmp(cls, "weapon_rocketlauncher")) return INV(INVENTORY_ROCKETLAUNCHER) ? 0 : 1.0f;
	if (!strcmp(cls, "weapon_railgun")) return INV(INVENTORY_RAILGUN) ? 0 : 0.95f;
	if (!strcmp(cls, "weapon_chaingun")) return INV(INVENTORY_CHAINGUN) ? 0 : 0.9f;
	if (!strcmp(cls, "weapon_hyperblaster")) return INV(INVENTORY_HYPERBLASTER) ? 0 : 0.9f;
	if (!strcmp(cls, "ammo_rockets")) return INV(INVENTORY_ROCKETLAUNCHER) ? 0.8f : 0;
	if (!strcmp(cls, "ammo_slugs")) return INV(INVENTORY_RAILGUN) ? 0.8f : 0;
	if (!strcmp(cls, "ammo_bullets")) return INV(INVENTORY_CHAINGUN) ? 0.7f : 0;
	if (!strcmp(cls, "ammo_cells")) return INV(INVENTORY_HYPERBLASTER) ? 0.7f : 0;
	return 0;
}

static float IG_ArmWantRL(const char *cls, const vec3_t org, void *ctx)
{
	bot_state_t *bs = ctx;

	return !strcmp(cls, "weapon_rocketlauncher") && !INV(INVENTORY_ROCKETLAUNCHER) && IG_ArmOwnHalf(bs, org) && IG_ArmAtBase(bs) ? 1.0f : 0;
}

/* spare ammo for the power weapons it holds, close by: the box beside the base's rocket launcher before the
 * railgun trip, the slugs beside the railgun before the way back (Billy, 2026-11-30) */
static float IG_ArmWantAmmo(const char *cls, const vec3_t org, void *ctx)
{
	bot_state_t *bs = ctx;

	if (!IG_ArmBaseItem(bs, org)) return 0;
	if (!strcmp(cls, "ammo_rockets")) return INV(INVENTORY_ROCKETLAUNCHER) && INV(INVENTORY_ROCKETS) < 15 ? 1.0f : 0;
	if (!strcmp(cls, "ammo_slugs")) return INV(INVENTORY_RAILGUN) && INV(INVENTORY_SLUGS) < 20 ? 1.0f : 0;
	return 0;
}

static float IG_ArmWantTopup(const char *cls, const vec3_t org, void *ctx)
{
	bot_state_t *bs = ctx;
	int armour = INV(INVENTORY_ARMOR), health = INV(INVENTORY_HEALTH);

	if (!IG_ArmBaseItem(bs, org)) return 0;
	/* ammo for a power weapon it is low on (Billy, 2026-11-30: bots low on rockets walked past the flag room's) */
	if (!strcmp(cls, "ammo_rockets")) return INV(INVENTORY_ROCKETLAUNCHER) && INV(INVENTORY_ROCKETS) < 15 ? 0.9f : 0;
	if (!strcmp(cls, "ammo_slugs")) return INV(INVENTORY_RAILGUN) && INV(INVENTORY_SLUGS) < 20 ? 0.9f : 0;
	if (LibVarValue("ig_armdrill", "0")) return 0;	/* the re-arm drill: its four items only (Billy, 2026-11-30) */
	if (!strcmp(cls, "ammo_cells")) return INV(INVENTORY_HYPERBLASTER) && INV(INVENTORY_CELLS) < 75 ? 0.8f : 0;
	if (!strcmp(cls, "ammo_bullets")) return INV(INVENTORY_CHAINGUN) && INV(INVENTORY_BULLETS) < 100 ? 0.7f : 0;

	if (!strcmp(cls, "item_power_shield")) return INV(INVENTORY_POWERSHIELD) ? 0 : 0.9f;
	if (!strcmp(cls, "item_armor_body")) return armour < 150 ? 1.0f : 0;
	if (!strcmp(cls, "item_armor_combat")) return armour < 100 ? 0.8f : 0;
	if (!strcmp(cls, "item_armor_jacket")) return armour < 50 ? 0.4f : 0;
	if (!strcmp(cls, "item_health_mega")) return health < 100 ? 0.8f : 0;
	return 0;
}

/* Detour pricing (libvar ig_armdetour, 1; the 2026-12-01 design: needs priced by detour, re-arm anywhere): a
 * top-up is the item that adds least to the bot's way to its task's goal -- route to the item + from it to
 * the goal - the direct route -- within ig_armdetourmax (5) s, wherever it lies; it replaced the distance
 * limits and the own-base rule (items within 900 of the bot's flag, rocket launcher 800, ammo 800, armour and
 * the rest 600 and 45 s of route). The railgun trip keeps its own rule. */
static int IG_ArmTaskGoal(bot_state_t *bs, bot_goal_t *goal)
{
	bot_goal_t *own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : BotTeam(bs) == TEAM_BLUE ? &ctf_blueflag : NULL;
	bot_goal_t *enemy = BotTeam(bs) == TEAM_RED ? &ctf_blueflag : BotTeam(bs) == TEAM_BLUE ? &ctf_redflag : NULL;

	switch (bs->ltgtype) {
	case LTG_GETFLAG: case LTG_RETURNFLAG: case LTG_ATTACKENEMYBASE:
		if (gametype == GT_CTF && enemy && enemy->areanum) { *goal = *enemy; return 1; }
		break;
	case LTG_RUSHBASE:
		if (gametype == GT_CTF && own && own->areanum) { *goal = *own; return 1; }
		break;
	case LTG_DEFENDKEYAREA: case LTG_TEAMACCOMPANY: case LTG_TEAMHELP: case LTG_CAMP: case LTG_CAMPORDER:
		if (bs->teamgoal.areanum) { *goal = bs->teamgoal; return 1; }
		break;
	}
	return 0;
}

static float IG_ArmWantRailAny(const char *cls, const vec3_t org, void *ctx)
{
	bot_state_t *bs = ctx;

	return !strcmp(cls, "weapon_railgun") && !INV(INVENTORY_RAILGUN) && MEM(bs->client)->railwant ? 1.0f : 0;
}

static float IG_ArmWantRLAny(const char *cls, const vec3_t org, void *ctx)
{
	bot_state_t *bs = ctx;

	return !strcmp(cls, "weapon_rocketlauncher") && !INV(INVENTORY_ROCKETLAUNCHER) ? 1.0f : 0;
}


/* Claims between mates (libvar ig_armclaim, pushed with ig_botarm; the 2026-12-01 design): an arm item a teammate is
 * already on its way to -- its errand's item -- is left to it, unless this bot would get there ig_armclaimlead (1) s
 * sooner. 16% of arm-item picks raced a mate for the same item (q2ctf1, 6 x 10 min), mostly the same rockets box:
 * one of the two came away empty and had to look again. The memory is each bot's own; a mate's claim is read from
 * its errand, as a player sees where a teammate is heading. */
static int IG_ArmClaimed(bot_state_t *bs, const vec3_t org)
{
	int i, area, mine, theirs;
	igm_errand_t *e;
	aas_entityinfo_t ent;

	if (!LibVarValue("ig_armclaim", "0")) return 0;
	area = BotPointAreaNum((float *) org);
	if (area <= 0) return 0;
	mine = -1;
	for (i = 0; i < MAX_CLIENTS; i++) {
		if (i == bs->client || !BotSameTeam(bs, i)) continue;
		e = IG_MemErrand(i);
		if (!e || !e->goal.number || Distance(e->goal.origin, org) > 16) continue;
		BotEntityInfo(i, &ent);
		if (!ent.valid || EntityIsDead(&ent)) continue;
		if (mine < 0) mine = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, area, bs->tfl);
		theirs = trap_AAS_AreaTravelTimeToGoalArea(BotPointAreaNum(ent.origin), ent.origin, area, bs->tfl);
		if (theirs <= 0) continue;
		if (mine <= 0 || mine + LibVarValue("ig_armclaimlead", "1") * 100 > theirs) return 1;
	}
	return 0;
}

static float (*igarm_inner)(const char *, const vec3_t, void *);
static int igarm_claimhit;	/* the last choice passed over an item a mate had claimed */
static float IG_ArmWantUnclaimed(const char *cls, const vec3_t org, void *ctx)
{
	float w = igarm_inner(cls, org, ctx);

	/* a defender re-arms and tops up in our base only (libvar ig_armdefendbase, 1): with one defender a team (the
	 * roles, ig_roles) our flag was left unguarded 26% of the time, against 13%, while it went for items in our half */
	if (w > 0 && ((bot_state_t *) ctx)->ltgtype == LTG_DEFENDKEYAREA && LibVarValue("ig_armdefendbase", "1") &&
		!IG_InOurBase(ctx, org)) return 0;
	if (w > 0 && IG_ArmClaimed(ctx, org)) {
		igarm_claimhit = 1;
		return 0;
	}
	return w;
}

static int IG_ArmChooseC(int gs, vec3_t origin, int tfl, float (*want)(const char *, const vec3_t, void *), void *ctx, int maxtt, float maxdist)
{
	igarm_inner = want;
	return IG_BotChooseArmItem(gs, origin, tfl, IG_ArmWantUnclaimed, ctx, maxtt, maxdist);
}

static int IG_ArmChooseDC(int gs, vec3_t origin, int tfl, float (*want)(const char *, const vec3_t, void *), void *ctx, int goalarea, const float *goalorigin, int max)
{
	igarm_inner = want;
	return IG_BotChooseArmItemDetour(gs, origin, tfl, IG_ArmWantUnclaimed, ctx, goalarea, goalorigin, max);
}

static int IG_ArmDetourChoose(bot_state_t *bs, float (*want)(const char *, const vec3_t, void *), int max)
{
	bot_goal_t task;
	int r;

	if (max < 0) max = (int) (LibVarValue("ig_armdetourmax", "5") * 100);

	igarm_anywhere = 1;
	if (IG_ArmTaskGoal(bs, &task))
		r = IG_ArmChooseDC(bs->gs, bs->origin, bs->tfl, want, bs, task.areanum, task.origin, max);
	else
		r = IG_ArmChooseDC(bs->gs, bs->origin, bs->tfl, want, bs, 0, NULL, max);
	igarm_anywhere = 0;
	return r;
}

/* AIEnter_Respawn (ai_dmnet.c): a death. The next life rolls the railgun again and keeps nothing of this
 * one's: until 2026-11-30 the reset sat in IG_ArmUpWanted, which never runs on a dead bot -- the railgun
 * roll was made once a game, and a trip a bot died on (the railgun's, re-aimed for 25 s) or a cooldown
 * carried into the next life sent the fresh spawn after the old goal, past its base's rocket launcher */
void IG_ArmRespawn(bot_state_t *bs)
{
	int c = bs->client;

	if (c < 0 || c >= MAX_CLIENTS) return;
	if (ONERRAND(c) && ERR(c).kind != IGE_RAIL) IG_ArmErrLog(bs, ERR(c).kind == IGE_REARM ? "rearm" : "topup", "death", ERR(c).kind == IGE_REARM ? igel_itemstart[c] : ERR(c).since);
	IG_ArmSpellLog(bs, "death");
	IG_MemNewLife(c);
}

/* the arm item just chosen, logged (libvar ig_armgoallog 1): for counting teammates who go for the same item
 * (tools/igbrainstat.py --races; the 2026-12-01 design's question on claims between mates) */
static void IG_ArmGoalLog(bot_state_t *bs, const char *kind)
{
	char name[48];

	if (!LibVarValue("ig_armgoallog", "0") || !ERR(bs->client).goal.number) return;
	trap_BotGoalName(ERR(bs->client).goal.number, name, sizeof(name));
	BotAI_Print(PRT_MESSAGE, "igarmgoal %d team %d %s item %d %s\n", bs->client, BotTeam(bs), kind, ERR(bs->client).goal.number, name);
}

/* libvar ig_armerrlog 1 (diagnostic, 2026-12-03: bots spent ~70% of their time on arm-up errands): each errand
 * item's end -- `igerr <c> <kind> <item> <touched|deadline|need> after <s> arrived <s before the end, -1 never>
 * present <item entity seen this frame> dist <units> hp <h> ar <a> armed <0|1>`; and each re-arm spell's end --
 * `igspell <c> <armed|max|death> after <s> items <n>` */
static float igel_arrive[MAX_CLIENTS], igel_start[MAX_CLIENTS];
static int igel_tt0[MAX_CLIENTS], igel_node[MAX_CLIENTS][3];

/* each think (from IG_MemSee): where an errand's time goes -- fighting, retreating, or on its way */
void IG_ArmErrThink(bot_state_t *bs)
{
	int c = bs->client;

	if (c < 0 || c >= MAX_CLIENTS || !ONERRAND(c) || !LibVarValue("ig_armerrlog", "0")) return;
	if (bs->ainode == AINode_Battle_Fight || bs->ainode == AINode_Battle_Chase) igel_node[c][0]++;
	else if (bs->ainode == AINode_Battle_Retreat || bs->ainode == AINode_Battle_NBG) igel_node[c][1]++;
	else igel_node[c][2]++;
}
static int igel_items[MAX_CLIENTS];

static void IG_ArmErrLog(bot_state_t *bs, const char *kind, const char *why, float since)
{
	char name[48];
	aas_entityinfo_t ent;
	int c = bs->client;
	float now = FloatTime();
	bot_goal_t *g = &ERR(c).goal;

	if (!LibVarValue("ig_armerrlog", "0") || !g->number) return;
	trap_BotGoalName(g->number, name, sizeof(name));
	BotEntityInfo(g->entitynum, &ent);
	BotAI_Print(PRT_MESSAGE, "igerr %d %s \"%s\" %s after %.1f arrived %.1f present %d dist %.0f hp %d ar %d armed %d tt0 %d tt1 %d fight %d retreat %d seek %d\n", c, kind, name, why,
		now - since, igel_arrive[c] > 0 ? now - igel_arrive[c] : -1.0f, ent.valid, Distance(bs->origin, g->origin),
		INV(INVENTORY_HEALTH), INV(INVENTORY_ARMOR), IG_ArmArmed(bs), igel_tt0[c],
		bs->areanum > 0 ? trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, g->areanum, bs->tfl) : -1, igel_node[c][0], igel_node[c][1], igel_node[c][2]);
	memset(igel_node[c], 0, sizeof(igel_node[c]));
	igel_arrive[c] = 0;
}

static void IG_ArmErrNear(bot_state_t *bs)
{
	int c = bs->client;

	if (!igel_arrive[c] && Distance(bs->origin, ERR(c).goal.origin) < 100) igel_arrive[c] = FloatTime();
}

void IG_ArmSpellLog(bot_state_t *bs, const char *why)
{
	int c = bs->client;

	if (c < 0 || c >= MAX_CLIENTS || !igel_start[c]) return;
	if (LibVarValue("ig_armerrlog", "0"))
		BotAI_Print(PRT_MESSAGE, "igspell %d %s after %.1f items %d\n", c, why, FloatTime() - igel_start[c], igel_items[c]);
	igel_start[c] = 0;
}

/* B2: on an arm-up or top-up trip? Its nearby-item detours stay within ig_armnbgrange (100; BotNearbyGoal):
 * a defender's 400 took bots on q2ctf1's railgun trip out of the lift shaft for the health above, and
 * back down, till the trip ran out (2026-11-30) */
int IG_ArmTripOn(bot_state_t *bs)
{
	int c = bs->client;

	return IG_ArmOn() && c >= 0 && c < MAX_CLIENTS && ONERRAND(c);
}

/* B2: is this bot arming up (state kept per client)? Every think, from BotLongTermGoal */
int IG_ArmUpWanted(bot_state_t *bs)
{
	int c = bs->client, need, rl;
	float now = FloatTime();

	/* (a new life is marked by IG_ArmRespawn: this runs only while the bot is alive) */
	if (!IG_ArmOn() || c < 0 || c >= MAX_CLIENTS || BotIsDead(bs)) return 0;
	/* the railgun detour is a choice made once a life (Billy, 2026-11-30: the bots kept going down to the
	 * railgun room -- weapons stay, so a fresh life never has one, and every life went down the lift):
	 * ig_armrailchance (1) of lives want it -- and a trip that comes back without it is not tried again this life */
	if (!MEM(c)->lifeset) {
		MEM(c)->lifeset = 1;
		igstack_life[c] = now;
		MEM(c)->railwant = random() < LibVarValue("ig_armrailchance", "1");
	}
	/* defenders arm up too, from their own half (IG_ArmWant): skipped until 2026-11-30, a defender went
	 * straight to its flag with what it had -- one bot a team is a defender, and never took its base's
	 * rocket launcher (Billy: every spawn re-arms) */
	if (BotCTFCarryingFlag(bs) || (bs->ltgtype == LTG_DEFENDKEYAREA && !LibVarValue("ig_armdefend", "1"))) {
		MEM(c)->nerrands = 0;
		return 0;
	}
	if (IG_GrabAndGo(bs)) return 0;	/* B3, get in and get out: no errand in their base (ig_grabgo); the errand resumes after */
	MEM(c)->need[IGN_WEAPON] = !IG_ArmArmed(bs);
	MEM(c)->need[IGN_FIT] = !IG_ArmFit(bs) || IG_StackNeed(bs);	/* (an attacker's armour, ig_stack) */
	need = MEM(c)->need[IGN_WEAPON] || MEM(c)->need[IGN_FIT];
	IG_MemLog(c);
	if (LibVarValue("ig_armraildebug", "0") && !INV(INVENTORY_RAILGUN) && IG_ArmAtBase(bs)) {	/* why no railgun trip, once a second */
		static float last[MAX_CLIENTS];
		if (now - last[c] >= 1 || now < last[c]) {
			last[c] = now;
			BotAI_Print(PRT_MESSAGE, "igrail %d role %d ltg %d railwant %d needw %d needf %d errand %d kind %d look %.1f cool %.1f rockets %d hp %d ar %d\n", c, IG_Role(c), bs->ltgtype,
				MEM(c)->railwant, MEM(c)->need[IGN_WEAPON] != 0, MEM(c)->need[IGN_FIT] != 0, MEM(c)->nerrands, ONERRAND(c) ? (int) ERR(c).kind : -1, MEM(c)->nextlook - now, MEM(c)->cool - now,
				INV(INVENTORY_ROCKETS), INV(INVENTORY_HEALTH), INV(INVENTORY_ARMOR));
		}
	}
	if (ONERRAND(c) && ERR(c).kind != IGE_REARM) {	/* the top-up detour: till its item is reached, or 15 s */
		/* (the railgun trip goes on through a scratch: it gives way only when unarmed or badly hurt) */
		if (need && (ERR(c).kind != IGE_RAIL || !IG_ArmArmed(bs) || INV(INVENTORY_HEALTH) + INV(INVENTORY_ARMOR) < 50)) {	/* hurt or out of ammo on the way: a real arm-up now */
			if (LibVarValue("ig_armdebug", "0")) BotAI_Print(PRT_MESSAGE, "igarm %d topup end need after %.1f\n", c, now - ERR(c).since);
			ERR(c).kind = IGE_REARM;	/* (its item, start and deadline kept) */
		}
		else if (ERR(c).got || now - ERR(c).since > (ERR(c).kind == IGE_RAIL ? 25 : 15)) {
			/* came back without the railgun: no second try this life (Billy: down, back up without it, down
			 * again -- the floor beside the raised lift; the item's own goal reached but not the railgun) */
			if (ERR(c).kind == IGE_RAIL && !INV(INVENTORY_RAILGUN)) MEM(c)->railwant = 0;	/* (a railgun trip's: an armour or ammo trip's end leaves it) */
			if (LibVarValue("ig_armdebug", "0"))
				BotAI_Print(PRT_MESSAGE, "igarm %d topup end %s after %.1f at %.0f %.0f %.0f\n", c, INV(INVENTORY_RAILGUN) ? "railgun" : ERR(c).got ? "reached" : "timeout",
					now - ERR(c).since, bs->origin[0], bs->origin[1], bs->origin[2]);
			MEM(c)->nerrands = 0;
			/* the trip's item goal off the stack: left there, the stock item goal took it up again -- the bot
			 * turned back for a railgun it already had (Billy, 2026-11-30: bots hooking toward an item,
			 * then changing their minds) */
			trap_BotEmptyGoalStack(bs->gs);
			bs->ltg_time = 0;
			return 0;
		} else return 1;
	}
	if (!ONERRAND(c)) {
		int railitem;

		if (!need) {
			if (!LibVarValue("ig_armtopup", "1") || now < MEM(c)->nextlook) return 0;
			/* every ig_armtopwait (4) s; at its own base every 0.5 s -- a bot that took its rocket launcher
			 * in passing had left the base before the 4 s look came round */
			MEM(c)->nextlook = now + (IG_ArmAtBase(bs) ? 0.5f : LibVarValue("ig_armtopwait", "4"));
			/* pushed over the current goal, which comes back once the item is reached */
			/* the railgun first, from up to ig_armraildist (1200) units, no route-time limit (ig_armrailtt 0): the
			 * navigation knows no way down a lift (bspc builds the plats raised, the shaft covered) and prices
			 * the trip from the base 38 s the long way round, which a bot runs in 7 s, dropping down the open
			 * shaft; only from the bot's own base, so the railgun is truly near; armour, the power shield and a
			 * megahealth only close by, ig_armtopdist (600): all of them from 1200 had teams turtling --
			 * captures 5.0 -> 3.2 / 10 min on q2ctf1, railgun pickups halved */
			/* the base's rocket launcher before all of them, within ig_armtopdist */
			if (LibVarValue("ig_armdetour", "1")) {	/* by detour, anywhere (above IG_ArmTaskGoal) */
				rl = IG_ArmDetourChoose(bs, IG_ArmWantRLAny, -1);
				/* the railgun before the ammo top-up (libvar ig_armrailfirst, off; Billy, 2026-12-06: bots no longer went
				 * for the railgun -- q2ctf1, 3 x 10 min: 304 rocket top-ups at base against 13 railgun trips, rockets under 20
				 * all the time and the ammo first), unless rockets are under ig_armrailrockets (10) */
				railitem = 0;
				if (!rl && LibVarValue("ig_armrailfirst", "0") && !LibVarValue("ig_armrailopt", "0") &&
					(!INV(INVENTORY_ROCKETLAUNCHER) || INV(INVENTORY_ROCKETS) >= LibVarValue("ig_armrailrockets", "10")))
					railitem = IG_ArmChooseC(bs->gs, bs->origin, bs->tfl, IG_ArmWantRail, bs, (int)(LibVarValue("ig_armrailtt", "0") * 100), LibVarValue("ig_armraildist", "1200"));
				if (!rl && !railitem) rl = IG_ArmDetourChoose(bs, IG_ArmWantAmmo, -1);
				/* the second weapon, optional (libvar ig_armrailopt, 0 -- off; the 2026-12-01 design): the railgun
				 * taken when its detour is small -- ig_armrailattack (5) s -- or the task values it: a defender's
				 * ig_armraildefend (15) s. Benched off (q2ctf1, 24 x 10 min): railgun pickups 9.7 -> 6.9 / 10 min,
				 * stuck kills 3 -> 14, the trips from mid-map taking the pipes. Waits on the pipe routes. */
				if (railitem) ;
				else if (LibVarValue("ig_armrailopt", "0"))
					railitem = !rl && IG_ArmDetourChoose(bs, IG_ArmWantRailAny,
						(int) (100 * (bs->ltgtype == LTG_DEFENDKEYAREA ? LibVarValue("ig_armraildefend", "15") : LibVarValue("ig_armrailattack", "5"))));
				else
					railitem = !rl && IG_ArmChooseC(bs->gs, bs->origin, bs->tfl, IG_ArmWantRail, bs, (int)(LibVarValue("ig_armrailtt", "0") * 100), LibVarValue("ig_armraildist", "1200"));
				if (!rl && !railitem && !IG_ArmDetourChoose(bs, IG_ArmWantTopup, -1)) return 0;
			} else {
			rl = IG_ArmChooseC(bs->gs, bs->origin, bs->tfl, IG_ArmWantRL, bs, 0, LibVarValue("ig_armrldist", "800"));
			/* then spare ammo within ig_armammodist (800: q2ctf1's rockets on the ledge by the lift), then the
			 * railgun, then the rest */
			if (!rl) rl = IG_ArmChooseC(bs->gs, bs->origin, bs->tfl, IG_ArmWantAmmo, bs, 0, LibVarValue("ig_armammodist", "800"));
			railitem = !rl && IG_ArmChooseC(bs->gs, bs->origin, bs->tfl, IG_ArmWantRail, bs, (int)(LibVarValue("ig_armrailtt", "0") * 100), LibVarValue("ig_armraildist", "1200"));
			if (!rl && !railitem &&
				!IG_ArmChooseC(bs->gs, bs->origin, bs->tfl, IG_ArmWantTopup, bs, (int)(LibVarValue("ig_armtoptt", "45") * 100), LibVarValue("ig_armtopdist", "600")))
				return 0;
			}
			MEM(c)->nerrands = 1;
			ERR(c).kind = railitem ? IGE_RAIL : IGE_TOPUP;
			ERR(c).got = 0;
			trap_BotGetTopGoal(bs->gs, &ERR(c).goal);
			IG_ArmGoalLog(bs, railitem ? "rail" : "topup");
			if (LibVarValue("ig_armdebug", "0")) {
				bot_goal_t tg;
				trap_BotGetTopGoal(bs->gs, &tg);
				BotAI_Print(PRT_MESSAGE, "igarm %d topup start at %.0f %.0f %.0f for %.0f %.0f %.0f railwant %d\n", c, bs->origin[0], bs->origin[1], bs->origin[2], tg.origin[0], tg.origin[1], tg.origin[2], MEM(c)->railwant);
			}
			ERR(c).since = now;
			ERR(c).deadline = now + (railitem ? 25 : 15);
			memset(igel_node[c], 0, sizeof(igel_node[c])); igel_arrive[c] = 0;
			igel_tt0[c] = bs->areanum > 0 ? trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, ERR(c).goal.areanum, bs->tfl) : -1;
			return 1;
		}
		/* the railgun trip with a power weapon in hand, though armour or health are still wanted (ig_armrailfirst):
		 * the trip below starts only when nothing is needed, which at the base hardly ever came (q2ctf1, 3 x 10 min:
		 * 28 looks, against 2268 railgun prices in arm-ups -- 89% past their reach, the railgun 8-10 s from a base) */
		if (LibVarValue("ig_armrailfirst", "0") && !LibVarValue("ig_armrailopt", "0") && IG_ArmArmed(bs) && now >= MEM(c)->nextlook) {
			MEM(c)->nextlook = now + 0.5f;
			if (IG_ArmChooseC(bs->gs, bs->origin, bs->tfl, IG_ArmWantRail, bs, (int)(LibVarValue("ig_armrailtt", "0") * 100), LibVarValue("ig_armraildist", "1200"))) {
				MEM(c)->nerrands = 1;
				ERR(c).kind = IGE_RAIL;
				ERR(c).got = 0;
				trap_BotGetTopGoal(bs->gs, &ERR(c).goal);
				IG_ArmGoalLog(bs, "rail");
				ERR(c).since = now;
				ERR(c).deadline = now + 25;
				memset(igel_node[c], 0, sizeof(igel_node[c])); igel_arrive[c] = 0;
				igel_tt0[c] = bs->areanum > 0 ? trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, ERR(c).goal.areanum, bs->tfl) : -1;
				return 1;
			}
		}
		if (now < MEM(c)->cool) return 0;
		MEM(c)->nerrands = 1;
		ERR(c).kind = IGE_REARM;
		ERR(c).since = now;
		ERR(c).fresh = 1;
		igel_start[c] = now; igel_items[c] = 0; igel_arrive[c] = 0;
		return 1;
	}
	if (!need || now - ERR(c).since > LibVarValue("ig_armmax", "30")) {
		if (ERR(c).goal.number) IG_ArmErrLog(bs, "rearm", need ? "max" : "need", igel_itemstart[c]);
		IG_ArmSpellLog(bs, need ? "max" : "armed");
		MEM(c)->nerrands = 0;
		MEM(c)->nextlook = 0;	/* armed: look for the railgun at once, still at base (the 4 s look came too late) */
		if (need) MEM(c)->cool = now + LibVarValue("ig_armcool", "15");
		trap_BotEmptyGoalStack(bs->gs);	/* (the arm item's goal with it) */
		bs->ltg_time = 0;	/* the usual goal chosen afresh */
		return 0;
	}
	return 1;
}

/* B2: the arming bot's long-term goal: the arm item, or (none up) the usual item goal -- not a team task */
/* The arm item chosen, on top of the goal stack again: a nearby item's detour (the stock BotNearbyGoal) pushes
 * and pops its own goal, and a trip that then chose afresh found its item on the avoid list its pick had put
 * it on -- a red bot near its rocket launcher settled for the chaingun (Billy, 2026-11-30: bots hooking toward
 * the rocket launcher, then going elsewhere) */
static int IG_ArmResume(bot_state_t *bs, bot_goal_t *goal)
{
	int c = bs->client;

	if (!trap_BotGetTopGoal(bs->gs, goal) || goal->number != ERR(c).goal.number) {
		trap_BotPushGoal(bs->gs, &ERR(c).goal);
		*goal = ERR(c).goal;
	}
	return 1;
}

int IG_ArmUpGoal(bot_state_t *bs, int tfl, bot_goal_t *goal)
{
	int c = bs->client;
	float now = FloatTime();

	if (ERR(c).kind == IGE_RAIL) {	/* the railgun trip: till the bot has it */
		if (INV(INVENTORY_RAILGUN) || ERR(c).deadline < now) {
			ERR(c).got = 1;
			trap_BotEmptyGoalStack(bs->gs);
			bs->ltg_time = 0;
			return BotGetItemLongTermGoal(bs, tfl, goal);
		}
		return IG_ArmResume(bs, goal);
	}
	if (ERR(c).kind == IGE_TOPUP) {	/* the top-up detour: one item, then the task again */
		/* done when touched, not when BotReachedGoal says so: that also ends a goal whose spot is in view
		 * with the item not seen, which ended railgun trips at the bottom of q2ctf1's lift shaft, looking up
		 * the corridor to the rail room -- 16 of 19 trips came back without it (2026-11-30) */
		if (!trap_BotTouchingGoal(bs->origin, &ERR(c).goal) && ERR(c).deadline >= now) { IG_ArmErrNear(bs); return IG_ArmResume(bs, goal); }
		IG_ArmErrLog(bs, "topup", ERR(c).deadline < now ? "deadline" : "touched", ERR(c).since);
		ERR(c).got = 1;
		trap_BotEmptyGoalStack(bs->gs);
		bs->ltg_time = 0;
		return BotGetItemLongTermGoal(bs, tfl, goal);
	}
	/* the arm-up proper: its item till touched (BotReachedGoal's spot-in-view ended these early too) or 10 s */
	if (ERR(c).fresh || !ERR(c).goal.number || trap_BotTouchingGoal(bs->origin, &ERR(c).goal) || ERR(c).deadline < now) {
		if (!ERR(c).fresh && ERR(c).goal.number) IG_ArmErrLog(bs, "rearm", ERR(c).deadline < now ? "deadline" : "touched", igel_itemstart[c]);
		ERR(c).fresh = 0;
		trap_BotEmptyGoalStack(bs->gs);
		/* at its base, the rocket launcher there first (weapons stay: every spawn's); a mate already on its way
		 * to it (claims, ig_armclaim): the railgun instead, the rockets after (libvar ig_armclaimrail, 1; Billy,
		 * 2026-12-01: the team's two power weapons split -- bots passed over for the launcher took the chaingun
		 * or armour, almost never the railgun) */
		int railpick = 0;
		/* only items within reach (libvar ig_armreach, s of route; 0 = any): 2026-12-03, 43% of arm-up time went
		 * on trips that ran out their 10 s, half of them to items over 10 s away when chosen. The railgun keeps its
		 * own limit (the navigation prices its lift 39 s; a bot runs it in 7) */
		int only = (int) LibVarValue("ig_armreachteam", "0");	/* 1 red, 2 blue only: head-to-head benches */
		int reach = !only || (only == 1) == (BotTeam(bs) == TEAM_RED) ? (int) (LibVarValue("ig_armreach", "0") * 100) : 0;
		/* a defender re-arms anywhere in our base (its items are our base's only, ig_armdefendbase), however far
		 * by route (libvar ig_armreachdefend, 1; Billy, 2026-12-03: keep the defender re-arming around the base --
		 * with the limit alone it gave up, stayed unarmed and retreated out of the base) */
		if (bs->ltgtype == LTG_DEFENDKEYAREA && LibVarValue("ig_armdefendbase", "1") && LibVarValue("ig_armreachdefend", "1") &&
			(!(only = (int) LibVarValue("ig_reachdefteam", "0")) || (only == 1) == (BotTeam(bs) == TEAM_RED))) reach = 0;

		/* power weapons reach further (ig_armreachpower, s of route; 0 = as the rest) */
		int preach = reach, ponly = (int) LibVarValue("ig_armpowerteam", "0");
		if (reach > 0 && LibVarValue("ig_armreachpower", "0") > 0 && (!ponly || (ponly == 1) == (BotTeam(bs) == TEAM_RED)))
			preach = (int) (LibVarValue("ig_armreachpower", "0") * 100);

		igarm_claimhit = 0;
		if (IG_ArmChooseC(bs->gs, bs->origin, tfl, IG_ArmWantRL, bs, reach, LibVarValue("ig_armrldist", "800")) ||
			(igarm_claimhit && LibVarValue("ig_armclaimrail", "1") &&
			 (railpick = IG_ArmChooseC(bs->gs, bs->origin, tfl, IG_ArmWantRail, bs, 0, LibVarValue("ig_armraildist", "1200")))) ||
			(preach != reach && IG_ArmChooseC(bs->gs, bs->origin, tfl, IG_ArmWantPower, bs, preach, 0)) ||
			IG_ArmChooseC(bs->gs, bs->origin, tfl, IG_ArmWant, bs, reach, 0)) {
			ERR(c).deadline = now + (railpick ? 25 : 10);	/* (the railgun's trip down the lift, as IGE_RAIL's) */
			igel_itemstart[c] = now; igel_items[c]++; igel_arrive[c] = 0; memset(igel_node[c], 0, sizeof(igel_node[c]));
			igel_tt0[c] = bs->areanum > 0 ? trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, ERR(c).goal.areanum, tfl) : -1;
			trap_BotGetTopGoal(bs->gs, &ERR(c).goal);
			IG_ArmGoalLog(bs, "rearm");
			*goal = ERR(c).goal;
			return 1;
		}
		ERR(c).goal.number = 0;
		bs->ltg_time = 0;
		if (reach > 0) {	/* nothing in reach: on with the task with what it has; a look again in ig_armreachwait (4) s */
			IG_ArmSpellLog(bs, "none");
			MEM(c)->nerrands = 0;
			MEM(c)->cool = now + LibVarValue("ig_armreachwait", "4");
		}
		return BotGetItemLongTermGoal(bs, tfl, goal);
	}
	IG_ArmErrNear(bs);
	return IG_ArmResume(bs, goal);
}

/* ig_chasebrain (ai_ig_status.c): the arm-up under way, as a line -- "re-arm: <item>", "top-up: <item>",
 * "railgun trip" -- or 0 when none */
int IG_ArmStatus(bot_state_t *bs, char *out, int size)
{
	int c = bs->client;
	char item[48];

	if (!IG_ArmOn() || c < 0 || c >= MAX_CLIENTS || !ONERRAND(c)) return 0;
	item[0] = 0;
	if (ERR(c).goal.number) trap_BotGoalName(ERR(c).goal.number, item, sizeof(item));
	if (ERR(c).kind == IGE_RAIL) Q_strncpyz(out, "railgun trip", size);
	else Com_sprintf(out, size, "%s: %s", IG_MemErrandName(ERR(c).kind), item[0] ? item : "?");
	return 1;
}

/* B2: unarmed bots never chase (BotWantsToChase) */
/* The re-arm drill (libvar ig_armdrill, pushed from the game cvar; src/ig/ig_armdrill.c): once the bot holds
 * the rocket launcher with 15 rockets and the railgun with 20 slugs, back to its own flag (Billy, 2026-11-30:
 * to show the whole re-arm, base to base) */
int IG_ArmDrillGoal(bot_state_t *bs, bot_goal_t *goal)
{
	if (!LibVarValue("ig_armdrill", "0") || !IG_ArmOn()) return 0;
	if (!INV(INVENTORY_ROCKETLAUNCHER) || INV(INVENTORY_ROCKETS) < 15 || !INV(INVENTORY_RAILGUN) || INV(INVENTORY_SLUGS) < 20) return 0;
	Com_Memcpy(goal, BotTeam(bs) == TEAM_RED ? &ctf_redflag : &ctf_blueflag, sizeof(*goal));
	return 1;
}

int IG_ArmUnarmed(bot_state_t *bs)
{
	return IG_ArmOn() && !BotCTFCarryingFlag(bs) && !IG_ArmArmed(bs);
}

/* B2: unarmed bots run from fights (BotWantsToRetreat) -- except with the super shotgun and its shells
 * against an enemy within ig_armssgfight (250) units (Billy, 2026-11-30: let it fight back up close) */
int IG_ArmRun(bot_state_t *bs)
{
	if (IG_FCChaseEnemy(bs)) return 0;	/* the enemy carrying our flag: chase it with what it has (ig_fcchase) */
	if (!IG_ArmUnarmed(bs)) return 0;
	if (INV(INVENTORY_SUPERSHOTGUN) > 0 && INV(INVENTORY_SHELLS) >= 2 && bs->enemy >= 0 &&
		bs->inventory[ENEMY_HORIZONTAL_DIST] < LibVarValue("ig_armssgfight", "250"))
		return 0;
	return 1;
}

/* B2: no blaster spam -- a weak gun holds fire unless the enemy is close (BotCheckAttack) */
int IG_ArmHoldFire(bot_state_t *bs)
{
	int w = bs->cur_ps.weapon;
	aas_entityinfo_t entinfo;
	vec3_t d;

	/* the blaster only: with the shotgun and machinegun held too, two unarmed bots circled each other
	 * and nobody fired (Billy, 27913, 2026-11-30) */
	if (!IG_ArmOn() || w != IGW_BLASTER || bs->enemy < 0) return 0;
	BotEntityInfo(bs->enemy, &entinfo);
	VectorSubtract(entinfo.origin, bs->origin, d);
	return VectorLength(d) > LibVarValue("ig_armclose", "160");
}

/* No flip-flopping (Billy saw Hossman switching on 27913, 2026-11-30; q2ctf1 measured 14 switches a
 * bot-minute, half back within 3 s): the stock pick redoes the choice every think from weights that
 * step with the enemy's distance. Keep the weapon in hand unless the new pick weighs ig_weapmargin
 * (25%) more and the hand has held it ig_weaphold (1.5) s -- a weapon with no weight left (out of
 * ammo) goes at once. Libvar ig_weapkeep (pushed with ig_botarm). */
float IG_BotWeaponWeight(int weaponstate, int *inventory, int weapon);

/* the power weapons first (Billy, 2026-11-30: nearly every bot fought with a shotgun; the bots' own
 * weapon files weight the shotguns 30-250 against the rocket launcher's 100): a bot with a power weapon
 * and its ammo fights with the best of those, except the super shotgun inside ig_weapssgclose (200)
 * units -- strong up close. Weapon numbers as weapons.c: chaingun 5, rocket launcher 8, hyperblaster 9,
 * railgun 10, BFG 11. */
static int IG_WeapPower(bot_state_t *bs, int pick)
{
	static const int power[5] = {8, 10, 5, 9, 11};
	int i, best = 0;
	float w, bestw = 0;

	if (pick == 5 || pick == 8 || pick == 9 || pick == 10 || pick == 11) return pick;
	if (pick == IGW_SSG && bs->inventory[ENEMY_HORIZONTAL_DIST] < LibVarValue("ig_weapssgclose", "200")) return pick;
	for (i = 0; i < 5; i++) {
		w = IG_BotWeaponWeight(bs->ws, bs->inventory, power[i]);
		if (w > bestw) { bestw = w; best = power[i]; }
	}
	return best ? best : pick;
}

int IG_WeapKeep(bot_state_t *bs, int pick)
{
	float cur, nw;

	int stock = pick;

	if (!LibVarValue("ig_weapkeep", "0")) return pick;
	pick = IG_WeapPower(bs, pick);
	if (pick == bs->weaponnum || bs->weaponnum <= 0) return pick;
	/* the power rule wins over the keep rule (ig_weappowerforce, 1; Billy, 2026-12-05: bots with a rocket launcher
	 * fought with the super shotgun -- its weight, 1.25 x over the launcher's out to 500 units in the bots' files,
	 * kept it in hand however far the enemy): a power weapon the rule picked over the stock pick replaces a
	 * weapon that is not one at once */
	if (pick != stock && LibVarValue("ig_weappowerforce", "1") &&
		bs->weaponnum != 5 && bs->weaponnum != 8 && bs->weaponnum != 9 && bs->weaponnum != 10 && bs->weaponnum != 11)
		return pick;
	cur = IG_BotWeaponWeight(bs->ws, bs->inventory, bs->weaponnum);
	if (cur <= 0) return pick;
	if (FloatTime() - bs->weaponchange_time < LibVarValue("ig_weaphold", "1.5")) return bs->weaponnum;
	nw = IG_BotWeaponWeight(bs->ws, bs->inventory, pick);
	return nw > cur * (1 + LibVarValue("ig_weapmargin", "0.25")) ? pick : bs->weaponnum;
}

/* B2: the super shotgun closes in (BotAttackMove's fighting distance) */
void IG_ArmAttackDist(bot_state_t *bs, float *dist, float *range)
{
	if (IG_ArmOn() && bs->cur_ps.weapon == IGW_SSG) {
		*dist = LibVarValue("ig_armssgdist", "70");
		*range = 30;
	}
}

/* libvar ig_swimfire (game ig_botswimfire, with ig_botnav): in a retreat or an item grab mid-fight, stock locks a
 * swimming bot's view to its swim direction (MOVERESULT_SWIMVIEW), so it never aims and all but never fires --
 * q2ctf1's water pipes, 12 matches: 3% of thinks with an enemy in sight fired there, 24-27% on dry land (Billy saw
 * bots face to face in the pipes not shooting, 2026-12-01). Aim at the enemy instead while it is in sight and the
 * weapon would fire; the game keeps the swim on its way whatever the view (ig_bot.c IG_BotSwimUp). */
int IG_SwimFire(bot_state_t *bs, bot_moveresult_t *mr)
{
	aas_entityinfo_t ent;
	vec3_t d;

	if (!(mr->flags & MOVERESULT_SWIMVIEW) || (mr->flags & MOVERESULT_MOVEMENTVIEW)) return 0;
	if (!LibVarValue("ig_swimfire", "0") || bs->enemy < 0 || bs->enemy >= MAX_CLIENTS) return 0;
	if (IG_ArmHoldFire(bs)) return 0;
	/* only an enemy ahead of the swim (within ig_swimfireangle, 60 deg): turning to one behind, a bot swimming
	 * into a pipe rose against its lip and stayed there till the stuck kill (q2ctf1's red pipe, 5 of 5 seeds) */
	BotEntityInfo(bs->enemy, &ent);
	VectorSubtract(ent.origin, bs->eye, d);
	if (VectorNormalize(d) <= 0 || VectorLength(mr->movedir) <= 0) return 0;
	if (DotProduct(d, mr->movedir) / VectorLength(mr->movedir) < cos(DEG2RAD(LibVarValue("ig_swimfireangle", "60")))) return 0;
	return BotEntityVisible(bs->entitynum, bs->eye, bs->viewangles, 360, bs->enemy) > 0;
}

/* B3's standoff (ai_ig_carrier.c; Billy, 2026-12-02: a carrier whose flag an enemy holds stays around our base, keeps
 * moving and re-arms): the arm item it wants, from our base only -- within ig_holdarmdist (900) of our stand. */
static float IG_ArmWantInBase(const char *cls, const vec3_t org, void *ctx)
{
	bot_state_t *bs = ctx;
	bot_goal_t *own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : &ctf_blueflag;

	if (Distance(org, own->origin) > LibVarValue("ig_holdarmdist", "900")) return 0;
	return IG_ArmWant(cls, org, ctx);
}

int IG_ArmCarrierItem(bot_state_t *bs, int tfl, bot_goal_t *goal)
{
	if (!IG_ArmOn() || (IG_ArmArmed(bs) && IG_ArmFit(bs))) return 0;
	trap_BotEmptyGoalStack(bs->gs);
	if (!IG_ArmChooseC(bs->gs, bs->origin, tfl, IG_ArmWantInBase, bs, 0, 0)) return 0;
	return trap_BotGetTopGoal(bs->gs, goal);
}
