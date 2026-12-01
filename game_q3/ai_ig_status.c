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

/* the standing task: the team's long-term goal, kept while the bot does something else */
static const char *IGS_Task(bot_state_t *bs)
{
	if (BotCTFCarryingFlag(bs)) return "carry flag";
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

void IG_BrainStatus(bot_state_t *bs)
{
	static char last[MAX_CLIENTS][128];
	static float sent[MAX_CLIENTS];
	char doing[64], line[128], cmd[160];
	const char *plan, *step;
	int c = bs->client;
	float now = FloatTime();

	if (c < 0 || c >= MAX_CLIENTS || !LibVarValue("ig_chasebrain", "0")) return;
	if (BotIsDead(bs)) Q_strncpyz(line, "dead", sizeof(line));
	else {
		IGS_Doing(bs, doing, sizeof(doing));
		plan = IG_PlanStatus(c);
		step = IGS_Travel(IG_LastTravel(c));
		Com_sprintf(line, sizeof(line), "%s%s%s | %s | %s | %s %s", IGS_Task(bs), doing[0] ? " > " : "", doing,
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
