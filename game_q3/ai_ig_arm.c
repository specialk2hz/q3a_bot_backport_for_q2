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
 *   railgun (5 slugs), chaingun (50 bullets), hyperblaster (50 cells), and the BFG (50 cells); the
 *   super shotgun, shotgun, machinegun, grenade launcher and blaster are lower tier. Weapons stay in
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

#define IGW_BLASTER     1
#define IGW_SHOTGUN     2
#define IGW_SSG         3
#define IGW_MACHINEGUN  4

float IG_BotWeaponWeight(int weaponstate, int *inventory, int weapon);
int IG_BotChooseArmItem(int goalstate, vec3_t origin, int travelflags, float (*want)(const char *classname, const vec3_t origin, void *ctx), void *ctx, int maxtt, float maxdist);
float LibVarValue(const char *var_name, const char *value);
int BotReachedGoal(bot_state_t *bs, bot_goal_t *goal);
int BotGetItemLongTermGoal(bot_state_t *bs, int tfl, bot_goal_t *goal);

static struct {
	int		active, rail, railgot;	/* arming up; of which a top-up detour; its item reached */
	int		lifeset, railwant;		/* this life's roll for the railgun detour, made at its start */
	float	since, cool, goaltime, railcheck;
	int		fresh;
} igarm[MAX_CLIENTS];

int IG_ArmOn(void)
{
	return LibVarValue("ig_arm", "0") != 0;
}

#define INV(x) (bs->inventory[x])

int IG_ArmArmed(bot_state_t *bs)
{
	/* the power weapons (Billy, 2026-11-30: the rocket launcher, railgun, chaingun and hyperblaster;
	 * everything else is lower tier -- the super shotgun no longer arms a bot); and the BFG */
	return (INV(INVENTORY_ROCKETLAUNCHER) > 0 && INV(INVENTORY_ROCKETS) >= 5) ||
		   (INV(INVENTORY_RAILGUN) > 0 && INV(INVENTORY_SLUGS) >= 5) ||
		   (INV(INVENTORY_CHAINGUN) > 0 && INV(INVENTORY_BULLETS) >= 50) ||
		   (INV(INVENTORY_HYPERBLASTER) > 0 && INV(INVENTORY_CELLS) >= 50) ||
		   (INV(INVENTORY_BFG10K) > 0 && INV(INVENTORY_CELLS) >= 50);
}

static int IG_ArmFit(bot_state_t *bs)
{
	return INV(INVENTORY_HEALTH) + INV(INVENTORY_ARMOR) >= LibVarValue("ig_armfit", "80");
}

/* how much an arming-up bot wants an item (0: not at all); weapons stay in CTF, so a gun it has is ammo only */
static float IG_ArmWant(const char *cls, const vec3_t org, void *ctx)
{
	bot_state_t *bs = ctx;
	int armed = IG_ArmArmed(bs), hurt = INV(INVENTORY_HEALTH) < 80, bare = INV(INVENTORY_ARMOR) < 50;
	float body = armed ? 1 : 0.5f;	/* unarmed: guns first */

	if (!strcmp(cls, "weapon_rocketlauncher")) return INV(INVENTORY_ROCKETLAUNCHER) ? 0 : 1.0f;
	if (!strcmp(cls, "weapon_railgun")) return INV(INVENTORY_RAILGUN) ? 0 : 1.0f;
	if (!strcmp(cls, "weapon_bfg")) return INV(INVENTORY_BFG10K) ? 0 : 1.0f;
	if (!strcmp(cls, "weapon_hyperblaster")) return INV(INVENTORY_HYPERBLASTER) ? 0 : 0.9f;
	if (!strcmp(cls, "weapon_chaingun")) return INV(INVENTORY_CHAINGUN) ? 0 : 0.9f;
	if (!strcmp(cls, "weapon_supershotgun")) return INV(INVENTORY_SUPERSHOTGUN) ? 0 : 0.2f;	/* lower tier: only when nothing better is near */
	if (!strcmp(cls, "ammo_rockets")) return INV(INVENTORY_ROCKETLAUNCHER) && INV(INVENTORY_ROCKETS) < 20 ? 0.7f : 0;
	if (!strcmp(cls, "ammo_slugs")) return INV(INVENTORY_RAILGUN) && INV(INVENTORY_SLUGS) < 10 ? 0.7f : 0;
	if (!strcmp(cls, "ammo_cells")) return (INV(INVENTORY_HYPERBLASTER) || INV(INVENTORY_BFG10K)) && INV(INVENTORY_CELLS) < 100 ? 0.7f : 0;
	if (!strcmp(cls, "ammo_bullets")) return INV(INVENTORY_CHAINGUN) && INV(INVENTORY_BULLETS) < 100 ? 0.6f : 0;
	if (!strcmp(cls, "ammo_shells")) return 0;
	if (bare) {
		if (!strcmp(cls, "item_armor_body")) return 1.0f * body;
		if (!strcmp(cls, "item_armor_combat")) return 0.8f * body;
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

static float IG_ArmWantRail(const char *cls, const vec3_t org, void *ctx)
{
	bot_state_t *bs = ctx;
	return !strcmp(cls, "weapon_railgun") && !INV(INVENTORY_RAILGUN) && igarm[bs->client].railwant && IG_ArmOwnHalf(bs, org) ? 1.0f : 0;
}

/* the top-up detour (Billy, 2026-11-29: bots walked past the flag room's power shield and yellow armour
 * when not on full armour; and more railgun): what an armed, fit bot still lacks, when it is near */
static float IG_ArmWantTopup(const char *cls, const vec3_t org, void *ctx)
{
	bot_state_t *bs = ctx;
	int armour = INV(INVENTORY_ARMOR), health = INV(INVENTORY_HEALTH);

	if (!IG_ArmOwnHalf(bs, org)) return 0;
	/* ammo for a power weapon it is low on (Billy, 2026-11-30: bots low on rockets walked past the flag room's) */
	if (!strcmp(cls, "ammo_rockets")) return INV(INVENTORY_ROCKETLAUNCHER) && INV(INVENTORY_ROCKETS) < 15 ? 0.9f : 0;
	if (!strcmp(cls, "ammo_slugs")) return INV(INVENTORY_RAILGUN) && INV(INVENTORY_SLUGS) < 10 ? 0.9f : 0;
	if (!strcmp(cls, "ammo_cells")) return (INV(INVENTORY_HYPERBLASTER) || INV(INVENTORY_BFG10K)) && INV(INVENTORY_CELLS) < 75 ? 0.8f : 0;
	if (!strcmp(cls, "ammo_bullets")) return INV(INVENTORY_CHAINGUN) && INV(INVENTORY_BULLETS) < 100 ? 0.7f : 0;

	if (!strcmp(cls, "item_power_shield")) return INV(INVENTORY_POWERSHIELD) ? 0 : 0.9f;
	if (!strcmp(cls, "item_armor_body")) return armour < 150 ? 1.0f : 0;
	if (!strcmp(cls, "item_armor_combat")) return armour < 100 ? 0.8f : 0;
	if (!strcmp(cls, "item_armor_jacket")) return armour < 50 ? 0.4f : 0;
	if (!strcmp(cls, "item_health_mega")) return health < 100 ? 0.8f : 0;
	return 0;
}

/* B2: is this bot arming up (state kept per client)? Every think, from BotLongTermGoal */
int IG_ArmUpWanted(bot_state_t *bs)
{
	int c = bs->client, need;
	float now = FloatTime();

	if (c >= 0 && c < MAX_CLIENTS && BotIsDead(bs)) igarm[c].lifeset = 0;	/* the next life rolls again */
	if (!IG_ArmOn() || c < 0 || c >= MAX_CLIENTS || BotIsDead(bs)) return 0;
	/* the railgun detour is a choice made once a life (Billy, 2026-11-30: the bots kept going down to the
	 * railgun room -- weapons stay, so a fresh life never has one, and every life went down the lift):
	 * ig_armrailchance (1) of lives want it -- and a trip that comes back without it is not tried again this life */
	if (!igarm[c].lifeset) {
		igarm[c].lifeset = 1;
		igarm[c].railwant = random() < LibVarValue("ig_armrailchance", "1");
	}
	if (BotCTFCarryingFlag(bs) || bs->ltgtype == LTG_DEFENDKEYAREA) {
		igarm[c].active = 0;
		return 0;
	}
	need = !IG_ArmArmed(bs) || !IG_ArmFit(bs);
	if (igarm[c].active && igarm[c].rail) {	/* the top-up detour: till its item is reached, or 15 s */
		if (need) igarm[c].rail = 0;		/* hurt or out of ammo on the way: a real arm-up now */
		else if (igarm[c].railgot || now - igarm[c].since > 15) {
			/* came back without the railgun: no second try this life (Billy: down, back up without it, down
			 * again -- the floor beside the raised lift; the item's own goal reached but not the railgun) */
			if (!INV(INVENTORY_RAILGUN)) igarm[c].railwant = 0;
			igarm[c].active = igarm[c].rail = 0;
			bs->ltg_time = 0;
			return 0;
		} else return 1;
	}
	if (!igarm[c].active) {
		if (!need) {
			if (!LibVarValue("ig_armtopup", "1") || now < igarm[c].railcheck) return 0;
			igarm[c].railcheck = now + LibVarValue("ig_armtopwait", "4");
			/* pushed over the current goal, which comes back once the item is reached */
			/* the railgun first, from up to ig_armraildist (1200) units; armour, the power shield and a
			 * megahealth only close by, ig_armtopdist (600): all of them from 1200 had teams turtling --
			 * captures 5.0 -> 3.2 / 10 min on q2ctf1, railgun pickups halved */
			if (!IG_BotChooseArmItem(bs->gs, bs->origin, bs->tfl, IG_ArmWantRail, bs, (int)(LibVarValue("ig_armtoptt", "45") * 100), LibVarValue("ig_armraildist", "1200")) &&
				!IG_BotChooseArmItem(bs->gs, bs->origin, bs->tfl, IG_ArmWantTopup, bs, (int)(LibVarValue("ig_armtoptt", "45") * 100), LibVarValue("ig_armtopdist", "600")))
				return 0;
			igarm[c].active = igarm[c].rail = 1;
			igarm[c].railgot = 0;
			igarm[c].since = now;
			igarm[c].goaltime = now + 15;
			return 1;
		}
		if (now < igarm[c].cool) return 0;
		igarm[c].active = 1;
		igarm[c].rail = 0;
		igarm[c].since = now;
		igarm[c].fresh = 1;
		return 1;
	}
	if (!need || now - igarm[c].since > LibVarValue("ig_armmax", "30")) {
		igarm[c].active = 0;
		if (need) igarm[c].cool = now + LibVarValue("ig_armcool", "15");
		bs->ltg_time = 0;	/* the usual goal chosen afresh */
		return 0;
	}
	return 1;
}

/* B2: the arming bot's long-term goal: the arm item, or (none up) the usual item goal -- not a team task */
int IG_ArmUpGoal(bot_state_t *bs, int tfl, bot_goal_t *goal)
{
	int c = bs->client;
	float now = FloatTime();

	if (igarm[c].rail) {	/* the top-up detour: one item, then the task again */
		if (trap_BotGetTopGoal(bs->gs, goal) && !BotReachedGoal(bs, goal) && igarm[c].goaltime >= now) return 1;
		igarm[c].railgot = 1;
		trap_BotPopGoal(bs->gs);
		bs->ltg_time = 0;
		return BotGetItemLongTermGoal(bs, tfl, goal);
	}
	if (igarm[c].fresh || !trap_BotGetTopGoal(bs->gs, goal) || BotReachedGoal(bs, goal) || igarm[c].goaltime < now) {
		igarm[c].fresh = 0;
		trap_BotPopGoal(bs->gs);
		if (IG_BotChooseArmItem(bs->gs, bs->origin, tfl, IG_ArmWant, bs, 0, 0)) {
			igarm[c].goaltime = now + 10;
			return trap_BotGetTopGoal(bs->gs, goal);
		}
		bs->ltg_time = 0;
		return BotGetItemLongTermGoal(bs, tfl, goal);
	}
	return 1;
}

/* B2: unarmed bots never chase (BotWantsToChase) */
int IG_ArmUnarmed(bot_state_t *bs)
{
	return IG_ArmOn() && !BotCTFCarryingFlag(bs) && !IG_ArmArmed(bs);
}

/* B2: unarmed bots run from fights (BotWantsToRetreat) -- except with the super shotgun and its shells
 * against an enemy within ig_armssgfight (250) units (Billy, 2026-11-30: let it fight back up close) */
int IG_ArmRun(bot_state_t *bs)
{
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

/* the power weapons first (Billy, 2026-11-30: "everyone is using pretty much shotgun"; the bots' own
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

	if (!LibVarValue("ig_weapkeep", "0")) return pick;
	pick = IG_WeapPower(bs, pick);
	if (pick == bs->weaponnum || bs->weaponnum <= 0) return pick;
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
