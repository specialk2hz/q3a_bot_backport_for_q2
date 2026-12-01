/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_status.c -- ig_chasebrain (libvar, pushed from the game cvar ig_chasebrain): what a bot's brain
 * is doing, for a spectator chasing it (Billy, 2026-11-30: to see why a bot does what it does while watching).
 *
 * Every think, from BotAI: a short line -- the task, the route's step, the planner's move, the weapon --
 *   "re-arm: Rocket Launcher | lift | stock | unarmed Blaster"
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

static void IGS_Task(bot_state_t *bs, char *out, int size)
{
	char item[48];

	if (IG_ArmStatus(bs, out, size)) return;
	if (BotCTFCarryingFlag(bs)) { Q_strncpyz(out, "carry flag", size); return; }
	if (bs->ainode == AINode_Battle_Fight) { Q_strncpyz(out, "fight", size); return; }
	if (bs->ainode == AINode_Battle_Chase) { Q_strncpyz(out, "chase", size); return; }
	if (bs->ainode == AINode_Battle_Retreat) { Q_strncpyz(out, "retreat", size); return; }
	if (bs->ainode == AINode_Battle_NBG || bs->ainode == AINode_Seek_NBG) {
		IGS_TopGoal(bs, item, sizeof(item));
		Com_sprintf(out, size, "%s: %s", bs->ainode == AINode_Battle_NBG ? "fight, item" : "nearby", item);
		return;
	}
	switch (bs->ltgtype) {
	case LTG_TEAMHELP: Q_strncpyz(out, "help mate", size); return;
	case LTG_TEAMACCOMPANY: Q_strncpyz(out, "escort", size); return;
	case LTG_DEFENDKEYAREA: Q_strncpyz(out, "defend", size); return;
	case LTG_GETFLAG: Q_strncpyz(out, "get flag", size); return;
	case LTG_RUSHBASE: Q_strncpyz(out, "rush base", size); return;
	case LTG_RETURNFLAG: Q_strncpyz(out, "return flag", size); return;
	case LTG_CAMP: case LTG_CAMPORDER: Q_strncpyz(out, "camp", size); return;
	case LTG_PATROL: Q_strncpyz(out, "patrol", size); return;
	case LTG_KILL: Q_strncpyz(out, "hunt", size); return;
	case LTG_ATTACKENEMYBASE: Q_strncpyz(out, "attack base", size); return;
	}
	IGS_TopGoal(bs, item, sizeof(item));
	Com_sprintf(out, size, item[0] ? "item: %s" : "roam", item);
}

void IG_BrainStatus(bot_state_t *bs)
{
	static char last[MAX_CLIENTS][128];
	static float sent[MAX_CLIENTS];
	char task[64], line[128], cmd[160];
	const char *plan, *step;
	int c = bs->client;
	float now = FloatTime();

	if (c < 0 || c >= MAX_CLIENTS || !LibVarValue("ig_chasebrain", "0")) return;
	if (BotIsDead(bs)) Q_strncpyz(line, "dead", sizeof(line));
	else {
		IGS_Task(bs, task, sizeof(task));
		plan = IG_PlanStatus(c);
		step = IGS_Travel(IG_LastTravel(c));
		Com_sprintf(line, sizeof(line), "%s | %s | %s | %s %s", task, step[0] ? step : "-", plan ? plan : "stock",
					IG_ArmArmed(bs) ? "armed" : "unarmed", IGS_Weapon(bs->cur_ps.weapon));
	}
	if (now < sent[c]) sent[c] = -10;	/* the brain's clock restarts at each map: a stale stamp would mute the bot */
	if (!strcmp(line, last[c]) ? now - sent[c] < 5 : now - sent[c] < 0.2f) return;
	Q_strncpyz(last[c], line, sizeof(last[c]));
	sent[c] = now;
	Com_sprintf(cmd, sizeof(cmd), "ig_status \"%s\"", line);
	trap_EA_Command(c, cmd);
}
