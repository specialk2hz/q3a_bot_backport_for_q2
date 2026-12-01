/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_carrier.c -- the flag carrier's stances (B3 of the CTF Bot Ideas doc; the 2026-12-01 design with
 * Billy: a fight is an interruption like an errand, and each task says what the bot does about enemies and items).
 *
 * The capture dash (libvar ig_dash): starts when the bot carries their flag, our flag is on its stand, and our stand
 * is within ig_dashtime (5) s of route or the bot is in our base (IG_InOurBase); the fastest line home, enemies
 * ignored (no retreat node, no turning to shoot), no item detours, no odds limit. Ends on the capture, on death,
 * or when our flag is taken mid-dash (the carrier is escaping again). */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_ig.h"
#include "ai_ig_mem.h"

int IG_CarrierDash(bot_state_t *bs)
{
	bot_goal_t *own;
	int tt;

	if (gametype != GT_CTF || !LibVarValue("ig_dash", "0") || !BotCTFCarryingFlag(bs)) return 0;
	if ((BotTeam(bs) == TEAM_RED ? bs->redflagstatus : bs->blueflagstatus) != 0) return 0;	/* our flag not home */
	own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : &ctf_blueflag;
	if (!own->areanum) return 0;
	tt = trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, own->areanum, TFL_DEFAULT);
	return (tt > 0 && tt <= LibVarValue("ig_dashtime", "5") * 100) || IG_InOurBase(bs, bs->origin);
}
