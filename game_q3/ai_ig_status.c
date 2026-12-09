/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_status.c -- ig_chasebrain (libvar, pushed from the game cvar ig_chasebrain): what a bot's brain
 * is doing, for a spectator chasing it (Billy, 2026-11-30: to see why a bot does what it does while watching).
 *
 * Every think, from BotAI: a short line -- the task > what the bot does instead right now (left out when
 * nothing), the route's step, the planner's move, the weapon --
 *   "get flag > top-up: Rockets | hook | sling | armed RL"
 * The task is the standing one (carry flag, the team goal's type, else roam); the doing is an arm-up, a fight,
 * chase or retreat, a nearby item, or a roamer's item goal.
 * sent to the game as the bot's own client command `ig_status "<line>"` when it changes, at most every
 * 0.2 s, and every 5 s regardless (src/ig/ig_hud.c keeps it and draws it under the chase line). Off: nothing.
 * The bot's chat path, no change to the game/brain interface. */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_dmnet.h"
#include "ai_ig.h"
#include "ai_ig_mem.h"
#include "inv.h"
#include "../botlib/be_ig_hook.h"

static const char *IGS_Travel(int tt)
{
	static const char *names[] = { "", "", "walk", "crouch", "step", "jump", "ladder", "drop", "swim", "water jump",
		"teleport", "lift", "rocket jump", "bfg jump", "hook", "double jump", "ramp jump", "strafe jump", "jump pad", "bob" };

	return tt > 0 && tt < (int) (sizeof(names) / sizeof(names[0])) ? names[tt] : "";
}

static const char *IGS_Weapon(int w)
{
	static const char *names[] = { "none", "Blaster", "Shotgun", "SSG", "MG", "CG", "Grenades", "GL", "RL", "HB", "RG", "BFG" };

	return w >= 0 && w < (int) (sizeof(names) / sizeof(names[0])) ? names[w] : "?";
}

/* the top goal's item name, or "" */
static void IGS_TopGoal(bot_state_t *bs, char *out, int size)
{
	bot_goal_t g;

	*out = 0;
	if (trap_BotGetTopGoal(bs->gs, &g)) trap_BotGoalName(g.number, out, size);
}

/* the role in front of the line (Billy, 2026-12-06: the chase camera should show the role the bot plays):
 * "Defense: ", "Midfield: ", "Offense: "; a midfielder or attacker called home as the second defender (ig_basehelp)
 * "Defense (help): "; none with the roles off */
static const char *IGS_Role(bot_state_t *bs)
{
	int r = IG_Role(bs->client);

	if (!IG_RolesOn() || r == IGR_NONE) return "";
	if (IG_Job(bs->client) == IGJ_HELPDEF) return "Defense (help): ";
	if (r == IGR_ATTACK && IG_Runner(bs)) return "Offense (runner): ";
	if (r == IGR_MID && IG_Runner(bs)) return "Midfield (runner): ";	/* (any bot getting their flag may run, Billy 2026-12-07: shown) */
	return r == IGR_DEFEND ? "Defense: " : r == IGR_MID ? "Midfield: " : r == IGR_ATTACK ? "Offense: " : "";
}

/* the standing task: the team's long-term goal, kept while the bot does something else */
static const char *IGS_Task(bot_state_t *bs)
{
	if (BotCTFCarryingFlag(bs)) return "carry flag";
	if (IG_Role(bs->client) == IGR_MID && IG_RolesOn()) return "midfield";
	switch (bs->ltgtype) {
	case LTG_TEAMHELP: return "help mate";
	case LTG_TEAMACCOMPANY: return "escort";
	case LTG_DEFENDKEYAREA: return "defend";
	case LTG_GETFLAG: return "get flag";
	case LTG_RUSHBASE: return "rush base";
	case LTG_RETURNFLAG: return "return flag";
	case LTG_CAMP: case LTG_CAMPORDER: return "camp";
	case LTG_PATROL: return "patrol";
	case LTG_KILL: return "hunt";
	case LTG_ATTACKENEMYBASE: return "attack base";
	}
	return "roam";
}

/* what the bot does instead of the task right now, or "": an arm-up, a fight, a nearby item, a roamer's item */
static void IGS_Doing(bot_state_t *bs, char *out, int size)
{
	char item[48];

	*out = 0;
	if (IG_CarrierDash(bs)) { Q_strncpyz(out, "capture dash", size); return; }	/* B3 stances (IG-57) */
	if (IG_GrabAndGo(bs)) { Q_strncpyz(out, "grab and go", size); return; }
	if (IG_FCLockState(bs)) { Q_strncpyz(out, IG_FCLockState(bs), size); return; }	/* (ig_fclock) */
	if (IG_QuadState(bs->client)) { Q_strncpyz(out, IG_QuadState(bs->client), size); return; }	/* (ig_quad) */
	if (IG_RedArmourState(bs->client) && (bs->ainode == AINode_Seek_LTG || bs->ainode == AINode_Battle_Retreat)) { Q_strncpyz(out, IG_RedArmourState(bs->client), size); return; }	/* (ig_raany) */
	if (BotCTFCarryingFlag(bs) && IG_HoldState(bs->client)) { Q_strncpyz(out, IG_HoldState(bs->client), size); return; }
	if (IG_GuardState(bs->client) && bs->ainode == AINode_Seek_LTG) { Q_strncpyz(out, IG_GuardState(bs->client), size); return; }
	if (IG_JobState(bs->client) && (bs->ainode == AINode_Seek_LTG || bs->ainode == AINode_Battle_Retreat)) { Q_strncpyz(out, IG_JobState(bs->client), size); return; }
	if (IG_ReturnState(bs->client) && (bs->ainode == AINode_Seek_LTG || bs->ainode == AINode_Battle_Retreat)) { Q_strncpyz(out, IG_ReturnState(bs->client), size); return; }
	if (IG_ArmStatus(bs, out, size)) return;
	if (bs->ainode == AINode_Battle_Fight) { Q_strncpyz(out, "fight", size); return; }
	if (bs->ainode == AINode_Battle_Chase) { Q_strncpyz(out, "chase", size); return; }
	if (bs->ainode == AINode_Battle_Retreat) { Q_strncpyz(out, "retreat", size); return; }
	if (bs->ainode == AINode_Battle_NBG || bs->ainode == AINode_Seek_NBG) {
		IGS_TopGoal(bs, item, sizeof(item));
		Com_sprintf(out, size, "%s: %s", bs->ainode == AINode_Battle_NBG ? "fight, item" : "nearby", item);
		return;
	}
	if (!BotCTFCarryingFlag(bs) && !bs->ltgtype) {
		IGS_TopGoal(bs, item, sizeof(item));
		if (item[0]) Com_sprintf(out, size, "item: %s", item);
	}
}

/* the chase line's first part, for the standstill watch (ai_ig_still.c) */
void IG_StatusText(bot_state_t *bs, char *out, int size)
{
	char doing[64];

	IGS_Doing(bs, doing, sizeof(doing));
	Com_sprintf(out, size, "%s%s%s%s", IGS_Role(bs), IGS_Task(bs), doing[0] ? " > " : "", doing);
}

void IG_BrainStatus(bot_state_t *bs)
{
	static char last[MAX_CLIENTS][128];
	static float sent[MAX_CLIENTS];
	char doing[64], line[128], cmd[160];
	const char *plan, *step;
	int c = bs->client;
	float now = FloatTime();

	if (c < 0 || c >= MAX_CLIENTS || !LibVarValue("ig_chasebrain", "0")) return;
	if (BotIsDead(bs)) Com_sprintf(line, sizeof(line), "%sdead", IGS_Role(bs));
	else {
		IGS_Doing(bs, doing, sizeof(doing));
		plan = IG_PlanStatus(c);
		step = IGS_Travel(IG_LastTravel(c));
		Com_sprintf(line, sizeof(line), "%s%s%s%s | %s | %s | %s %s", IGS_Role(bs), IGS_Task(bs), doing[0] ? " > " : "", doing,
					step[0] ? step : "-", plan ? plan : "stock",
					IG_ArmArmed(bs) ? "armed" : "unarmed", IGS_Weapon(bs->cur_ps.weapon));
	}
	if (now < sent[c]) sent[c] = -10;	/* the brain's clock restarts at each map: a stale stamp would mute the bot */
	if (!strcmp(line, last[c]) ? now - sent[c] < 5 : now - sent[c] < 0.2f) return;
	Q_strncpyz(last[c], line, sizeof(last[c]));
	sent[c] = now;
	Com_sprintf(cmd, sizeof(cmd), "ig_status \"%s\"", line);
	trap_EA_Command(c, cmd);
}

/* libvar ig_firelog 1: does a bot with an enemy in sight shoot? Counted per think while the bot has a visible
 * enemy player within 800 units, split by whether the bot's eye is under water and by its AI node; printed every
 * 60 s, cumulative for the map: `igfire <t> <water|dry> <node> thinks <n> fired <n> ahead <n> hold <n>` (ahead:
 * the enemy within 50 degrees of the view, the cone BotCheckAttack fires in; hold: B2's blaster hold). */
void IG_FireLog(bot_state_t *bs)
{
	static const char *nodes[5] = {"fight", "retreat", "fight-item", "chase", "other"};
	static int cnt[2][5][4], last[MAX_CLIENTS];
	static float printed;
	aas_entityinfo_t ent;
	vec3_t d, ang;
	int c = bs->client, w, n, fired, i, j;
	float now = FloatTime();

	if (c < 0 || c >= MAX_CLIENTS || !LibVarValue("ig_firelog", "0")) return;
	if (now < printed) { memset(cnt, 0, sizeof(cnt)); printed = 0; }
	fired = (bs->flags & BFL_ATTACKED) != last[c];
	last[c] = bs->flags & BFL_ATTACKED;
	if (!BotIsDead(bs) && bs->enemy >= 0 && bs->enemy < MAX_CLIENTS) {
		BotEntityInfo(bs->enemy, &ent);
		VectorSubtract(ent.origin, bs->origin, d);
		if (ent.valid && VectorLength(d) < 800 && BotEntityVisible(bs->entitynum, bs->eye, bs->viewangles, 360, bs->enemy) > 0) {
			w = (trap_AAS_PointContents(bs->eye) & (CONTENTS_WATER | CONTENTS_SLIME)) != 0;
			n = bs->ainode == AINode_Battle_Fight ? 0 : bs->ainode == AINode_Battle_Retreat ? 1 :
				bs->ainode == AINode_Battle_NBG ? 2 : bs->ainode == AINode_Battle_Chase ? 3 : 4;
			vectoangles(d, ang);
			cnt[w][n][0]++;
			cnt[w][n][1] += fired;
			cnt[w][n][2] += InFieldOfVision(bs->viewangles, 50, ang) != 0;
			cnt[w][n][3] += IG_ArmHoldFire(bs) != 0;
		}
	}
	if (now - printed < 60) return;
	printed = now;
	for (i = 0; i < 2; i++)
		for (j = 0; j < 5; j++)
			if (cnt[i][j][0])
				BotAI_Print(PRT_MESSAGE, "igfire %.0f %s %s thinks %d fired %d ahead %d hold %d\n", now, i ? "water" : "dry",
							nodes[j], cnt[i][j][0], cnt[i][j][1], cnt[i][j][2], cnt[i][j][3]);
}

/* libvar ig_carrylog 1: a flag carrier's place each think, whatever its AI node (ig_movedebug's lines cover the
 * seek node only) -- `igcarry <client> <t> <x y z> area <n> node <name> water <0|1> enemy <client|-1> pitch <p> at <enemy x y z>
 * near <nearest player> <distance>` */
/* the nearest other player (team-mate or enemy) and its distance */
static int IG_CarryNearest(bot_state_t *bs, float *dist)
{
	aas_entityinfo_t e;
	vec3_t d;
	int i, best = -1;
	float l;

	*dist = 9999;
	for (i = 0; i < MAX_CLIENTS; i++) {
		if (i == bs->client) continue;
		BotEntityInfo(i, &e);
		if (!e.valid || EntityIsDead(&e)) continue;
		VectorSubtract(e.origin, bs->origin, d);
		l = VectorLength(d);
		if (l < *dist) { *dist = l; best = i; }
	}
	return best;
}

void IG_CarryLog(bot_state_t *bs)
{
	const char *n;
	aas_entityinfo_t ei;
	vec3_t eo;
	float nd;
	bot_goal_t *own;
	int home;

	if (!LibVarValue("ig_carrylog", "0") || BotIsDead(bs) || !BotCTFCarryingFlag(bs)) return;
	n = bs->ainode == AINode_Battle_Fight ? "fight" : bs->ainode == AINode_Battle_Retreat ? "retreat" :
		bs->ainode == AINode_Battle_NBG ? "fight-item" : bs->ainode == AINode_Battle_Chase ? "chase" :
		bs->ainode == AINode_Seek_LTG ? "seek" : bs->ainode == AINode_Seek_NBG ? "nearby" : "other";
	VectorClear(eo);
	if (bs->enemy >= 0) { BotEntityInfo(bs->enemy, &ei); VectorCopy(ei.origin, eo); }
	own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : &ctf_blueflag;
	home = own->areanum ? trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, own->areanum, TFL_DEFAULT) : -1;
	BotAI_Print(PRT_MESSAGE, "igcarry %d %.1f %.0f %.0f %.0f area %d node %s water %d enemy %d pitch %.0f at %.0f %.0f %.0f near %d %.0f home %d ownflag %d\n",
				bs->client, FloatTime(), bs->origin[0], bs->origin[1], bs->origin[2], bs->areanum, n,
				(trap_AAS_PointContents(bs->eye) & CONTENTS_WATER) != 0, bs->enemy, bs->viewangles[PITCH],
				eo[0], eo[1], eo[2], IG_CarryNearest(bs, &nd), nd, home,
				BotTeam(bs) == TEAM_RED ? bs->redflagstatus : bs->blueflagstatus);
}

/* libvar ig_attacklog 1: a bot inside the enemy base -- within 4 s of route from their flag stand, their flag on it,
 * not carrying -- each think: `igattack <client> <t> <x y z> tt <route time to their flag> node <name> enemy <client|-1>
 * task <ltgtype> errand <kind>` (B3: get in and get out; how long attackers fight in the enemy flag room) */
void IG_AttackLog(bot_state_t *bs)
{
	bot_goal_t *theirs;
	igm_errand_t *e;
	const char *n;
	int tt;

	if (!LibVarValue("ig_attacklog", "0") || gametype != GT_CTF || BotIsDead(bs) || BotCTFCarryingFlag(bs)) return;
	if ((BotTeam(bs) == TEAM_RED ? bs->blueflagstatus : bs->redflagstatus) != 0) return;	/* their flag not home */
	theirs = BotTeam(bs) == TEAM_RED ? &ctf_blueflag : &ctf_redflag;
	if (!theirs->areanum) return;
	tt = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, theirs->areanum, TFL_DEFAULT);
	if (tt <= 0 || tt > 400) return;
	n = bs->ainode == AINode_Battle_Fight ? "fight" : bs->ainode == AINode_Battle_Retreat ? "retreat" :
		bs->ainode == AINode_Battle_NBG ? "fight-item" : bs->ainode == AINode_Battle_Chase ? "chase" :
		bs->ainode == AINode_Seek_LTG ? "seek" : bs->ainode == AINode_Seek_NBG ? "nearby" : "other";
	e = IG_MemErrand(bs->client);
	BotAI_Print(PRT_MESSAGE, "igattack %d %.1f %.0f %.0f %.0f tt %d node %s enemy %d task %d errand %d\n", bs->client, FloatTime(),
				bs->origin[0], bs->origin[1], bs->origin[2], tt, n, bs->enemy, bs->ltgtype, e ? e->kind : 0);
}
