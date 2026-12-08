/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_still.c -- the standstill watch (diagnostic, libvar ig_stilllog, off; Billy, 2026-12-06: two bots
 * stuck in q2ctf1's red base, gone before anything logged where). A living bot that has moved less than ig_stillrange
 * (32) units in ig_stilltime (3) s logs where it is, its AI node, task, goal, enemy and how long the movement has been
 * blocked -- `igstill`, again every ig_stilltime while it stays. Part of the oddity check (IG-72). ig_fctrace 1: each
 * carrier's way home every 0.5 s (`igfc`, IG-73). */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_dmnet.h"
#include "ai_ig.h"

int AAS_AreaRouteToGoalArea(int areanum, vec3_t origin, int goalareanum, int travelflags, int *traveltime, int *reachnum);
void AAS_ReachabilityFromNum(int num, struct aas_reachability_s *reach);

static struct { vec3_t at; float since, logged; int ok; bot_goal_t goal; float goaltime; } igst[MAX_CLIENTS];

/* AINode_Seek_LTG: the long-term goal it got (or none) */
int IG_StillGoal(bot_state_t *bs, int ok, bot_goal_t *goal)
{
	int c = bs->client;

	if (c >= 0 && c < MAX_CLIENTS) {
		igst[c].ok = ok;
		if (ok) igst[c].goal = *goal;
		igst[c].goaltime = FloatTime();
	}
	return ok;
}

static const char *IGST_Node(bot_state_t *bs)
{
	return bs->ainode == AINode_Seek_LTG ? "seek" : bs->ainode == AINode_Seek_NBG ? "nearby" : bs->ainode == AINode_Battle_Retreat ? "retreat" :
		bs->ainode == AINode_Battle_Fight ? "fight" : bs->ainode == AINode_Battle_NBG ? "fight-item" : bs->ainode == AINode_Battle_Chase ? "chase" :
		bs->ainode == AINode_Seek_ActivateEntity ? "activate" : bs->ainode == AINode_Stand ? "stand" : "other";
}

void IG_StillWatch(bot_state_t *bs)
{
	int c = bs->client;
	float now = FloatTime(), t = LibVarValue("ig_stilltime", "3");
	char name[32];
	bot_goal_t goal;

	if (c < 0 || c >= MAX_CLIENTS) return;
	if (LibVarValue("ig_fctrace", "0") && BotCTFCarryingFlag(bs) && !BotIsDead(bs)) {	/* the carrier's way home, every 0.5 s */
		static float last[MAX_CLIENTS];
		if (now - last[c] >= 0.5f || now < last[c]) {
			char status[160];
			bot_goal_t *own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : &ctf_blueflag;
			int tth = own->areanum > 0 && bs->areanum > 0 ? trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, own->areanum, bs->tfl) : -1;
			last[c] = now;
			bot_goal_t top;
			memset(&top, 0, sizeof(top));
			trap_BotGetTopGoal(bs->gs, &top);
			IG_StatusText(bs, status, sizeof(status));
			BotAI_Print(PRT_MESSAGE, "igfc %d %.1f at %.0f %.0f %.0f home %d goal %.0f %.0f %.0f node %s ourflag %d ltg %d away %.1f teamgoal %.0f %.0f alt %d top %.0f %.0f %.0f tt %d | %s\n", c, now,
				bs->origin[0], bs->origin[1], bs->origin[2], tth, igst[c].goal.origin[0], igst[c].goal.origin[1], igst[c].goal.origin[2],
				IGST_Node(bs), BotTeam(bs) == TEAM_RED ? bs->redflagstatus : bs->blueflagstatus, bs->ltgtype,
				bs->rushbaseaway_time > now ? bs->rushbaseaway_time - now : 0, bs->teamgoal.origin[0], bs->teamgoal.origin[1], bs->altroutegoal.areanum, top.origin[0], top.origin[1], top.origin[2],
				top.areanum > 0 && bs->areanum > 0 ? trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, top.areanum, bs->tfl) : -1, status);
			{	/* B6: the mates with it -- igesc <carrier> <t> <n>: client(role,job,dist,seen) within ig_escortnear (800) units */
				extern bot_state_t *botstates[MAX_CLIENTS];
				char line[256] = "";
				int i, n = 0;
				float near = LibVarValue("ig_escortnear", "800");
				for (i = 0; i < MAX_CLIENTS; i++) {
					bot_state_t *m = botstates[i];
					bsp_trace_t tr;
					float d;
					if (i == c || !m || !m->inuse || BotIsDead(m) || BotTeam(m) != BotTeam(bs)) continue;
					d = Distance(m->origin, bs->origin);
					if (d > near) continue;
					BotAI_Trace(&tr, m->eye, NULL, NULL, bs->eye, i, CONTENTS_SOLID);
					n++;
					Q_strcat(line, sizeof(line), va(" %d(%d,%d,%.0f,%d)", i, IG_Role(i), IG_Job(i), d, tr.fraction >= 1));
				}
				BotAI_Print(PRT_MESSAGE, "igesc %d %.1f %d%s\n", c, now, n, line);
			}
		}
	}
	if (!LibVarValue("ig_stilllog", "0")) return;
	if (BotIsDead(bs) || now < igst[c].since || Distance(bs->origin, igst[c].at) > LibVarValue("ig_stillrange", "32")) {
		VectorCopy(bs->origin, igst[c].at);
		igst[c].since = now;
		igst[c].logged = 0;
		return;
	}
	if (now - igst[c].since < t || now - igst[c].logged < t) return;
	igst[c].logged = now;
	ClientName(c, name, sizeof(name));
	{
		char status[160];
		int tt;
		goal = igst[c].goal;
		if (!igst[c].ok || now - igst[c].goaltime > 1) memset(&goal, 0, sizeof(goal));	/* none, or not from the seek node */
		tt = goal.areanum > 0 && bs->areanum > 0 ? trap_AAS_AreaTravelTimeToGoalArea(bs->areanum, bs->origin, goal.areanum, bs->tfl) : -1;
		IG_StatusText(bs, status, sizeof(status));
		if (goal.areanum > 0 && bs->areanum > 0) {	/* the route's next moves */
			int a = bs->areanum, k, rtt, rn; vec3_t o; char mv[160] = ""; aas_reachability_t rr;
			VectorCopy(bs->origin, o);
			for (k = 0; k < 3 && a > 0 && a != goal.areanum; k++) {
				if (!AAS_AreaRouteToGoalArea(a, o, goal.areanum, bs->tfl, &rtt, &rn) || !rn) break;
				AAS_ReachabilityFromNum(rn, &rr);
				Q_strcat(mv, sizeof(mv), va(" %d:%d(%.0f %.0f %.0f)->(%.0f %.0f %.0f)", rr.traveltype & TRAVELTYPE_MASK, rn, rr.start[0], rr.start[1], rr.start[2], rr.end[0], rr.end[1], rr.end[2]));
				if (k == 0) {	/* what lies between the bot and the first move's start */
					bsp_trace_t tr; vec3_t mins = {-16, -16, -24}, maxs = {16, 16, 32};
					BotAI_Trace(&tr, bs->origin, mins, maxs, rr.start, bs->client, MASK_SOLID | CONTENTS_PLAYERCLIP);
					Q_strcat(mv, sizeof(mv), va(" [trace %.2f end %.0f %.0f %.0f normal %.1f %.1f %.1f startsolid %d swim %d]", tr.fraction, tr.endpos[0], tr.endpos[1], tr.endpos[2],
						tr.plane.normal[0], tr.plane.normal[1], tr.plane.normal[2], tr.startsolid, trap_AAS_Swimming(bs->origin)));
				}
				VectorCopy(rr.end, o); a = rr.areanum;
			}
			BotAI_Print(PRT_MESSAGE, "igstillroute %d%s\n", c, mv);
		}
		BotAI_Print(PRT_MESSAGE, "igstill %d %.1f %s at %.0f %.0f %.0f area %d for %.0f s node %s ltg %d goal %.0f %.0f %.0f area %d tt %d enemy %d blocked %.1f s vel %.0f | %s\n",
			c, now, name, bs->origin[0], bs->origin[1], bs->origin[2], bs->areanum, now - igst[c].since, IGST_Node(bs), bs->ltgtype,
			goal.origin[0], goal.origin[1], goal.origin[2], goal.areanum, tt, bs->enemy, now - bs->notblocked_time, VectorLength(bs->cur_ps.velocity), status);
	}
}
