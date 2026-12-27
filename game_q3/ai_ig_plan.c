/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* ai_ig_plan.c -- the movement planner (IG-40, libvar ig_plan).
 *
 * One decision a think instead of a controller per trick. From the bot's
 * state now, a handful of OPTIONS -- run the route, strafe-hop, slingshot to
 * one of a few anchors along the route, hold or let go of the hook out -- are
 * each flown for PLAN_THINKS thinks in Quake II's own movement
 * (ai_ig_pmove.c, which matches the game to a unit or two), and SCORED by
 * where they leave the bot:
 *
 *   cost = time flown + the navigation's travel time from there to the goal
 *          - a bonus for speed carried along the route (it saves time later)
 *          + a penalty for hitting a wall fast
 *   lava or slime touched, or no route from where it ends (a pit): out.
 *
 * The bot does the first think of an option picked among those within
 * PLAN_MARGIN of the best -- by chance, a hook option weighted by the bot's
 * hook affinity -- and plans again next think. So a trick is chosen where it
 * pays, varies in how it is done, and never flies into lava it could see.
 *
 * Execution goes through the same input function the simulation uses
 * (IGX_Input), so what was scored is what is sent. Hooks are aimed by a
 * flick (the view snaps to the anchor) and fired on the next think: the game
 * fires along the view of the last usercmd.
 *
 * The planner steps back (returns 0, the stock route movement stands) when
 * the route is doing something it does not plan -- a ladder, a lift, a climb
 * route, a jump pad, swimming -- and nothing of its own is under way.
 */
#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_ig.h"
#include "ai_dmnet.h"	/* the AI node names, for ig_plandebug 9 */
#include "chars.h"
#include "inv.h"				/* INVENTORY_HEALTH: the fall price */
#include "../botlib/be_ig_hook.h"

int AAS_Swimming(vec3_t origin);
int AAS_AreaRouteToGoalArea(int areanum, vec3_t origin, int goalareanum, int travelflags, int *traveltime, int *reachnum);
void AAS_ReachabilityFromNum(int num, struct aas_reachability_s *reach);
int AAS_AreaTravelTimeToGoalArea(int areanum, vec3_t origin, int goalareanum, int travelflags);
int AAS_PointAreaNum(vec3_t point);
int AAS_AreaLadder(int areanum);	/* be_aas_reach.c */
int AAS_PointContents(vec3_t point);
float LibVarValue(const char *var_name, const char *value);
void EA_IGMove(int client, vec3_t dir, float speed, int jump, int crouch);
bot_goal_t *IG_PadDrillGoal(int client);	/* IG-43, be_ai_move.c */
void IG_PadDrillNoteTop(int client);

#define PLAN_THINKS		12		/* 1.2 s ahead */
#define PLAN_MARGIN		0.06f	/* options this close to the best are all fair picks (s) */
#define PLAN_KEEP		0.04f	/* the option under way gets this much benefit of the doubt (s) */
#define PLAN_COMMIT		0.25f	/* a flick is a promise: its fire, next think, unless that turned bad (s) */
#define PLAN_SPEEDBONUS	0.35f	/* s saved per 300 u/s carried along the route beyond running speed */
/* A hook has a price: a seasoned player does not hook for a 2% gain. In
 * seconds, scaled by the bot's hook affinity (a grapple lover pays less):
 * libvar ig_planhookcost (s at the middle affinity, 0.55). */
#define PLAN_COAST		15		/* up to 1.5 s more, running the route, until the extra speed is spent */
#define PLAN_MAXANCH	36	/* IG-47: + 18 lip anchors (floor, ceiling) before a momentum jump */
#define PLAN_MAXOPT		48	/* IG-47: room for the lip anchors' slingshots */

enum { PO_RUN, PO_HOP, PO_SLING, PO_FIRE, PO_HOLD, PO_LETGO, PO_LETGOHOP, PO_HOLDHOP, PO_LANDHOP };
static const char *po_names[] = { "run", "hop", "sling", "fire", "hold", "letgo", "letgohop", "holdhop", "landhop" };

typedef struct {
	int		kind;
	int		hop;		/* strafe-hop chain for the whole run */
	int		jump0;		/* jump on the first think */
	int		anchor;		/* flick onto anchors[anchor] on the first think; -1 none */
	int		fire;		/* think to fire at; -1 none */
	int		relafter;	/* let go this many thinks after the hook bites; 0 keep it */
	int		letgo;		/* let go on the first think */
	int		wallhit;	/* its simulation runs into a wall (200+ u/s lost) */
	int		landhop;	/* jump pressed coming down, so the landing jumps at once -- once, then run */
	float	hookmul;	/* the hook price times this: by the anchor's class */
	float	cost;
	int		ok;
	vec3_t	at[3];	/* ig_planoutcheck: where its simulation has the bot 0.5, 1.0, 1.5 s on */
	vec3_t	atvel[3];
	int		athook[3];	/* and its hook then (0 none, 1 flying, 2+ pulling) */
	int		nat;
	float	falldmg;	/* the fall damage its simulation takes */
	float	pen;		/* its penalties: hook price, walls, the floor pull, falls (s) */
	int		holdland;	/* a grapple-down: held through the landing, let go once down (Billy's three, 2026-11-29) */
	int		lead;		/* ig_plandropland: off toward the anchor (a floor spot) until the fire, aimed at it then */
	float	simtime;	/* ig_plandebug 7: its flown time, */
	int		endtt;		/* the route's time from its end, */
	vec3_t	endorg;		/* and where it ends */
} igopt_t;

typedef struct {
	bot_state_t	*bs;
	int			goalarea, tfl, jumpland, canfire;
	vec3_t		goalorg;
	vec3_t		anchors[PLAN_MAXANCH];
	vec3_t		anchorview[PLAN_MAXANCH];	/* pitch, yaw from the eye now */
	int			anchorclass[PLAN_MAXANCH];	/* IGA_SLING, IGA_UP, IGA_SIDE */
	int			anchorline[PLAN_MAXANCH];	/* (ig_plandebug 2: the source line that tried it) */
	int			anchorlip[PLAN_MAXANCH];	/* IG-47: a lip anchor short of a momentum jump's edge */
	float		anchornz[PLAN_MAXANCH];		/* the surface's normal z: > 0.7 floor */
	bot_goal_t	*goal;
	int			numanchors;
	vec3_t		lastview;					/* the view the game holds now (last usercmd) */
	int			hook;						/* own hook now: 0, 1 flying, 2 still */
	float		hookcost;					/* the price of firing a hook, s */
	float		flow;						/* s per 300 u/s of average speed kept (ig_planflow) */
	float		pullfloor;					/* s per 50 ms pulled along the floor (ig_planpullfloor) */
	float		strafeskill;				/* IG_StrafeSkill: the share of a strafe's most speed */
	int			released, reljumps;			/* in a simulation: the hook let go, and the jumps made by then */
	int			slinghop;					/* slingshots are flown with Billy's finish (ig_planslinghop) */
	vec3_t		hookpos, hookdir;
	int			haslook;					/* IGX_LookAhead found a point to curve toward */
	int			hasjump;					/* IG-47: a momentum jump ahead on the route (IGX_LookAhead) */
	vec3_t		jumpfrom, jumpdir;			/* its take-off and its direction (level, unit) */
	int			nearonly;					/* IGX_AnchorTry: only anchors short of the jump's edge */
	vec3_t		jumpto;						/* the jump's landing */
	int			hasroutet;					/* the route past the landing: its farthest point in a straight line */
	vec3_t		routet;
	int			climbrn;					/* IG-40 climbs: a grapple route ahead the planner climbs itself */
	int			nclimb;
	vec3_t		climbanch[3];				/* its anchors (bspc's, the climb table's frame and floor) */
	float		turnahead;					/* the route's turn within a hop's reach, degrees */
	vec3_t		look, lookfrom;
	int			hookonly;					/* water or a ladder: only route hooks against the stock swim or climb (ig_planwater) */
	int			dropseq;					/* in the air after a drop's hook: the next hook keeps the drop's reach */
	int			fallcheck;					/* falling: a drop mode if the fall lands 150+ below (IGX_DropAhead) */
} igx_t;

static struct {
	int		active;			/* something of ours under way: a hop, a sling, our hook */
	int		kind, anchorset, anchorline;
	vec3_t	anchor, flickview;
	float	flicktime;
	int		hookout;		/* we fired the hook that is out */
	int		anchorclass;	/* the flicked anchor's class */
	int		landhop;		/* a landing hop decided: jump held coming down until it lands */
	int		padfired;		/* IG-40 pad top: this pad flight has had its slingshot */
	float	hookstill;		/* our hook pulling but the bot still since then (0: moving) */
	int		flickhold, holdland;	/* the flicked anchor is a grapple-down's; the hook out is one (held until down) */
	int		dropseq;		/* a drop's hook fired, not yet down: its follow-up hooks keep the drop's reach */
	int		dropceil, dropdice;	/* this drop: the ceiling fancied; the dice rolled for it */
	int		fightside;		/* the strafe side in a fight's air time, swapped every think */
	float	anchornz;
	vec3_t	firedir;		/* ...along this: the flight a flying hook keeps */
	int		chain;
	float	lastlog;
	float	picktime;	/* ig_chasebrain: when the planner last moved the bot (IG_PlanStatus) */
	float	steered;	/* the think the planner set the input itself */
	float	viewset;	/* the think the planner set the view (a flick, or holding one) */
	/* this think's decision: the AI may run two nodes in one think (a node
	 * switch), and each calls the planner -- the second gets the first's */
	float	decided;
	int		ret, setmove, jump;
	vec3_t	wish, view;
	/* IG-47: the last momentum jump seen ahead, kept through its flight */
	float	firetime;		/* our hook's fire, for the commit to it (ig_planhookcommit) */
	float	jumpuntil;
	vec3_t	jumpfrom, jumpdir, jumpto;
	bot_goal_t	goal;		/* the goal of its last plan: a climb in a fight goes on toward it */
	float	goaltime;
	/* ig_planoutcheck: a fired hook's predicted path, checked as it happens */
	float	chk0; int chkn, chkdone, chkkind, chklip, chkcls, chkhook[3]; vec3_t chkat[3], chkvel[3], chkfrom;
} igp_state[MAX_CLIENTS];

/* ------------------------------------------------------------ diagnostics */

static char  igp_node[MAX_CLIENTS][24];
static float igp_lastplan[MAX_CLIENTS];
static float igpf_until[MAX_CLIENTS];	/* pad flights in fights (IG_PlanPadFightFlight) */
static float igpc_since[MAX_CLIENTS];	/* IG-48 climbs: the stretch's start */

/* A new map: the brain's clock (FloatTime) starts again, and a time kept from
 * the map before lies in the future. `decided` did the damage -- "decided this
 * think already" held for the whole next map, so the planner replayed one old
 * decision and its bots barely strafe-jumped after the first map change
 * (27914, 2026-11-29: q2ctf1 12.7% of the time over 400 u/s, the maps after it
 * 0.2-2.3%). The other planner times go with it. ai_ig_sling.c's own state has
 * had this guard all along. */
static void IGX_NewMapCheck(int c)
{
	float now = FloatTime();

	if (igp_state[c].decided > now + 1 || igp_state[c].viewset > now + 1 || igp_state[c].steered > now + 1 ||
		igp_state[c].firetime > now + 1 || igp_state[c].goaltime > now + 1 || igp_state[c].flicktime > now + 1 ||
		igp_state[c].chk0 > now + 1 || igp_lastplan[c] > now + 1) {
		Com_Memset(&igp_state[c], 0, sizeof(igp_state[c]));
		igp_lastplan[c] = 0;
		igpf_until[c] = 0;
		igpc_since[c] = 0;
	}
}

/* From BotRecordNodeSwitch: the AI node the bot is in now. */
void IG_PlanNode(int c, const char *node)
{
	if (c >= 0 && c < MAX_CLIENTS) Q_strncpyz(igp_node[c], node, sizeof(igp_node[c]));
}

/* True when the planner set the view this think: the adapter's roaming-view
 * clamp (be_interface_q2.c) must not turn a flick off its anchor -- it did,
 * and 64% of the planner's hooks flew past what they were aimed at. */
int IG_PlanViewSet(int c)
{
	return c >= 0 && c < MAX_CLIENTS && IG_PlanOn() && FloatTime() - igp_state[c].viewset < 0.001f;
}

/* Every think (be_interface_q2.c), ig_plandebug 2: what the planner saw. */
void IG_PlanTick(bot_state_t *bs)
{
	int c = bs->client, hs;
	vec3_t eye, hp;
	static int ltg_last[MAX_CLIENTS], ltg_flag[MAX_CLIENTS];

	if (c >= 0 && c < MAX_CLIENTS) IGX_NewMapCheck(c);

	/* ig_ltglog 1: each change of the bot's long-term goal type (LTG_* in
	 * ai_main.h: 0 none/items, 1 help, 2 accompany, 3 defend, 4 get flag,
	 * 5 rush base, 6 return flag, 7 camp, 9 patrol, 10 item, 11 kill) and of
	 * whether it carries a flag, to see roles flip-flop (CTF-PLAN.md) */
	if (c >= 0 && c < MAX_CLIENTS && trap_Cvar_VariableIntegerValue("ig_ltglog")) {
		int carry = BotCTFCarryingFlag(bs);
		if (bs->ltgtype != ltg_last[c] || carry != ltg_flag[c])
			BotAI_Print(PRT_MESSAGE, "igltg %d t %.1f from %d to %d flag %d at %.0f %.0f %.0f node %s\n", c, FloatTime(), ltg_last[c], bs->ltgtype,
						carry, bs->origin[0], bs->origin[1], bs->origin[2], igp_node[c]);
		ltg_last[c] = bs->ltgtype;
		ltg_flag[c] = carry;
	}

	if (c >= 0 && c < MAX_CLIENTS && igp_state[c].chkn > igp_state[c].chkdone &&
		FloatTime() - igp_state[c].chk0 >= 0.5f * (igp_state[c].chkdone + 1) - 0.025f) {
		int k2 = igp_state[c].chkdone++, rh;
		vec3_t reye, rhp;
		float *pa = igp_state[c].chkat[k2], *pv = igp_state[c].chkvel[k2], *ra = bs->cur_ps.origin, *rv = bs->cur_ps.velocity;
		VectorCopy(bs->cur_ps.origin, reye); reye[2] += bs->cur_ps.viewheight;
		rh = IG_OwnHook(reye, VectorLength(bs->cur_ps.velocity), rhp);
		BotAI_Print(PRT_MESSAGE, "igpout %d t %.1f err %.0f pred %.0f %.0f %.0f v %.0f real %.0f %.0f %.0f v %.0f from %.0f %.0f %.0f lip %d cls %d hook %d %d vz %.0f %.0f\n", c, 0.5f * (k2 + 1),
			sqrt((pa[0] - ra[0]) * (pa[0] - ra[0]) + (pa[1] - ra[1]) * (pa[1] - ra[1]) + (pa[2] - ra[2]) * (pa[2] - ra[2])),
			pa[0], pa[1], pa[2], sqrt(pv[0] * pv[0] + pv[1] * pv[1]), ra[0], ra[1], ra[2], sqrt(rv[0] * rv[0] + rv[1] * rv[1]),
			igp_state[c].chkfrom[0], igp_state[c].chkfrom[1], igp_state[c].chkfrom[2], igp_state[c].chklip, igp_state[c].chkcls,
			igp_state[c].chkhook[k2], rh, pv[2], rv[2]);
	}
	if (c < 0 || c >= MAX_CLIENTS || trap_Cvar_VariableIntegerValue("ig_plandebug") != 2) return;
	VectorCopy(bs->cur_ps.origin, eye);
	eye[2] += bs->cur_ps.viewheight;
	hs = IG_OwnHook(eye, VectorLength(bs->cur_ps.velocity), hp);
	BotAI_Print(PRT_MESSAGE, "igpl %d hook %d ours %d planned %.1f node %s at %.0f %.0f %.0f v %.0f\n", c, hs,
				igp_state[c].hookout, FloatTime() - igp_lastplan[c], igp_node[c],
				bs->cur_ps.origin[0], bs->cur_ps.origin[1], bs->cur_ps.origin[2], VectorLength(bs->cur_ps.velocity));
}

/* ---------------------------------------------------------------- route */

int IG_FastJumpTfl(int client, const vec3_t vel);	/* be_ig_jump.c, IG-47 */
int IG_FastJumpAllowed(int client);	/* be_ig_jump.c, IG-47: this bot's roll */

/* The route's way from org. *special: the route's next step there is one
 * the simulation does not model -- a gap jump, a barrier jump, a ladder, a
 * lift, a climb, a pad, a teleporter: the stock movement takes those, and a
 * simulated run would walk off the gap's edge (brutalo, q2rdm4: upper level
 * time fell 4-7 points while it did). */
static float IGX_HSpeed(bot_state_t *bs);
static int IGX_RouteDirS(igx_t *x, const vec3_t org, int area, vec3_t dir, int *special)
{
	int tt, rn, tv;
	aas_reachability_t r;
	vec3_t t, o;

	if (special) *special = 0;
	if (!area) return 0;
	VectorCopy(org, o);
	/* the look-ahead point (IGX_LookAhead), until it is reached or passed */
	if (x->haslook) {
		vec3_t a, b;

		VectorSubtract(x->look, o, a);
		VectorSubtract(x->look, x->lookfrom, b);
		a[2] = b[2] = 0;
		if (DotProduct(a, b) > 0 && VectorLength(a) > 64) {
			VectorCopy(a, dir);
			return VectorNormalize(dir) > 1;
		}
	}
	if (area == x->goalarea) {
		VectorCopy(x->goalorg, t);
	} else {
		if (!AAS_AreaRouteToGoalArea(area, o, x->goalarea, x->tfl, &tt, &rn) || !rn) return 0;
		AAS_ReachabilityFromNum(rn, &r);
		tv = r.traveltype & TRAVELTYPE_MASK;
		if (special && tv != TRAVEL_WALK && tv != TRAVEL_WALKOFFLEDGE && tv != TRAVEL_STRAFEJUMP &&
			!(tv == TRAVEL_GRAPPLEHOOK && x->climbrn)) *special = 1;	/* IG-47: momentum jumps are flown by the sim; IG-40: so are the planner's climbs */
		VectorCopy(r.start, t);
		/* at the reachability's start already: head across it. A momentum jump
		 * (IG-47) heads for its landing at once: the sim flies it from wherever
		 * the run reaches the edge, and steering at the take-off first ran
		 * q2rdm11's walkway-end bots into the pillar beside the gap */
		if (tv == TRAVEL_STRAFEJUMP ||
			(r.start[0] - o[0]) * (r.start[0] - o[0]) + (r.start[1] - o[1]) * (r.start[1] - o[1]) < 40 * 40)
			VectorCopy(r.end, t);
	}
	VectorSubtract(t, o, dir);
	dir[2] = 0;
	return VectorNormalize(dir) > 1;
}

static int IGX_RouteDir(igx_t *x, const vec3_t org, int area, vec3_t dir)
{
	return IGX_RouteDirS(x, org, area, dir, NULL);
}

/* Curving through turns (Billy, watching roaming bots: bots ran into walls at corners instead of curving round them). The route's way was
 * the next step's start -- a corner -- until within 40 units of it. Once a
 * think: walk the route on up to ig_planlookdist (500) units through plain
 * walking steps, and take the farthest point reached in a straight line: the
 * body clears (a trace raised a step's height) and there is floor under the
 * line, no lava or slime. The decision and the simulation steer at it until it
 * is reached or passed (IGX_RouteDirS). ig_planlook 0: the old way. */
static int IGX_LineClear(bot_state_t *bs, const vec3_t a, const vec3_t b)
{
	vec3_t mins = {-16, -16, -6}, maxs = {16, 16, 32}, p, q, d;
	bsp_trace_t tr;
	float len, f;

	if (fabs(b[2] - a[2]) > 64) return 0;
	BotAI_Trace(&tr, (float *) a, mins, maxs, (float *) b, bs->entitynum, CONTENTS_SOLID | CONTENTS_PLAYERCLIP);
	if (tr.startsolid || tr.fraction < 1) return 0;
	VectorSubtract(b, a, d);
	len = VectorLength(d);
	for (f = 48; f < len; f += 48) {
		VectorMA(a, f / len, d, p);
		VectorCopy(p, q);
		q[2] -= 24 + 64;
		BotAI_Trace(&tr, p, NULL, NULL, q, bs->entitynum, CONTENTS_SOLID | CONTENTS_PLAYERCLIP | CONTENTS_LAVA | CONTENTS_SLIME);
		if (tr.fraction >= 1 || (tr.contents & (CONTENTS_LAVA | CONTENTS_SLIME))) return 0;
	}
	return 1;
}

/* IG-47: a momentum jump seen ahead stays in force until the bot is down on
 * the far side (1.5 s at most), so no hook past its edge mid-flight either */
/* IG-47, Billy (2026-11-28): the lip slingshot should get the bot along its route faster -- the line the lip slingshot aims along: the route
 * on from the jump's landing, its farthest straight point (on ztn2dm3 it lands
 * the bots centred with the doorway into the next room). */
static void IGX_RouteOn(igx_t *x)
{
	x->hasroutet = 0;
	if (!x->hasjump) return;
	{	/* Billy: the lip slingshot should get the bot along its route faster -- the route on from the landing: the farthest of its next
		 * points (within 700 units) in a clear line from the landing */
		vec3_t o, pt, la, lb;
		int ar = AAS_PointAreaNum(x->jumpto), k, tt, rn;
		float dist = 0;
		aas_reachability_t r;
		VectorCopy(x->jumpto, o);
		if (!ar) { VectorCopy(x->jumpto, pt); pt[2] += 16; ar = AAS_PointAreaNum(pt); }
		for (k = 0; k < 8 && ar && ar != x->goalarea && dist < 700; k++) {
			if (!AAS_AreaRouteToGoalArea(ar, o, x->goalarea, x->tfl, &tt, &rn) || !rn) break;
			AAS_ReachabilityFromNum(rn, &r);
			if ((r.traveltype & TRAVELTYPE_MASK) != TRAVEL_WALK) break;
			dist += Distance(o, r.end);
			VectorCopy(x->jumpto, la); la[2] += 18;
			VectorCopy(r.end, lb); lb[2] += 18;
			if (Distance(x->jumpto, r.end) > 96 && IGX_LineClear(x->bs, la, lb)) { VectorCopy(r.end, x->routet); x->hasroutet = 1; }
			VectorCopy(r.end, o);
			ar = r.areanum;
		}
	}
}

static void IGX_JumpKeep(igx_t *x)
{
	int c = x->bs->client;
	if (c < 0 || c >= MAX_CLIENTS) return;
	if (x->hasjump) {
		igp_state[c].jumpuntil = FloatTime() + 1.5f;
		VectorCopy(x->jumpfrom, igp_state[c].jumpfrom);
		VectorCopy(x->jumpdir, igp_state[c].jumpdir);
		VectorCopy(x->jumpto, igp_state[c].jumpto);
	} else if (FloatTime() < igp_state[c].jumpuntil) {
		if (x->bs->cur_ps.groundEntityNum != ENTITYNUM_NONE) {
			vec3_t pa; VectorSubtract(x->bs->cur_ps.origin, igp_state[c].jumpfrom, pa); pa[2] = 0;
			if (DotProduct(pa, igp_state[c].jumpdir) > 32) { igp_state[c].jumpuntil = 0; return; }	/* down past the edge: done */
		}
		x->hasjump = 1;
		VectorCopy(igp_state[c].jumpfrom, x->jumpfrom);
		VectorCopy(igp_state[c].jumpdir, x->jumpdir);
		VectorCopy(igp_state[c].jumpto, x->jumpto);
	}
}

/* IG-40 climbs (libvar ig_planclimb; BOT-TRICKS T9). Billy: bots bots stop dead, then hook and get pulled, where a seasoned player keeps moving toward the anchor, and with a slow hook he
 * prefires. The stock grapple travel walks to the route's start, stops, aims,
 * fires (71% of climbs from a standstill); loosened it lost climbs (IG-32).
 * Here a grapple route within ig_planclimbdist (600) along the route is the
 * planner's: its anchors become slingshot targets, simulated from where the
 * bot is, moving, with the hook's own flight (a slow hook fires earlier) and
 * pull; replanning while hooked lets go when the sim says. The stock travel
 * stands down while the planner notes it (IG_PlanClimbOwns); after
 * ig_planclimbgive (3) s on one climb without firing, it is the stock's. */
static int igpc_rn[MAX_CLIENTS], igpc_fired[MAX_CLIENTS];
static void IGX_FindClimb(igx_t *x, const vec3_t org)
{
	int c = x->bs->client, k, ar, tt, rn;
	float dist = 0, maxd;
	vec3_t o;
	aas_reachability_t r;

	x->climbrn = 0; x->nclimb = 0;
	if (!x->canfire || !LibVarValue("ig_planclimb", "0") || c < 0 || c >= MAX_CLIENTS || !x->goalarea) return;
	/* LMCTF too since 2026-11-28 (the hook commit lasts the slower flight): 28 maps level, slingshots +0.55/bot/min;
	 * its planner climbs fired standing 6% (stock 75-79%). ig_planclimblmctf 0 = stock climbs only with LMCTF */
	if (LibVarValue("ig_hookstyle", "0") && !LibVarValue("ig_planclimblmctf", "1")) return;
	maxd = LibVarValue("ig_planclimbdist", "600");
	VectorCopy(org, o);
	ar = AAS_PointAreaNum(o);
	for (k = 0; k < 6 && ar && ar != x->goalarea && dist < maxd; k++) {
		if (!AAS_AreaRouteToGoalArea(ar, o, x->goalarea, x->tfl, &tt, &rn) || !rn) return;
		AAS_ReachabilityFromNum(rn, &r);
		if ((r.traveltype & TRAVELTYPE_MASK) == TRAVEL_GRAPPLEHOOK) {
			if (igpc_rn[c] != rn && FloatTime() - igpc_since[c] > LibVarValue("ig_planclimbgive", "3")) { igpc_rn[c] = rn; igpc_since[c] = FloatTime(); igpc_fired[c] = 0; }
			else if (igpc_rn[c] != rn) return;	/* another climb inside the stretch: the stock's (a route flipping between two climbs restarted the clock: Billy saw a bot sit) */
			if (!igpc_fired[c] && FloatTime() - igpc_since[c] > LibVarValue("ig_planclimbgive", "3")) return;	/* the stock's */
			x->climbrn = rn;
			x->nclimb = IG_ClimbAnchorList(rn, &r, x->climbanch);
			return;	/* owned (IG_PlanClimbNote) only on a think the planner moves the bot */
		}
		if ((r.traveltype & TRAVELTYPE_MASK) != TRAVEL_WALK) return;
		dist += Distance(o, r.end);
		VectorCopy(r.end, o);
		ar = r.areanum;
	}
}

static void IGX_LookAhead(igx_t *x, const vec3_t org, int area)
{
	vec3_t pts[16], o, a, b, jumpfrom;
	int n = 0, k, tt, rn, ar = area, tv, jumpland = -1;
	aas_reachability_t r;
	float dist = 0, maxd = LibVarValue("ig_planlookdist", "500");

	x->haslook = 0;
	x->hasjump = 0;
	if (!LibVarValue("ig_planlook", "1") || !ar) return;
	VectorCopy(org, o);
	for (k = 0; k < 8 && n < 15 && dist < maxd; k++) {
		if (ar == x->goalarea) { VectorCopy(x->goalorg, pts[n]); n++; break; }
		if (!AAS_AreaRouteToGoalArea(ar, o, x->goalarea, x->tfl, &tt, &rn) || !rn) break;
		AAS_ReachabilityFromNum(rn, &r);
		tv = r.traveltype & TRAVELTYPE_MASK;
		if (tv == TRAVEL_STRAFEJUMP) {	/* IG-47: curve toward a momentum jump's landing */
			VectorCopy(r.start, jumpfrom); VectorCopy(r.end, pts[n]); n++; jumpland = n - 1;
			x->hasjump = 1; VectorCopy(r.start, x->jumpfrom); VectorCopy(r.end, x->jumpto);
			VectorSubtract(r.end, r.start, x->jumpdir); x->jumpdir[2] = 0; VectorNormalize(x->jumpdir);
			{	/* the take-off may be the start of the run-up: the edge is where the floor ends */
				int q; vec3_t p0, p1; bsp_trace_t gt;
				for (q = 0; q < 40; q++) {
					VectorMA(r.start, q * 16, x->jumpdir, p0);
					VectorCopy(p0, p1); p1[2] -= 64;
					BotAI_Trace(&gt, p0, NULL, NULL, p1, x->bs->entitynum, CONTENTS_SOLID);
					if (gt.fraction >= 1) break;
					VectorCopy(p0, x->jumpfrom);
				}
			}
			break;
		}
		if (tv != TRAVEL_WALK) break;
		VectorCopy(r.start, pts[n]); n++;
		VectorCopy(r.end, pts[n]); n++;
		VectorSubtract(r.end, o, a);
		dist += VectorLength(a);
		VectorCopy(r.end, o);
		ar = r.areanum;
	}
	/* how sharply the route turns within a hop's reach (Billy, his corners
	 * recorded 2026-11-25: turns of 50-70 degrees he hops through, curving in
	 * the air; 85-125 he stops hopping, turns his view on the last hop with the
	 * side key only, lands and turns on the ground) */
	x->turnahead = 0;
	{
		vec3_t h0, h1, p0;
		float reach = IGX_HSpeed(x->bs) * 0.6f + 64, along = 0;
		int m;

		VectorSet(h0, x->bs->cur_ps.velocity[0], x->bs->cur_ps.velocity[1], 0);
		if (VectorNormalize(h0) > 100) {
			VectorCopy(org, p0);
			for (m = 0; m < n; m++) {
				VectorSubtract(pts[m], p0, h1);
				h1[2] = 0;
				if (VectorLength(h1) < 24) continue;
				along += VectorNormalize(h1);
				{
					float t = RAD2DEG(acos(DotProduct(h0, h1) > 1 ? 1 : DotProduct(h0, h1) < -1 ? -1 : DotProduct(h0, h1)));
					if (t > x->turnahead) x->turnahead = t;
				}
				VectorCopy(pts[m], p0);
				if (along > reach) break;
			}
		}
	}
	VectorCopy(org, a);
	a[2] += 18;
	if (trap_Cvar_VariableIntegerValue("ig_plandebug") == 2 && jumpland >= 0) {
		vec3_t bb; VectorCopy(jumpfrom, bb); bb[2] += 18;
		BotAI_Print(PRT_MESSAGE, "iglook %d n %d jumpland %d at %.0f %.0f %.0f dist %.0f clear %d\n", x->bs->client, n, jumpland, pts[jumpland][0], pts[jumpland][1], pts[jumpland][2],
			sqrt((pts[jumpland][0] - org[0]) * (pts[jumpland][0] - org[0]) + (pts[jumpland][1] - org[1]) * (pts[jumpland][1] - org[1])), IGX_LineClear(x->bs, a, bb));
	}
	for (k = n - 1; k >= 1; k--) {		/* the farthest in a straight line (one step ahead needs no look-ahead) */
		VectorSubtract(pts[k], org, b);
		b[2] = 0;
		/* a momentum jump's landing from up to ig_planlookjump (1200): lined up
		 * from the start of the run, not 500 units out (q2rdm11's walkway end) */
		if (VectorLength(b) > (k == jumpland ? LibVarValue("ig_planlookjump", "1200") : maxd + 64) || VectorLength(b) < 96) continue;
		VectorCopy(pts[k], b);
		b[2] += 18;
		/* a jump landing: the flight from the take-off was proven at map load,
		 * so only the run to the take-off needs a clear line */
		if (k == jumpland) { VectorCopy(jumpfrom, b); b[2] += 18; }
		if (!IGX_LineClear(x->bs, a, b)) continue;
		VectorCopy(pts[k], x->look);
		VectorCopy(org, x->lookfrom);
		x->haslook = 1;
		return;
	}
}

/* In the air: the wish that keeps the most speed while turning toward the
 * route (Q2's air accel 1 adds speed only within acos(285/speed) of the
 * velocity -- the strafe-jump angle). */
/* The bot's strafe-jump skill (Billy: a mix of strong and weak bots in one game): the share of the most speed a strafe can add. From
 * the character file's characteristic 50 when it is set, else from its
 * jumper and attack skill (0.45 .. 0.90). libvar ig_planstrafeskill 0..1
 * sets it for every bot (testing). */
#define CHARACTERISTIC_IG_STRAFE	50
int Characteristic_IGFloat(int character, int index, float *out);
float IG_StrafeSkill(bot_state_t *bs)
{
	float v = LibVarValue("ig_planstrafeskill", "2"), j, a;	/* above 1: not set (libvars take no negatives) */

	if (v <= 1) return v;
	if (Characteristic_IGFloat(bs->character, CHARACTERISTIC_IG_STRAFE, &v) && v > 0 && v <= 1) return v;
	j = trap_Characteristic_BFloat(bs->character, CHARACTERISTIC_JUMPER, 0, 1);
	a = trap_Characteristic_BFloat(bs->character, CHARACTERISTIC_ATTACK_SKILL, 0, 1);
	return 0.45f + 0.45f * (0.5f * j + 0.5f * a);
}

/* The strafe angle for a skill. A bot's wish holds for a whole think, two
 * 50 ms pmoves; the one-step best angle, acos(285/speed), adds 15 u/s in the
 * first and much less in the second, the velocity having turned toward the
 * wish (measured: +12 a think where one-step theory says +24). So the angle
 * is the best for the two steps together (IGX_Strafe2, a table by speed made
 * once), and a skill below 1 is the wider angle that adds that share of it --
 * still a strafe, still the swing, less speed. */
static float IGX_Strafe2(float v, float phi)
{
	float vx = v, vy = 0, wx = cos(phi), wy = sin(phi), add, acc;
	int i;

	for (i = 0; i < 2; i++) {
		add = 300 - (vx * wx + vy * wy);
		if (add <= 0) continue;
		acc = add < 15 ? add : 15;
		vx += acc * wx;
		vy += acc * wy;
	}
	return sqrt(vx * vx + vy * vy) - v;
}

#define IGX_STRAFE_V0	300
#define IGX_STRAFE_N	131		/* 300 .. 1600 u/s by 10 */
static float igx_bestphi[IGX_STRAFE_N], igx_bestgain[IGX_STRAFE_N];

static float IGX_StrafeAngle(float sp, float skill)
{
	static int made;
	float target, lo, hi, mid, best;
	int i, k;

	if (!made) {
		for (i = 0; i < IGX_STRAFE_N; i++) {
			float v = IGX_STRAFE_V0 + 10 * i, g, bp = 0, bg = -1;

			for (k = 0; k <= 900; k++) {		/* 0.1-degree steps */
				g = IGX_Strafe2(v, DEG2RAD(k * 0.1f));
				if (g > bg) { bg = g; bp = DEG2RAD(k * 0.1f); }
			}
			igx_bestphi[i] = bp;
			igx_bestgain[i] = bg;
		}
		made = 1;
	}
	if (sp < IGX_STRAFE_V0) sp = IGX_STRAFE_V0;
	i = (int)((sp - IGX_STRAFE_V0) / 10 + 0.5f);
	if (i >= IGX_STRAFE_N) i = IGX_STRAFE_N - 1;
	best = igx_bestphi[i];
	if (skill >= 0.999f) return best;
	/* the wider angle where the gain is skill times the best (the gain falls
	 * off steadily from the best angle toward 90 degrees) */
	target = skill * igx_bestgain[i];
	lo = best;
	hi = DEG2RAD(89.0f);
	for (k = 0; k < 14; k++) {
		mid = 0.5f * (lo + hi);
		if (IGX_Strafe2(sp, mid) > target) lo = mid;
		else hi = mid;
	}
	return 0.5f * (lo + hi);
}

static void IGX_AirWish(const vec3_t vel, const vec3_t route, vec3_t wish, float skill)
{
	vec3_t vh;
	float sp, theta, a, side, c, s;

	VectorSet(vh, vel[0], vel[1], 0);
	sp = VectorNormalize(vh);
	if (sp < 200) {
		VectorCopy(route, wish);
		return;
	}
	theta = IGX_StrafeAngle(sp, skill);
	a = acos(DotProduct(vh, route) > 1 ? 1 : DotProduct(vh, route) < -1 ? -1 : DotProduct(vh, route));
	/* Always at the strafe-jump angle, on the route's side -- also when
	 * the route runs straight ahead: wishing along the velocity above 300
	 * adds nothing in Q2, and that was most hops (planner chains gained 2
	 * u/s a second, Billy's route8 session 58). The side follows the route,
	 * so a straight run swings across it, the way he strafes. Under 300
	 * u/s, or with the route more than 90 degrees off, the route itself. */
	if (sp < 300 || a > M_PI / 2) {
		VectorCopy(route, wish);
		return;
	}
	side = vh[0] * route[1] - vh[1] * route[0] >= 0 ? 1 : -1;
	c = cos(theta);
	s = sin(theta) * side;
	wish[0] = vh[0] * c - vh[1] * s;
	wish[1] = vh[0] * s + vh[1] * c;
	wish[2] = 0;
}

/* --------------------------------------------------------------- inputs */

typedef struct {
	vec3_t	wish;
	int		jump, crouch;
	vec3_t	view;		/* pitch, yaw sent this think */
	int		fire, letgo;
} igin_t;

/* The input of option `o` at think t, for a body in state pm (sim or real).
 * routedir: the route's way from here. latch: think the hook bit (-1). */
/* A landing hop on a flight with no hook in it (a strafe jump's, a pad's): it
 * pressed jump only after a hook's let-go, so on a plain flight "hop the
 * landing" was "run" -- scored the same, and the bot landed flat: 808 -> 396
 * u/s on Billy's walkway (ig_planplainlandhop 0: the old way). */
static int IGX_PlainLandHop(const igx_t *x, const igopt_t *o)
{
	return o->kind == PO_LANDHOP && !x->hook && LibVarValue("ig_planplainlandhop", "1") != 0;
}

static void IGX_Input(igx_t *x, const igopt_t *o, int t, const igpm_t *pm, const vec3_t routedir,
					  int latch, igin_t *in)
{
	Com_Memset(in, 0, sizeof(*in));
	VectorCopy(x->lastview, in->view);
	if (t == 0 && o->anchor >= 0) VectorCopy(x->anchorview[o->anchor], in->view);
	if (t == 0 && o->letgo) in->letgo = 1;
	if (t == o->fire) in->fire = 1;
	if (o->holdland) {	/* a grapple-down: no early let-go; once down, let go */
		if (latch >= 0 && pm->hook >= 2 && pm->ground) in->letgo = 1;
	} else if (o->relafter > 0 && latch >= 0 && t - latch >= o->relafter) in->letgo = 1;
	/* a slingshot lets go before the pull drags it onto the floor (Billy, 5
	 * of 5): coming down, and the floor within a think's fall */
	if ((o->kind == PO_SLING || o->kind == PO_FIRE) && !o->holdland && latch >= 0 && t > latch && pm->hook >= 2 && !pm->ground && pm->vel[2] < 0) {
		bsp_trace_t tr;
		vec3_t down, mins = {-16, -16, -24}, maxs = {16, 16, 32}, org;

		VectorCopy(pm->org, org);
		VectorMA(org, 0.12f, pm->vel, down);
		down[2] -= 4;
		BotAI_Trace(&tr, org, mins, maxs, down, x->bs->entitynum, CONTENTS_SOLID | CONTENTS_PLAYERCLIP);
		if (tr.fraction < 1 && tr.plane.normal[2] > 0.7f) in->letgo = 1;
	}

	if (o->lead && o->anchor >= 0 && t < o->fire) {
		vec3_t d;
		VectorSubtract(x->anchors[o->anchor], pm->org, d);
		if (t > 0 && t == o->fire - 1) {	/* aimed from where the bot is then: the game fires along it next think */
			vec3_t e;
			VectorCopy(pm->org, e);
			e[2] += x->bs->eye[2] - x->bs->origin[2];
			VectorSubtract(x->anchors[o->anchor], e, e);
			vectoangles(e, in->view);
			if (in->view[PITCH] > 180) in->view[PITCH] -= 360;
		}
		d[2] = 0;
		VectorNormalize(d);
		VectorCopy(d, in->wish);
		in->jump = t == 0 && o->jump0 && pm->ground;
		return;
	}
	if (pm->ground) {
		VectorCopy(routedir, in->wish);
		in->jump = (t == 0 && o->jump0) || o->hop || (o->landhop && (x->released || in->letgo || IGX_PlainLandHop(x, o)) && pm->jumps == x->reljumps && (in->letgo || pm->hook < 2));
	} else {
		if (pm->hook >= 2) VectorCopy(routedir, in->wish);
		else IGX_AirWish(pm->vel, routedir, in->wish, x->strafeskill);
		/* pressed while coming down, the jump goes off on the landing frame:
		 * Billy's slingshot (demo, 2026-11-25) lets go in the air and has jump
		 * down before he lands -- off the floor again within 8 ms, 860-940 u/s
		 * kept; a landing without it gives friction the first step */
		in->jump = (o->hop || (o->landhop && (x->released || in->letgo || IGX_PlainLandHop(x, o)) && pm->jumps == x->reljumps)) && pm->vel[2] < 0 && (pm->hook < 2 || in->letgo);
	}
}

/* wish -> forward/side for a view yaw */
static void IGX_Moves(const vec3_t wish, float yaw, float *fm, float *sm)
{
	vec3_t ang, fwd, right;

	VectorSet(ang, 0, yaw, 0);
	AngleVectors(ang, fwd, right, NULL);
	*fm = DotProduct(fwd, wish) * 400;
	*sm = DotProduct(right, wish) * 400;
}

/* ------------------------------------------------------------ simulation */

static void IGX_Start(igx_t *x, igpm_t *pm)
{
	bot_state_t *bs = x->bs;

	IG_PmoveInit(pm, bs->cur_ps.origin, bs->cur_ps.velocity, bs->cur_ps.groundEntityNum != ENTITYNUM_NONE,
				 bs->entitynum, 0);
	if (x->hook == 2) IG_PmoveHookAt(pm, 2, x->hookpos, NULL);
	else if (x->hook == 1) IG_PmoveHookAt(pm, 1, x->hookpos, x->hookdir);
	pm->area = AAS_PointAreaNum(pm->org);
}

static int IGX_EndUnsafe(igx_t *x, igpm_t *pm);

/* Fall damage (2026-11-29), in seconds: ig_planfallhp (0.05) s a point of health,
 * more the more hurt the bot is (x1 at 100 health, to x4 at 25) and x2 carrying a
 * flag; a fall that kills, ig_planfalldeath (20) s. Nothing where the mode has no
 * fall damage (instagib). */
static float IGX_FallPrice(igx_t *x, float dmg)
{
	float hp, mul;

	if (dmg <= 0 || !LibVarValue("ig_falldamage", "0") || !LibVarValue("ig_planfall", "1")) return 0;
	hp = x->bs->inventory[INVENTORY_HEALTH];
	if (hp <= 0) hp = 100;
	if (dmg >= hp) return LibVarValue("ig_planfalldeath", "20");
	mul = 100 / hp; if (mul < 1) mul = 1; if (mul > 4) mul = 4;
	if (gametype == GT_CTF && BotCTFCarryingFlag(x->bs)) mul *= 2;
	return dmg * LibVarValue("ig_planfallhp", "0.05") * mul;
}

/* the drop the route takes next from here (a walk off a ledge, a jump down): the
 * damage its fall does, landing as P_FallingDamage has it; 0 if none or into water */
static float IGX_RouteDropDamage(igx_t *x, const vec3_t org, int area)
{
	aas_reachability_t r;
	int tt, rn, tv;
	float h, vz, delta;

	if (!area || area == x->goalarea || !LibVarValue("ig_falldamage", "0")) return 0;
	if (!AAS_AreaRouteToGoalArea(area, (vec_t *) org, x->goalarea, x->tfl, &tt, &rn) || !rn) return 0;
	AAS_ReachabilityFromNum(rn, &r);
	tv = r.traveltype & TRAVELTYPE_MASK;
	if (tv != TRAVEL_WALKOFFLEDGE && tv != TRAVEL_JUMP) return 0;
	h = r.start[2] - r.end[2];
	if (h <= 0 || (AAS_PointContents(r.end) & CONTENTS_WATER)) return 0;
	vz = sqrt(2 * 800 * h);
	delta = vz * vz * 0.0001f;
	return delta > 30 ? (delta - 30) / 2 : 0;
}

static void IGX_Start(igx_t *x, igpm_t *pm);
static int IGX_DropAhead(igx_t *x)
{
	bot_state_t *bs = x->bs;
	aas_reachability_t r;
	int tt, rn, tv, area = AAS_PointAreaNum(bs->origin);
	float min = LibVarValue("ig_plandropmin", "150");

	if (bs->cur_ps.groundEntityNum == ENTITYNUM_NONE) {	/* where the fall lands, not what is straight below: a
		 * ceiling hook off q2ctf1's ledge rises over the ledge, then falls 400 units past its edge */
		igpm_t f;
		IGX_Start(x, &f);
		IG_PmoveHookRelease(&f);
		IGX_EndUnsafe(x, &f);
		return bs->origin[2] - f.org[2] > min || f.falldmg > 0;
	}
	if (!area || area == x->goalarea) return 0;
	if (!AAS_AreaRouteToGoalArea(area, bs->origin, x->goalarea, x->tfl, &tt, &rn) || !rn) return 0;
	AAS_ReachabilityFromNum(rn, &r);
	tv = r.traveltype & TRAVELTYPE_MASK;
	return (tv == TRAVEL_WALKOFFLEDGE || tv == TRAVEL_JUMP) && r.start[2] - r.end[2] > min;
}

static float IGX_StockDropDamage(igx_t *x)
{
	bot_state_t *bs = x->bs;

	if (bs->cur_ps.groundEntityNum != ENTITYNUM_NONE)
		return IGX_RouteDropDamage(x, bs->origin, AAS_PointAreaNum(bs->origin));
	{
		igpm_t f;
		IGX_Start(x, &f);
		IG_PmoveHookRelease(&f);
		f.reltime = -1;		/* the stock fall: no hook */
		IGX_EndUnsafe(x, &f);
		return f.falldmg;
	}
}

/* Ladders with a hook (ig_planladderpen, Billy 2026-11-29: bypass q2ctf1's ladders with the hook):
 * the navigation prices a ladder at its climbing speed -- 1.5 s for the shaft out of the
 * water -- where the stock climb took 3 s or more, lining up, stepping off, turning; the hook
 * straight up did it in 1.9. The route on from a point climbs or descends a ladder within
 * ig_planladderdist2 (400) units: priced ig_planladderpen (1) s more. */
static float IGX_LadderPen(igx_t *x, const vec3_t org, int area)
{
	vec3_t o;
	int k, tt, rn;
	float path = 0, maxd = LibVarValue("ig_planladderdist2", "400");
	aas_reachability_t r;

	if (!LibVarValue("bot_grapple", "0") || area <= 0) return 0;	/* (not the area itself: a ladder's areas reach over its top) */
	VectorCopy(org, o);
	for (k = 0; k < 4 && area > 0 && area != x->goalarea && path < maxd; k++) {
		if (!AAS_AreaRouteToGoalArea(area, o, x->goalarea, x->tfl, &tt, &rn) || !rn) break;
		AAS_ReachabilityFromNum(rn, &r);
		path += Distance(o, r.start);
		if ((r.traveltype & TRAVELTYPE_MASK) == TRAVEL_LADDER) return path < maxd ? LibVarValue("ig_planladderpen", "1") : 0;
		path += Distance(r.start, r.end);
		VectorCopy(r.end, o);
		area = r.areanum;
	}
	return 0;
}

static void IGX_Simulate(igx_t *x, igopt_t *o)
{
	igpm_t pm;
	igin_t in;
	vec3_t route, lastroute, end, vh;
	int t, latch = -1, airjump = -1, half, area, tt;
	float fm, sm, up, wallpen = 0, along, before, after, flow = 0;
	int stop = 0, flown = 0, step = 0;

	IGX_Start(x, &pm);
	o->ok = 0;
	o->nat = 0;
	x->released = !pm.hook;
	x->reljumps = 0;
	if (!IGX_RouteDir(x, pm.org, pm.area, lastroute)) {
		AngleVectors(x->bs->viewangles, lastroute, NULL, NULL);
		lastroute[2] = 0;
		VectorNormalize(lastroute);
	}
	for (t = 0; t < PLAN_THINKS; t++) {
		int special;

		if (pm.hook >= 2 && latch < 0) latch = t;
		if (IGX_RouteDirS(x, pm.org, pm.area, route, &special)) VectorCopy(route, lastroute);
		else VectorCopy(lastroute, route);
		/* on the ground where the route takes a step of its own: the stock
		 * movement takes it from here, and the travel time counts it */
		if (special && t > 0 && pm.ground && !pm.hook) { stop = 1; pm.falldmg += IGX_RouteDropDamage(x, pm.org, pm.area); break; }
		if (!x->released && !pm.hook && latch >= 0) { x->released = 1; x->reljumps = pm.jumps; }	/* lost, or let go */
		IGX_Input(x, o, t, &pm, route, latch, &in);
		if (in.letgo) {
			IG_PmoveHookRelease(&pm);
			if (!x->released) { x->released = 1; x->reljumps = pm.jumps; }
		}
		if (in.fire) {
			IG_PmoveHookFire(&pm, x->lastview[PITCH], x->lastview[YAW]);
			wallpen += x->hookcost * (o->hookmul > 0 ? o->hookmul : 1);
		}
		IGX_Moves(in.wish, in.view[YAW], &fm, &sm);
		VectorSet(vh, pm.vel[0], pm.vel[1], 0);
		before = VectorLength(vh);
		pm.blocked = 0;
		for (half = 0; half < 2; half++) {
			int pulled = pm.hook >= 2;

			up = in.jump ? 400 : 0;
			/* the game half of strafe chains (ig_botjumpland): a jump pressed
			 * in the air is held two more frames */
			if (x->jumpland) {
				if (pm.ground || pm.hook) airjump = -1;
				else if (up > 0) airjump = t;
				else if (airjump >= 0 && t - airjump <= 2) up = 400;
			}
			IG_Pmove(&pm, fm, sm, up, in.view[PITCH], in.view[YAW], 50);
			/* Billy lets go before the pull drags him onto the floor (5 of 5
			 * in his demo): every 50 ms pulled along the floor costs, as the
			 * friction there takes the pull's speed */
			if (pulled && pm.ground && !o->holdland) wallpen += x->pullfloor;
			/* IG-47 (Billy): before a momentum jump the hook is a slingshot -- let
			 * go on this side and make the jump on the speed; still hooked past
			 * the edge is a pull across, predictable: priced ig_fastjumphookacross
			 * (1 s) per 50 ms, with the lip slingshots below the speed comes from */
			if (x->hasjump && pm.hook && !pm.ground) {
				vec3_t pa; VectorSubtract(pm.org, x->jumpfrom, pa); pa[2] = 0;
				if (DotProduct(pa, x->jumpdir) > 0) wallpen += LibVarValue("ig_fastjumphookacross", "1");
			}
		}
		VectorCopy(in.view, x->lastview);	/* the game fires along this next think */
		if (pm.everhit & (CONTENTS_LAVA | CONTENTS_SLIME)) return;	/* out */
		VectorSet(vh, pm.vel[0], pm.vel[1], 0);
		after = VectorLength(vh);
		if (pm.blocked && before - after > 200) { wallpen += 0.15f * (before - after) / 300 * LibVarValue("ig_planwallmul", "1") * (x->released ? LibVarValue("ig_planreleasewallmul", "1.5") : 1); if (t < LibVarValue("ig_planwallsoon", "2")) o->wallhit = 1; }
		flow += after;
		flown++;
		if (++step % 5 == 0 && o->nat < 3) { VectorCopy(pm.org, o->at[o->nat]); VectorCopy(pm.vel, o->atvel[o->nat]); o->athook[o->nat] = pm.hook; o->nat++; }
		if (pm.pad || pm.teleport) break;	/* the navigation file knows where those go */
	}
	if (pm.hook == 1 && pm.hooklost) wallpen += 0.05f;	/* a wasted hook */

	/* Then run the route until the momentum is spent: every option is scored
	 * where its extra speed is used up, not at a fixed time, so speed counts
	 * as the ground it covers. (v1 scored speed at the 1.2 s mark with a
	 * bonus; a slingshot's speed fades after the let-go, so its score fell
	 * every think as the mark slid on, and half the flicks never fired.) */
	if (!pm.pad && !pm.teleport && !stop) {
		igopt_t run;

		Com_Memset(&run, 0, sizeof(run));
		run.anchor = run.fire = -1;
		IG_PmoveHookRelease(&pm);
		for (t = 0; t < PLAN_COAST; t++) {
			int special;

			VectorSet(vh, pm.vel[0], pm.vel[1], 0);
			if (pm.ground && VectorLength(vh) < 330) break;
			if (IGX_RouteDirS(x, pm.org, pm.area, route, &special)) VectorCopy(route, lastroute);
			else VectorCopy(lastroute, route);
			if (special && pm.ground) { pm.falldmg += IGX_RouteDropDamage(x, pm.org, pm.area); break; }
			/* (A coast that hops its landings like the real bot predicts 1.5 s
			 * better -- 136 -> 57 units off on ztn2dm3 -- but chose worse: 28 maps,
			 * -4 u/s, time over 400 -1.3 points. Tried 2026-11-28, removed.) */
			IGX_Input(x, &run, PLAN_THINKS + t, &pm, route, -1, &in);
			IGX_Moves(in.wish, in.view[YAW], &fm, &sm);
			before = VectorLength(vh);
			pm.blocked = 0;
			for (half = 0; half < 2; half++)
				IG_Pmove(&pm, fm, sm, 0, in.view[PITCH], in.view[YAW], 50);
			if (pm.everhit & (CONTENTS_LAVA | CONTENTS_SLIME)) return;
			if (++step % 5 == 0 && o->nat < 3) { VectorCopy(pm.org, o->at[o->nat]); VectorCopy(pm.vel, o->atvel[o->nat]); o->athook[o->nat] = 0; o->nat++; }
			VectorSet(vh, pm.vel[0], pm.vel[1], 0);
			after = VectorLength(vh);
			if (pm.blocked && before - after > 200) { wallpen += 0.15f * (before - after) / 300 * LibVarValue("ig_planwallmul", "1") * (x->released ? LibVarValue("ig_planreleasewallmul", "1.5") : 1); }
			if (pm.pad || pm.teleport) break;
		}
	}

	/* where it ends: the route's time from there */
	area = pm.area;
	VectorCopy(pm.org, end);
	{	float dmg = pm.falldmg;
	if (!pm.ground && !pm.pad && !pm.teleport && !stop) {	/* still in the air: where it comes down */
		igpm_t fall = pm;

		if (IGX_EndUnsafe(x, &fall)) return;	/* a pit, or lava below */
		VectorCopy(fall.org, end);
		area = fall.area;
		dmg = fall.falldmg;
	}
	wallpen += IGX_FallPrice(x, dmg);
	o->falldmg = dmg;
	o->pen = wallpen;
	}
	if (!area) return;
	if (area == x->goalarea) tt = 0;
	else if (!(tt = AAS_AreaTravelTimeToGoalArea(area, end, x->goalarea, x->tfl))) return;
	VectorSet(vh, pm.vel[0], pm.vel[1], 0);
	if (!IGX_RouteDir(x, end, area, route)) VectorCopy(lastroute, route);
	along = DotProduct(vh, route);
	wallpen += IGX_LadderPen(x, end, area);	/* a ladder still ahead */
	o->pen = wallpen;
	o->simtime = pm.time; o->endtt = tt; VectorCopy(end, o->endorg);
	o->cost = pm.time + tt * 0.01f - PLAN_SPEEDBONUS * (along > 330 ? (along - 330) / 300 : 0) + wallpen;	/* what speed is left, if the coast ran out */
	/* flow: speed kept is worth something beyond the route time -- harder
	 * to hit, the next slingshot's start (Billy holds 860-930 u/s through
	 * hop after hop). The average over the flight, not a reading at its
	 * end, so the score does not drift as the window slides. */
	if (flown) {
		flow /= flown;
		o->cost -= x->flow * (flow > 330 ? (flow > 930 ? 2.0f : (flow - 330) / 300) : 0);
	}
	o->ok = 1;
}

/* -------------------------------------------------------------- anchors */

/* Anchors come in three classes, priced apart (Billy: more slingshots, fewer random wall hooks):
 *   IGA_SLING  along the route, 6-18 degrees down, 250+ units: the floor or a
 *              far low wall ahead -- his slingshot (median 275 units, 14 down);
 *              price x ig_planslingmul (0.3)
 *   IGA_UP     25 degrees up, only where the route climbs 48+ within 500
 *              units: the stairwell and ledge hook (T6); x ig_planupmul (1)
 *   IGA_SIDE   40 degrees off the route: a turn around a corner, worth it only
 *              when it clearly pays; x ig_plansidemul (2) */
enum { IGA_SLING, IGA_UP, IGA_SIDE, IGA_PADTOP, IGA_CLIMB, IGA_ROUTE, IGA_FAR, IGA_TURN };
static const char *iga_names[] = { "sling", "up", "side", "padtop", "climb", "route", "far", "turn" };

static void IGX_AnchorTry2(int line, igx_t *x, float pitch, float yaw, float mind, int cls)
{
	bot_state_t *bs = x->bs;
	vec3_t ang, dir, end, d;
	bsp_trace_t tr;

	float reach = 900, fly = LibVarValue("ig_hookfly", "1600");

	if (x->numanchors >= PLAN_MAXANCH) return;
	/* at a drop, only as far as the hook flies in ig_planhookmaxfly (0.6) s (climbs aside): LMCTF's
	 * 800 u/s took 0.9 s to a wall 700 out, the bot falling all the while (Billy,
	 * q2ctf1 spot 2, 2026-11-29); OSP's 1600 reaches the 900 anyway */
	if ((x->hookonly == 2 || x->dropseq) && cls != IGA_CLIMB && fly * LibVarValue("ig_planhookmaxfly", "0.6") < reach)	/* a drop's hooks: on the ground too, a hook fired off a jump flies while airborne (a cap on every hook cost q2ctf1 320 -> 287 u/s) */
		reach = fly * LibVarValue("ig_planhookmaxfly", "0.6");
	VectorSet(ang, pitch, yaw, 0);
	AngleVectors(ang, dir, NULL, NULL);
	VectorMA(bs->eye, reach, dir, end);
	BotAI_Trace(&tr, bs->eye, NULL, NULL, end, bs->entitynum, CONTENTS_SOLID | CONTENTS_LAVA | CONTENTS_SLIME);
	if (tr.fraction >= 1 || tr.startsolid) return;
	if (tr.contents & (CONTENTS_LAVA | CONTENTS_SLIME)) return;
	if ((tr.surface.flags & SURF_SKY) && !trap_Cvar_VariableIntegerValue("ig_hooksky")) return;
	VectorSubtract(tr.endpos, bs->eye, d);
	if (VectorLength(d) < mind) return;
	/* a slingshot hooks the floor ahead, or a far wall: a wall at a
	 * corridor's end or turn 400 units out was most of q2rdm4's random wall hooks (575 of 898 slingshots there) */
	if (cls == IGA_SLING && tr.plane.normal[2] <= 0.7f && !(x->nearonly && tr.plane.normal[2] < -0.7f) && VectorLength(d) < 600 * (fly < 1600 ? fly / 1600 : 1)) return;	/* IG-47: a lip ceiling is fine; the far wall scaled by the hook's speed */
	/* IG-47: a momentum jump ahead -- no hook past its take-off: the speed comes
	 * from a slingshot on this side, let go before the edge, then the jump (Billy:
	 * a pull straight across to the far wall is predictable) */
	if (x->hasjump && x->nearonly) {
		vec3_t pa; VectorSubtract(tr.endpos, x->jumpfrom, pa); pa[2] = 0;
		if (DotProduct(pa, x->jumpdir) > 0) return;
	}
	VectorCopy(tr.endpos, x->anchors[x->numanchors]);
	vectoangles(d, x->anchorview[x->numanchors]);
	if (x->anchorview[x->numanchors][PITCH] > 180) x->anchorview[x->numanchors][PITCH] -= 360;
	x->anchorclass[x->numanchors] = cls;
	x->anchorline[x->numanchors] = line;
	x->anchorlip[x->numanchors] = x->nearonly;
	x->anchornz[x->numanchors] = tr.plane.normal[2];
	x->numanchors++;
}
#define IGX_AnchorTry(...) IGX_AnchorTry2(__LINE__, __VA_ARGS__)

/* IG-47 lip slingshot on a line: Billy's steep floor hooks (20-32 down) and low
 * ceiling hooks (10-18 up), short of the edge, along the line from the bot to
 * the target -- the pull sends the bot that way. (Aimed at the lip's very edge
 * the hook grazed past it: 134 of 189 fired at nothing.) */
static void IGX_LipOnLine(igx_t *x, const vec3_t target)
{
	static const float lippitch[5] = {14, 17, 20, 26, 32}, lipceil[3] = {-10, -14, -18};
	vec3_t dir;
	float yaw;
	int j;

	VectorSubtract(target, x->bs->origin, dir); dir[2] = 0;
	if (VectorNormalize(dir) <= 64) return;
	yaw = atan2(dir[1], dir[0]) * 180 / M_PI;
	x->nearonly = 1;
	for (j = 0; j < 5; j++) IGX_AnchorTry(x, lippitch[j], yaw, 100, IGA_SLING);
	for (j = 0; j < 3; j++) IGX_AnchorTry(x, lipceil[j], yaw, 100, IGA_SLING);
	x->nearonly = 0;
}

/* T6, Billy (ztn2dm3 recording 2026-11-28): the stairwell hook is fired
 * parallel to the stairwell's side wall, so the pull is straight and he comes
 * out on his line; the route's own direction ran 5 deg into the wall and the
 * whole line after it went wrong. A side wall within 160 units whose run is
 * within 20 deg of the route gives its direction (ig_planstairwall). */
static float IGX_WallParallel(igx_t *x, float baseyaw)
{
	vec3_t ang, side, start, end;
	bsp_trace_t tr;
	int s;

	if (!LibVarValue("ig_planstairwall", "1")) return baseyaw;
	VectorCopy(x->bs->origin, start); start[2] += 24;
	for (s = -1; s <= 1; s += 2) {
		float wy, d;
		VectorSet(ang, 0, baseyaw + 90 * s, 0);
		AngleVectors(ang, side, NULL, NULL);
		VectorMA(start, 160, side, end);
		BotAI_Trace(&tr, start, NULL, NULL, end, x->bs->entitynum, CONTENTS_SOLID | CONTENTS_PLAYERCLIP);
		if (tr.fraction >= 1 || tr.startsolid || fabs(tr.plane.normal[2]) > 0.3f) continue;
		wy = atan2(tr.plane.normal[1], tr.plane.normal[0]) * 180 / M_PI + 90;	/* along the wall, either way: */
		d = fmodf(wy - baseyaw + 540.0f, 360.0f) - 180;
		if (fabs(d) > 90) { wy += 180; d = fmodf(wy - baseyaw + 540.0f, 360.0f) - 180; }	/* the forward one */
		if (fabs(d) <= 20) return baseyaw + d;
	}
	return baseyaw;
}

/* Hooks at where the bot is going, not the route's next turn (Billy's q2ctf1
 * flag runs, 2026-11-29): from the red shaft's top he hooks 34 degrees up
 * toward the flag, over the upper level, where the route turns north to the
 * stairs; the anchors around the route's direction never offered it, and the
 * bots ran the stairs, 0.6 s slower. Aimed at the route's far points (400 to
 * ig_planfardist 1200 units of route on, the farthest few) and the goal, up
 * 8, 20 and 35 degrees; the simulation proves or rules out each. */
static void IGX_FarAnchors(igx_t *x)
{
	static const float farpitch[3] = {-8, -20, -35};
	bot_state_t *bs = x->bs;
	vec3_t o, pts[4], d;
	int area, k, j, tt, rn, np = 0;
	float path = 0, maxd = LibVarValue("ig_planfardist", "1200");
	aas_reachability_t r;

	/* off until the planner prices fall damage: on q2ctf1 they took bots 316 -> 328 u/s
	 * but fall damage 1.2 -> 3.9 hp/min and hooks 6.0 -> 8.5/min (2026-11-29) */
	if (!LibVarValue("ig_planfar", "0")) return;
	VectorCopy(bs->origin, o);
	area = AAS_PointAreaNum(o);
	for (k = 0; k < 12 && area > 0 && area != x->goalarea && path < maxd; k++) {
		if (!AAS_AreaRouteToGoalArea(area, o, x->goalarea, x->tfl, &tt, &rn) || !rn) break;
		AAS_ReachabilityFromNum(rn, &r);
		path += Distance(o, r.start) + Distance(r.start, r.end);
		if (path >= 400 && Distance(bs->origin, r.end) >= 300) {	/* keep the farthest three */
			if (np < 3) { VectorCopy(r.end, pts[np]); np++; }
			else { VectorCopy(pts[1], pts[0]); VectorCopy(pts[2], pts[1]); VectorCopy(r.end, pts[2]); }
		}
		VectorCopy(r.end, o);
		area = r.areanum;
	}
	if (Distance(bs->origin, x->goalorg) < maxd && Distance(bs->origin, x->goalorg) > 300) { VectorCopy(x->goalorg, pts[np]); np++; }
	for (k = 0; k < np && x->numanchors < PLAN_MAXANCH; k++) {
		float yaw;
		VectorSubtract(pts[k], bs->eye, d);
		yaw = atan2(d[1], d[0]) * 180 / M_PI;
		for (j = 0; j < 3; j++) IGX_AnchorTry(x, farpitch[j], yaw, 200, IGA_FAR);
	}
}

/* Turn hooks (Billy's suggestion, 2026-11-29; his fast main carry on q2ctf1): down the blue base's
 * corridor at 800 u/s he hooks past its end, on the way out, turns on the pull and leaves into the
 * courtyard at 775; the bots hopped it at 450, met the end wall and turned walking (15 u/s). With
 * the hook, the pull sets the velocity toward the anchor, so a turn hook is an anchor on the exit
 * line past the corner -- no controller (the corner turn hook removed in ig-0.5 was one), just
 * anchors the simulation judges. The route's next turn of ig_planturnmin 35+ degrees, 100-700
 * units on: aimed at points 250/500/800 units along its exit, at the floor and at eye height; a
 * hook counts where it bites 150+ units past the corner on the exit side (not the corner's wall). */
static void IGX_TurnAnchors(igx_t *x)
{
	bot_state_t *bs = x->bs;
	vec3_t o, pts[10], in, out, corner;
	int area, k, tt, rn, np = 0, c = -1, j, h;
	float path = 0, mint = LibVarValue("ig_planturnmin", "35");
	aas_reachability_t r;
	static const float along[3] = {250, 500, 800}, up[2] = {-20, 40};

	if (!LibVarValue("ig_planturn", "1")) return;
	VectorCopy(bs->origin, pts[0]); np = 1;	/* (VectorCopy is a macro: no np++ inside) */
	VectorCopy(bs->origin, o);
	area = AAS_PointAreaNum(o);
	for (k = 0; k < 9 && area > 0 && area != x->goalarea && path < 1200; k++) {
		if (!AAS_AreaRouteToGoalArea(area, o, x->goalarea, x->tfl, &tt, &rn) || !rn) break;
		AAS_ReachabilityFromNum(rn, &r);
		path += Distance(o, r.start) + Distance(r.start, r.end);
		if (Distance(r.end, pts[np - 1]) >= 48) { VectorCopy(r.end, pts[np]); np++; }
		VectorCopy(r.end, o);
		area = r.areanum;
	}
	if (area == x->goalarea && np < 10 && Distance(x->goalorg, pts[np - 1]) >= 48) { VectorCopy(x->goalorg, pts[np]); np++; }
	for (k = 1; k + 1 < np && c < 0; k++) {
		float din, cosang;
		VectorSubtract(pts[k], pts[k - 1], in); in[2] = 0;
		VectorSubtract(pts[k + 1], pts[k], out); out[2] = 0;
		if (VectorNormalize(in) < 1 || VectorNormalize(out) < 1) continue;
		din = Distance(bs->origin, pts[k]);
		if (din > 700) break;
		cosang = DotProduct(in, out);
		if (din >= 100 && cosang < cos(mint * M_PI / 180)) c = k;
	}
	if (c < 0) return;
	VectorCopy(pts[c], corner);
	/* the exit's direction over its first stretch: to the point 300+ units on, if the route goes there */
	for (k = c + 1; k < np && Distance(pts[k], corner) < 300; k++) ;
	if (k >= np) k = np - 1;
	VectorSubtract(pts[k], corner, out); out[2] = 0;
	if (VectorNormalize(out) < 1) return;
	for (j = 0; j < 3; j++)
		for (h = 0; h < 2 && x->numanchors < PLAN_MAXANCH; h++) {
			vec3_t t, d, ang, past;
			int before = x->numanchors;
			VectorMA(corner, along[j], out, t);
			t[2] = corner[2] + up[h];
			VectorSubtract(t, bs->eye, d);
			if (VectorLength(d) < 200) continue;
			vectoangles(d, ang);
			if (ang[PITCH] > 180) ang[PITCH] -= 360;
			IGX_AnchorTry(x, ang[PITCH], ang[YAW], 200, IGA_TURN);
			if (x->numanchors > before) {
				VectorSubtract(x->anchors[before], corner, past); past[2] = 0;
				if (DotProduct(past, out) < 150) x->numanchors = before;	/* the corner's own wall, or short of it */
			}
		}
}

/* Grappling down (Billy, 2026-11-29): a drop that hurts is taken on the hook --
 * CTF's grapple spares a landing made pulled or just let go, and LMCTF's pull
 * eases in near the anchor. Anchors at the floor below the route's next drop
 * (its landing, and a body length on), and, falling, at the floor below and
 * ahead. Only where the mode has fall damage; the simulation prices the rest. */
static void IGX_DropAnchors(igx_t *x, const vec3_t routedir)
{
	bot_state_t *bs = x->bs;
	float baseyaw = atan2(routedir[1], routedir[0]) * 180 / M_PI;

	if (!LibVarValue("ig_plandrop", "1")) return;
	if (bs->cur_ps.groundEntityNum == ENTITYNUM_NONE && bs->cur_ps.velocity[2] < -150) {
		IGX_AnchorTry(x, 89, baseyaw, 64, IGA_ROUTE);
		IGX_AnchorTry(x, 60, baseyaw, 64, IGA_ROUTE);
		return;
	}
	/* the ceiling over the drop: for the bot that fancies it (ig_plandropceilchance) -- on a real drop only
	 * (ig_plandropceilonly 1; Billy, 2026-12-03: bots in q2ctf1's hallways grappled straight up at the ceiling
	 * for no reason -- these were offered every think, drop or not, at the route class's cheap hook price) */
	if (!LibVarValue("ig_plandropceilonly", "1") || x->hookonly || x->dropseq) {	/* (hook-only: the caller found the drop -- a shaft down to the water too) */
		int j, before;
		static const float ceilpitch[2] = {-50, -70};
		for (j = 0; j < 2; j++) {
			before = x->numanchors;
			IGX_AnchorTry(x, ceilpitch[j], baseyaw, 96, IGA_ROUTE);
			if (x->numanchors > before && x->anchornz[before] >= -0.7f) x->numanchors = before;	/* a ceiling only */
		}
	}
	{
		vec3_t o, d, ang, p2;
		int area = AAS_PointAreaNum(bs->origin), k, tt, rn, tv;
		float path = 0;
		aas_reachability_t r;

		VectorCopy(bs->origin, o);
		for (k = 0; k < 4 && area > 0 && area != x->goalarea && path < 400; k++) {
			if (!AAS_AreaRouteToGoalArea(area, o, x->goalarea, x->tfl, &tt, &rn) || !rn) return;
			AAS_ReachabilityFromNum(rn, &r);
			tv = r.traveltype & TRAVELTYPE_MASK;
			path += Distance(o, r.start);
			if ((tv == TRAVEL_WALKOFFLEDGE || tv == TRAVEL_JUMP) && r.start[2] - r.end[2] > LibVarValue("ig_plandropmin", "150")) {
				int j;
				for (j = 0; j < 2; j++) {
					VectorCopy(r.end, p2);
					if (j) { VectorSubtract(r.end, r.start, d); d[2] = 0; VectorNormalize(d); VectorMA(p2, 48, d, p2); }
					p2[2] -= 20;	/* the floor, not the standing point */
					VectorSubtract(p2, bs->eye, d);
					vectoangles(d, ang);
					if (ang[PITCH] > 180) ang[PITCH] -= 360;
					IGX_AnchorTry(x, ang[PITCH], ang[YAW], 64, IGA_ROUTE);
				}
				return;
			}
			path += Distance(r.start, r.end);
			VectorCopy(r.end, o);
			area = r.areanum;
		}
	}
}

/* Billy's quick way down (ig_plandropland; B7, 2026-12-08): off q2ctf1's red rockets-and-cells ledge he jumps off
 * the open side toward where he wants to land and, in the air, hooks the floor there, held to the floor -- ~1.3 s
 * from the edge to the floor, 2.0 from where the bots stand (his recording of 2026-11-29). The bots' aims were the
 * route's drop only, off the ledge's far end, its landing hidden by the ledge's own edge from where they stood:
 * 2.9 s, swinging 250 units past on a ceiling hook. The spots: the goal if it is below, and the route's points
 * below the drop within ig_plandroplandpath (900) units, 96..ig_plandroplandreach (700) units away across. No
 * sight test here: the option runs toward the spot and aims at it from where it fires, and the simulation flies
 * the hook from there (a blocked aim bites the wall in its way, and is priced as that). */
static void IGX_LandAnchors(igx_t *x)
{
	bot_state_t *bs = x->bs;
	vec3_t o, d, pts[4];
	int area = AAS_PointAreaNum(bs->origin), k, j, tt, rn, np = 0;
	float path = 0, maxpath = LibVarValue("ig_plandroplandpath", "900"), reach = LibVarValue("ig_plandroplandreach", "700");
	float low = bs->origin[2] - LibVarValue("ig_plandropmin", "150");
	aas_reachability_t r;

	if (x->goal && x->goalorg[2] < low) { VectorCopy(x->goalorg, pts[np]); np++; }
	VectorCopy(bs->origin, o);
	for (k = 0; k < 8 && np < 4 && area > 0 && area != x->goalarea && path < maxpath; k++) {
		if (!AAS_AreaRouteToGoalArea(area, o, x->goalarea, x->tfl, &tt, &rn) || !rn) break;
		AAS_ReachabilityFromNum(rn, &r);
		path += Distance(o, r.start) + Distance(r.start, r.end);
		if (r.end[2] < low && path < maxpath) { VectorCopy(r.end, pts[np]); np++; }
		VectorCopy(r.end, o);
		area = r.areanum;
	}
	for (j = 0; j < np && x->numanchors < PLAN_MAXANCH; j++) {
		float across;
		VectorCopy(pts[j], o);
		o[2] -= 20;	/* the floor, not the standing point */
		VectorSubtract(o, bs->eye, d);
		across = sqrt(d[0] * d[0] + d[1] * d[1]);
		if (across < 96 || VectorLength(d) > reach + 200 || across > reach) continue;
		for (k = 0; k < x->numanchors; k++) if (Distance(x->anchors[k], o) < 48) break;
		if (k < x->numanchors) continue;
		VectorCopy(o, x->anchors[x->numanchors]);
		vectoangles(d, x->anchorview[x->numanchors]);
		if (x->anchorview[x->numanchors][PITCH] > 180) x->anchorview[x->numanchors][PITCH] -= 360;
		x->anchorclass[x->numanchors] = IGA_ROUTE;
		x->anchorline[x->numanchors] = __LINE__;
		x->anchorlip[x->numanchors] = 0;
		x->anchornz[x->numanchors] = 1;
		x->numanchors++;
	}
}

/* its options: off toward the spot (a jump from the ground), the hook fired 1-3 thinks on, held to the floor */
#define IGX_LANDOPTS() do { if (LibVarValue("ig_plandropland", "0")) { int nl_ = x.numanchors, i_, f_; IGX_LandAnchors(&x); \
	for (i_ = nl_; i_ < x.numanchors; i_++) for (f_ = 1; f_ <= 3; f_++) { OPT(PO_SLING, 0, ground, i_, f_, 0, 0); \
		opts[n - 1].hookmul = IGX_ClassMul(x.anchorclass[i_]); opts[n - 1].holdland = 1; opts[n - 1].lead = 1; } } } while (0)

static void IGX_Anchors(igx_t *x, const vec3_t routedir)
{
	/* + is down. From the eye on the ground (46 up) 12 down meets the floor
	 * 220 units out; the bot jumps before it fires, so the hook bites further */
	static const float slingyaw[3] = {-12, 0, 12}, slingpitch[3] = {4, 8, 12};
	float baseyaw = atan2(routedir[1], routedir[0]) * 180 / M_PI;
	int i, j;
	vec3_t ahead;

	x->numanchors = 0;
	for (i = 0; i < 3; i++)
		for (j = 0; j < 3; j++)
			IGX_AnchorTry(x, slingpitch[j], baseyaw + slingyaw[i], 180, IGA_SLING);
	if (x->goal && trap_BotMovementViewTarget(x->bs->ms, x->goal, x->tfl, 500, ahead) &&
		ahead[2] - x->bs->origin[2] >= 48)
	{	float wy = IGX_WallParallel(x, baseyaw);
		for (i = -1; i <= 1; i++)
			IGX_AnchorTry(x, -25, wy + 25 * i, 200, IGA_UP);
	}
	for (i = -1; i <= 1; i += 2) {
		IGX_AnchorTry(x, 8, baseyaw + 40 * i, 200, IGA_SIDE);
		IGX_AnchorTry(x, -8, baseyaw + 40 * i, 200, IGA_SIDE);
	}
	/* IG-40 climbs (BOT-TRICKS T9): the climb route's own anchors, hooked from
	 * wherever the bot is -- running, as Billy does -- the sim proves the pull */
	for (i = 0; i < x->nclimb && x->numanchors < PLAN_MAXANCH; i++) {
		vec3_t d, ang;
		int before = x->numanchors;
		VectorSubtract(x->climbanch[i], x->bs->eye, d);
		vectoangles(d, ang);
		IGX_AnchorTry(x, ang[PITCH], ang[YAW], 48, IGA_CLIMB);
		if (x->numanchors > before && Distance(x->anchors[before], x->climbanch[i]) > 32) x->numanchors = before;	/* the hook would bite elsewhere */
	}
	IGX_FarAnchors(x);
	IGX_TurnAnchors(x);
	/* IG-47, Billy's slingshot before a momentum jump (ztn2dm3, 5 tries
	 * 2026-11-27): in the air at 110-290 u/s he hooks the floor at the very lip
	 * of the ledge, 120-200 units out and 20-35 degrees down, holds 1-2 frames,
	 * lets go short of the edge at 670-980 u/s and flies the gap. Or the same off
	 * the ceiling above the lip: 10-16 degrees up, 180-270 units, let go at
	 * 935-970 (4 tries). Steep floor and low ceiling anchors short of the edge,
	 * only with a momentum jump ahead (ig_fastjumplip) */
	if (x->hasjump && x->hasroutet && LibVarValue("ig_fastjumplip", "1")) {
		/* the line that carries the bot on along the route past the landing */
		IGX_LipOnLine(x, x->routet);
	} else if (x->hasjump && LibVarValue("ig_fastjumplip", "1")) {
		static const float lippitch[3] = {20, 26, 32}, lipceil[3] = {-10, -14, -18};
		x->nearonly = 1;
		for (i = 0; i < 3; i++)
			for (j = 0; j < 3; j++) {
				IGX_AnchorTry(x, lippitch[j], baseyaw + slingyaw[i], 100, IGA_SLING);
				IGX_AnchorTry(x, lipceil[j], baseyaw + slingyaw[i], 100, IGA_SLING);
			}
		x->nearonly = 0;
	}
}

/* Water and ladders (ig_planwater, Billy 2026-11-29, q2ctf1): bots swam
 * everywhere under water -- 115 trips to the red armour, one hook -- and took
 * the ladder out of the pipes. Hooks along the route ahead: aimed at the
 * route's own points (each step's end, up to ig_planwaterdist 1000 units of
 * route), at the goal, and a ladder's or water jump's top raised a body's
 * height, so the pull carries the bot over the edge. An anchor counts only
 * where the line reaches the point: the hook bites beyond it, not on a wall in
 * between. Returns whether the route ahead swims or climbs. */
static int IGX_RouteAnchors(igx_t *x, int add)
{
	bot_state_t *bs = x->bs;
	vec3_t o, pts[16];
	int area, k, tt, rn, tv, wet = 0, np = 0;
	float path = 0, maxd = LibVarValue("ig_planwaterdist", "1000");
	aas_reachability_t r;

	VectorCopy(bs->origin, o);
	area = AAS_PointAreaNum(o);
	for (k = 0; k < 10 && area > 0 && area != x->goalarea && path < maxd; k++) {
		if (!AAS_AreaRouteToGoalArea(area, o, x->goalarea, x->tfl, &tt, &rn) || !rn) break;
		AAS_ReachabilityFromNum(rn, &r);
		tv = r.traveltype & TRAVELTYPE_MASK;
		if (tv == TRAVEL_SWIM || tv == TRAVEL_WATERJUMP || tv == TRAVEL_LADDER) wet = 1;
		path += Distance(o, r.start) + Distance(r.start, r.end);
		if (np < 15) { VectorCopy(r.end, pts[np]); np++; }	/* VectorCopy is a macro: no np++ inside */
		if ((tv == TRAVEL_LADDER || tv == TRAVEL_WATERJUMP || tv == TRAVEL_JUMP) && np < 15) {
			VectorCopy(r.end, pts[np]); pts[np][2] += 48; np++;
		}
		VectorCopy(r.end, o);
		area = r.areanum;
	}
	if (area == x->goalarea && np < 16 && Distance(bs->origin, x->goalorg) < maxd) { VectorCopy(x->goalorg, pts[np]); np++; }
	if (!add || (!wet && !x->hookonly)) return wet;
	for (k = 0; k < np && x->numanchors < PLAN_MAXANCH; k++) {
		vec3_t d, ang;
		float dist;
		int before = x->numanchors;

		VectorSubtract(pts[k], bs->eye, d);
		dist = VectorLength(d);
		if (dist < 120 || dist > 900) continue;
		vectoangles(d, ang);
		if (ang[PITCH] > 180) ang[PITCH] -= 360;
		IGX_AnchorTry(x, ang[PITCH], ang[YAW], 120, IGA_ROUTE);
		if (x->numanchors > before && Distance(x->anchors[before], bs->eye) < dist - 48) x->numanchors = before;	/* bites short of it */
	}
	/* under water, a fan of hooks round the way ahead (ig_planwaterfan, Billy 2026-11-29: the
	 * hook heavily used through q2ctf1's pipes; he was on it 9 s of his 12 under water, re-firing
	 * about once a second): the route's points behind a bend are seldom in sight from inside a
	 * pipe, so only the stock swim was left. Aimed at the next route points and 30 degrees round
	 * each, any wall 150+ out; straight up too, for a shaft out of the water. */
	if (LibVarValue("ig_planwaterfan", "1") && (AAS_PointContents(bs->eye) & CONTENTS_WATER)) {
		static const float off[5][2] = {{0, 0}, {-30, 0}, {30, 0}, {0, -30}, {0, 30}};
		int maxa = LibVarValue("ig_planwaterfanmax", "14"), nb = 0, j, m;

		for (k = 0; k < np && nb < 3; k++) {
			vec3_t d, ang;
			if (Distance(pts[k], bs->eye) < 64) continue;
			VectorSubtract(pts[k], bs->eye, d);
			vectoangles(d, ang);
			if (ang[PITCH] > 180) ang[PITCH] -= 360;
			nb++;
			for (j = 0; j < 5 && x->numanchors < maxa; j++) {
				int before = x->numanchors;
				IGX_AnchorTry(x, ang[PITCH] + off[j][0], ang[YAW] + off[j][1], 150, IGA_ROUTE);
				for (m = 0; m < before && x->numanchors > before; m++)
					if (Distance(x->anchors[m], x->anchors[before]) < 64) x->numanchors = before;	/* one there already */
			}
			if (nb == 1 && x->numanchors < maxa) {
				int before = x->numanchors;
				IGX_AnchorTry(x, -80, ang[YAW], 150, IGA_ROUTE);
				for (m = 0; m < before && x->numanchors > before; m++)
					if (Distance(x->anchors[m], x->anchors[before]) < 64) x->numanchors = before;
			}
		}
	}
	/* out of the water with the hook, from the surface (ig_planwaterexit; Billy's six q2ctf1 pool exits,
	 * work/billy-ctf1-water-exits-2026-11-30.log): he swims up to the surface, looks 45-75 degrees up,
	 * hooks the rim or the wall above and is pulled out at 500-650 u/s, let go over the rim, down on the
	 * courtyard 1.0-1.5 s after the fire. The navigation has no step out over the pool's high rim, so the
	 * stock swim went round and round. Within ig_planwaterexitdepth (48) units of the surface: hooks at 8
	 * headings and 40/55/70 degrees up that bite above the surface on dry walls; the simulation judges
	 * them against the swim. */
	if (LibVarValue("ig_planwaterexit", "1") && (AAS_PointContents(bs->origin) & CONTENTS_WATER)) {
		vec3_t sp;
		int dz;
		VectorCopy(bs->origin, sp);
		for (dz = 0; dz < 400 && (AAS_PointContents(sp) & CONTENTS_WATER); dz += 8) sp[2] += 8;
		if (dz <= LibVarValue("ig_planwaterexitdepth", "48") + 24) {	/* (origin to eye: 22 up) */
			static const float up[3] = {-40, -55, -70};
			int maxa = LibVarValue("ig_planwaterexitmax", "24"), j, m, yi;
			float ry = atan2(x->goalorg[1] - bs->origin[1], x->goalorg[0] - bs->origin[0]) * 180 / M_PI;

			for (yi = 0; yi < 8 && x->numanchors < maxa; yi++)
				for (j = 0; j < 3 && x->numanchors < maxa; j++) {
					int before = x->numanchors;
					vec3_t back, dd;
					IGX_AnchorTry(x, up[j], ry + yi * 45, 100, IGA_ROUTE);
					if (x->numanchors == before) continue;
					VectorSubtract(x->anchors[before], bs->eye, dd); VectorNormalize(dd);
					VectorMA(x->anchors[before], -16, dd, back);
					if (x->anchors[before][2] < sp[2] + 64 || (AAS_PointContents(back) & CONTENTS_WATER)) { x->numanchors = before; continue; }
					for (m = 0; m < before; m++)
						if (Distance(x->anchors[m], x->anchors[before]) < 64) { x->numanchors = before; break; }
				}
		}
	}
	return wet;
}

/* Billy's pad trick (recorded 2026-11-25, q2rdm11: a jump pad, then a hook, then strafe jumps to cross the map fast): the vertical pad throws him
 * straight up (718 up, 91 across); rising, he turns 150 degrees to face along
 * the upper walkway; just past the top (falling at 214) he hooks LEVEL and far
 * along it (4 degrees up, a wall ~480 units out), the pull takes him to 938
 * u/s in 0.27 s, he lets go still rising and hops the walkway at 706 u/s, no
 * frame on the ground. The old end-of-arc hook pulled down onto the floor just
 * past the landing and gained nothing. Anchors from the top of a pad flight:
 * along the route past the landing, level to 10 up, 300+ units, walls too. */
static void IGX_PadAnchors(igx_t *x, const vec3_t routedir, const vec3_t toland, int hasroute)
{
	static const float yaws[3] = {-12, 0, 12}, pitches[3] = {2, -3, -8};
	float landyaw = atan2(toland[1], toland[0]) * 180 / M_PI, routeyaw = atan2(routedir[1], routedir[0]) * 180 / M_PI;
	int i, j;

	x->numanchors = 0;
	/* toward the landing (Billy's hook went for the walkway he was flying to) */
	for (i = 0; i < 3; i++)
		for (j = 0; j < 3; j++)
			IGX_AnchorTry(x, pitches[j], landyaw + yaws[i], 300, IGA_PADTOP);
	/* and along the route past it */
	if (hasroute)
		for (j = 0; j < 3; j++)
			IGX_AnchorTry(x, pitches[j], routeyaw, 300, IGA_PADTOP);
}

static float IGX_ClassMul(int cls)
{
	if (cls == IGA_PADTOP) return LibVarValue("ig_planpadmul", "0.3");
	if (cls == IGA_CLIMB) return LibVarValue("ig_planclimbmul", "0.2");
	if (cls == IGA_ROUTE) return LibVarValue("ig_planroutemul", "0.5");
	if (cls == IGA_FAR) return LibVarValue("ig_planfarmul", "1");
	if (cls == IGA_TURN) return LibVarValue("ig_planturnmul", "0.5");
	return cls == IGA_SLING ? LibVarValue("ig_planslingmul", "0.3") :
		   cls == IGA_UP ? LibVarValue("ig_planupmul", "1") : LibVarValue("ig_plansidemul", "2");
}

/* ------------------------------------------------------------- the plan */

int IG_PlanOn(void)
{
	return trap_Cvar_VariableIntegerValue("ig_plan") != 0;	/* ig-0.5: with or without the hook (no hook: x.canfire 0, runs and hops) */
}

static void IGX_Flick(bot_state_t *bs, const vec3_t view)
{
	int i;

	if (bs->client >= 0 && bs->client < MAX_CLIENTS) {
		igp_state[bs->client].viewset = FloatTime();
		VectorCopy(view, igp_state[bs->client].view);
	}
	VectorCopy(view, bs->ideal_viewangles);
	bs->flags |= BFL_IDEALVIEWSET;
	for (i = 0; i < 2; i++) {
		bs->viewangles[i] = AngleMod(view[i]);
		bs->viewanglespeed[i] = 0;
	}
}

static int		igp_padmode;	/* IG_Plan called by IG_PlanPadTop: a pad flight */
static vec3_t	igp_padland, igp_padtoland;
static int		igp_padroute;

static float IGX_HSpeed(bot_state_t *bs)
{
	return sqrt(bs->cur_ps.velocity[0] * bs->cur_ps.velocity[0] + bs->cur_ps.velocity[1] * bs->cur_ps.velocity[1]);
}

int IG_Plan(bot_state_t *bs, bot_goal_t *goal, bot_moveresult_t *mr)
{
	igx_t x;
	igopt_t opts[PLAN_MAXOPT];
	int n = 0, i, best = -1, pick, c = bs->client, ground, ours, k, groundhop, urge;
	float bestcost = 1e9f, total, r, w[PLAN_MAXOPT];
	vec3_t eye, routedir, hookpos;
	igpm_t pm;
	igin_t in;

	if (c >= 0 && c < MAX_CLIENTS) IGX_NewMapCheck(c);
	if (!IG_PlanOn() || c < 0 || c >= MAX_CLIENTS || BotIsDead(bs) || !goal || !goal->areanum) return 0;
	{	/* water and ladders: route hooks only, when there is a hook (ig_planwater) */
	/* not IG_CanFireHook: just after a fire it waits, and a hooked bot handed to
	 * the stock ladder climb hung on its hook for a minute (q2ctf1) */
	int hookonly = 0, planwater = LibVarValue("ig_planwater", "1") && LibVarValue("bot_grapple", "0");
	/* on a ladder the ladder travel climbs (it faces the ladder, ig_ladder): the
	 * planner took the bot for airborne and air-strafed it, the view swinging
	 * left and right up q2ctf1's ladders (ig_planladder 0 = as before) */
	if (LibVarValue("ig_planladder", "1")) {
		vec3_t o; int la;
		VectorCopy(bs->cur_ps.origin, o);
		la = AAS_PointAreaNum(o);
		if (la > 0 && AAS_AreaLadder(la)) { if (!planwater) return 0; hookonly = 1; }
		/* ...and lining up for one: the route's next step a ladder starting near */
		if (la > 0) {
			int tt2, rn2;
			aas_reachability_t lr;
			if (AAS_AreaRouteToGoalArea(la, o, goal->areanum, bs->tfl, &tt2, &rn2) && rn2) {
				AAS_ReachabilityFromNum(rn2, &lr);
				if ((lr.traveltype & TRAVELTYPE_MASK) == TRAVEL_LADDER && Distance(o, lr.start) < LibVarValue("ig_planladderdist", "200")) {
					if (!planwater) return 0;
					hookonly = 1;
				}
			}
		}
	}
	/* a ladder beside a drop, the bot off the rim (q2ctf1's shaft down to the water, Billy hooks
	 * straight down): the drop's logic, not the ladder's stock descent (ig_planladderdrop), once
	 * falling (vz < -150) or, on its way down the route, airborne at all (ig_planladderair) -- the
	 * stock descent took the bot for on the ladder (its areas reach over the top), backed it up and
	 * pressed jump, back onto the rim. (On the rim itself both were tried and lost: the drop's hooks
	 * from the ground pull into the lip, and a straight run off it too, 2026-11-29.) */
	if (hookonly == 1 && LibVarValue("ig_planladderdrop", "1") && !(AAS_PointContents(bs->origin) & CONTENTS_WATER) &&
		bs->cur_ps.groundEntityNum == ENTITYNUM_NONE) {
		int mt = mr->traveltype & TRAVELTYPE_MASK;
		if (bs->cur_ps.velocity[2] < -150 || (LibVarValue("ig_planladderair", "1") && (mt == TRAVEL_WALKOFFLEDGE || mt == TRAVEL_JUMP)))
			hookonly = 0;
	}
	if (planwater && ((AAS_PointContents(bs->origin) & CONTENTS_WATER) || (LibVarValue("ig_planwaterstall", "0") && AAS_Swimming(bs->origin)))) {
		/* (afloat at the surface, the origin just above the water, counts: the stall below was all such)
		 * stalled in water (libvar ig_planwaterstall, off; Billy, 2026-12-06: bots stuck): within 32 units for that many
		 * seconds, the stock swim for 2 s -- on q2ctf1's middle pool ledge the water hooks pinned bots to the ceiling,
		 * let go and fired again, 12-18 s at 0 u/s (6 matches: 10 stalls; none with the planner off) */
		static float wslow[MAX_CLIENTS], wfree[MAX_CLIENTS];
		static vec3_t wat[MAX_CLIENTS];
		float ws = LibVarValue("ig_planwaterstall", "0"), now = FloatTime();
		if (ws > 0) {
			if (now < wfree[c] && now > wfree[c] - 3) return 0;
			/* by place, not speed: afloat, the bots bobbed at 0-57 u/s */
			if (Distance(bs->origin, wat[c]) >= 32 || now < wslow[c]) { wslow[c] = now; VectorCopy(bs->origin, wat[c]); }
			else if (now - wslow[c] > ws) {
				wslow[c] = now; wfree[c] = now + 2;
				if (igp_state[c].hookout) trap_EA_Command(c, LibVarGetString("cmd_grappleoff"));
				igp_state[c].hookout = 0; igp_state[c].active = 0;
				BotAI_Print(PRT_MESSAGE, "ig: water stall %d at %.0f %.0f %.0f: the stock swim 2 s\n", c, bs->origin[0], bs->origin[1], bs->origin[2]);
				return 0;
			}
		}
		hookonly = 1;
	}
	if (planwater && !hookonly) {
		int mt = mr->traveltype & TRAVELTYPE_MASK;
		if (mt == TRAVEL_SWIM || mt == TRAVEL_WATERJUMP || mt == TRAVEL_LADDER) hookonly = 1;
	}
	/* a drop that hurts (Billy, 2026-11-29: same routes, but grapple down to the
	 * ground instead of falling): the route's walk off a ledge or jump down, or
	 * already falling hard -- the stock move handed the whole drop to the fall.
	 * Hooks at the floor below against the stock drop priced with its damage */
	if (!hookonly && LibVarValue("ig_plandrop", "1") && LibVarValue("bot_grapple", "0")) {
		int mt = mr->traveltype & TRAVELTYPE_MASK;
		float hs = sqrt(bs->cur_ps.velocity[0] * bs->cur_ps.velocity[0] + bs->cur_ps.velocity[1] * bs->cur_ps.velocity[1]);
		/* fast already: fly it -- forcing a hook on a carrier at speed cost it (q2ctf1 344 -> 309 u/s) */
		if (hs >= LibVarValue("ig_plandropspeed", "400") && !igp_state[c].dropseq) ;	/* (a drop begun on the hook stays one till down) */
		else if (mt == TRAVEL_WALKOFFLEDGE || mt == TRAVEL_JUMP) hookonly = 2;
		else if (bs->cur_ps.groundEntityNum == ENTITYNUM_NONE && bs->cur_ps.velocity[2] < -150) {
			/* falling: only over a real drop -- the way down from every hop is not one, and
			 * handing those to the stock move took the planner's air steering away
			 * (q2ctf1: carriers 343 -> 294 u/s) */
			hookonly = 3;	/* decided with the fall simulated, once x is set (IGX_DropAhead) */
		}
	}
	igp_lastplan[c] = FloatTime();
	if (FloatTime() - igp_state[c].decided < 0.001f) {		/* decided this think already: the same again */
		if (igp_state[c].setmove) EA_IGMove(c, igp_state[c].wish, 400, igp_state[c].jump, 0);
		if (FloatTime() - igp_state[c].viewset < 0.001f) IGX_Flick(bs, igp_state[c].view);
		return igp_state[c].ret;
	}
	igp_state[c].decided = FloatTime();
	if (goal != &igp_state[c].goal) { igp_state[c].goal = *goal; igp_state[c].goaltime = FloatTime(); }
	igp_state[c].ret = 0;
	igp_state[c].setmove = 0;
	Com_Memset(&x, 0, sizeof(x));
	x.bs = bs;
	x.hookonly = hookonly;
	if (x.hookonly == 3) x.hookonly = 0;	/* the fall's own test comes below, once the goal is known */
	x.fallcheck = hookonly == 3;
	}
	x.goalarea = goal->areanum;
	x.goal = goal;
	VectorCopy(goal->origin, x.goalorg);
	if (x.fallcheck && IGX_DropAhead(&x)) x.hookonly = 2;	/* falling, and the fall lands well below: a drop */
	x.tfl = bs->tfl | IG_FastJumpTfl(bs->client, bs->cur_ps.velocity);	/* IG-47 */
	/* IG-47: the planner plans with momentum jumps from ig_fastjumpplan u/s
	 * (250, Billy's ztn2dm3 ledge: 0 = only when the route has them), so it builds the speed toward
	 * one coming up; its simulation proves the jump or rules it out */
	if (LibVarValue("ig_fastjumps", "0") && LibVarValue("ig_fastjumpplan", "250") > 0 && IG_FastJumpAllowed(bs->client) &&
		sqrt(bs->cur_ps.velocity[0] * bs->cur_ps.velocity[0] + bs->cur_ps.velocity[1] * bs->cur_ps.velocity[1]) >= LibVarValue("ig_fastjumpplan", "250"))
		x.tfl |= TFL_STRAFEJUMP;
	if (trap_Cvar_VariableIntegerValue("ig_plandebug") == 2) {
		vec3_t o2; int a2;
		VectorCopy(bs->cur_ps.origin, o2); a2 = AAS_PointAreaNum(o2);
		BotAI_Print(PRT_MESSAGE, "igfj %d tfl %x fast %d area %d goal %d tt %d ttfast %d v %.0f\n", bs->client, x.tfl, (x.tfl & TFL_STRAFEJUMP) != 0, a2, x.goalarea,
			a2 ? AAS_AreaTravelTimeToGoalArea(a2, o2, x.goalarea, bs->tfl) : -1, a2 ? AAS_AreaTravelTimeToGoalArea(a2, o2, x.goalarea, bs->tfl | TFL_STRAFEJUMP) : -1, VectorLength(bs->cur_ps.velocity));
	}
	x.jumpland = trap_Cvar_VariableIntegerValue("ig_jumpland");
	x.canfire = IG_CanFireHook(c) && LibVarValue("bot_grapple", "0");	/* no hook in the mode (bot_grapple 0): runs and hops only */
	x.flow = LibVarValue("ig_planflow", "0.2");
	x.strafeskill = IG_StrafeSkill(bs);
	{	/* once per bot and map: its strafe skill, for the logs */
		static int shown[MAX_CLIENTS];
		static float lastt;
		int k2;
		char name[MAX_NETNAME];

		if (FloatTime() < lastt) for (k2 = 0; k2 < MAX_CLIENTS; k2++) shown[k2] = 0;
		lastt = FloatTime();
		if (!shown[c]) {
			shown[c] = 1;
			ClientName(c, name, sizeof(name));
			BotAI_Print(PRT_MESSAGE, "ig: strafeskill %d %.2f %s\n", c, x.strafeskill, name);
		}
	}
	urge = IG_PlanRepositionUrge(c);
	x.pullfloor = LibVarValue("ig_planpullfloor", "0.25");
	/* a slingshot is flown with Billy's finish -- let go before the floor,
	 * hop the landing -- so the anchors whose line has room to hop score best */
	x.slinghop = LibVarValue("ig_planslinghop", "1") != 0;
	x.hookcost = LibVarValue("ig_planhookcost", "0.5") * (1.6f - IG_PlanAffinity(bs)) / (1.6f - 0.55f);
	/* Billy, watching his q2rdm11 pad route drilled: one hook to start the speed, then strafe jumps to keep it. Carrying speed,
	 * a hook must gain a lot to beat hopping on: above 450 u/s across its price
	 * grows, x2.7 at 700, x4 at 900 (ig_planfasthook 0: off). Not in a pad's
	 * flight, which starts slow. */
	if (!igp_padmode && LibVarValue("ig_planfasthook", "1")) {
		float hs = IGX_HSpeed(bs);

		if (hs > 450) x.hookcost *= 1 + (hs - 450) / LibVarValue("ig_planfasthookdiv", "150");
	}
	VectorCopy(bs->viewangles, x.lastview);
	if (x.lastview[PITCH] > 180) x.lastview[PITCH] -= 360;
	if (igp_state[c].flicktime > 0 && FloatTime() - igp_state[c].flicktime < 0.15f && FloatTime() - igp_state[c].flicktime > 0.001f)
		VectorCopy(igp_state[c].flickview, x.lastview);

	VectorCopy(bs->cur_ps.origin, eye);
	eye[2] += bs->cur_ps.viewheight;
	x.hook = IG_OwnHook(eye, VectorLength(bs->cur_ps.velocity), hookpos);
	VectorCopy(hookpos, x.hookpos);
	if (x.hook == 1) {
		if (igp_state[c].hookout) VectorCopy(igp_state[c].firedir, x.hookdir);	/* ours: we know where it went */
		else {
			VectorSubtract(hookpos, eye, x.hookdir);
			VectorNormalize(x.hookdir);
		}
	}
	ground = bs->cur_ps.groundEntityNum != ENTITYNUM_NONE;
	ours = igp_state[c].active || (x.hook && igp_state[c].hookout);
	/* a pull that goes nowhere: let go. Slash hung 6 minutes on a route hook at
	 * q2ctf1's red pipe mouth, wedged against its lip (2026-11-29): the
	 * simulation had the pull moving him, so every think held on, and the stuck
	 * watchdog spares a hooked bot. Still under ig_planhookstuck (0.6) s */
	if (x.hook == 2 && igp_state[c].hookout && VectorLength(bs->cur_ps.velocity) < 30) {
		if (!igp_state[c].hookstill || igp_state[c].hookstill > FloatTime()) igp_state[c].hookstill = FloatTime();
		else if (FloatTime() - igp_state[c].hookstill > LibVarValue("ig_planhookstuck", "0.6")) {
			BotAI_Print(PRT_MESSAGE, "ig: hook stuck %d let go at %.0f %.0f %.0f after %.1f s\n", c, bs->origin[0], bs->origin[1], bs->origin[2], FloatTime() - igp_state[c].hookstill);
			trap_EA_Command(c, LibVarGetString("cmd_grappleoff"));
			igp_state[c].hookout = 0;
			igp_state[c].active = 0;
			igp_state[c].hookstill = 0;
			return 0;
		}
	} else igp_state[c].hookstill = 0;
	if (!x.hook) { igp_state[c].hookout = 0; igp_state[c].holdland = 0; }
	if (ground && !x.hook) igp_state[c].active = 0;
	/* landed since the last think with a landing hop pending: hop now, at
	 * most one 50 ms step late (a let-go just above the floor lands inside
	 * the let-go's own think) -- then it is done */
	groundhop = ground && igp_state[c].landhop && !x.hook;
	if (ground) igp_state[c].landhop = 0;
	if (ground && !x.hook) igp_state[c].dropseq = 0;
	if (x.hookonly != 2 && !igp_state[c].dropseq) igp_state[c].dropdice = 0;	/* a new drop rolls again */
	else if (x.hookonly == 2 && !igp_state[c].dropdice) {
		igp_state[c].dropdice = 1;
		igp_state[c].dropceil = random() < LibVarValue("ig_plandropceilchance", "0.2");
	}
	x.dropseq = igp_state[c].dropseq && !ground;
	if (ground) igp_state[c].padfired = 0;

	/* IG-40 climbs: a grapple route within reach on the route, climbed by the planner */
	IGX_FindClimb(&x, bs->origin);
	if (trap_Cvar_VariableIntegerValue("ig_plandebug") == 9) {	/* the goal and the route's next step */
		int rarea = BotPointAreaNum(bs->origin), rtt = 0, rrn = 0;
		aas_reachability_t rr;
		if (rarea && AAS_AreaRouteToGoalArea(rarea, bs->origin, goal->areanum, x.tfl, &rtt, &rrn) && rrn) {
			AAS_ReachabilityFromNum(rrn, &rr);
			BotAI_Print(PRT_MESSAGE, "igroute %d %s at %.0f %.0f %.0f area %d goal %.0f %.0f %.0f area %d tt %d next %d type %d to %.0f %.0f %.0f\n", c,
				bs->ainode == AINode_Seek_LTG ? "ltg" : bs->ainode == AINode_Seek_NBG ? "nbg" : "other",
				bs->origin[0], bs->origin[1], bs->origin[2], rarea, goal->origin[0], goal->origin[1], goal->origin[2], goal->areanum, rtt, rrn,
				rr.traveltype & TRAVELTYPE_MASK, rr.end[0], rr.end[1], rr.end[2]);
		} else BotAI_Print(PRT_MESSAGE, "igroute %d %s at %.0f %.0f %.0f area %d goal %.0f %.0f %.0f area %d no route\n", c,
				bs->ainode == AINode_Seek_LTG ? "ltg" : bs->ainode == AINode_Seek_NBG ? "nbg" : "other",
				bs->origin[0], bs->origin[1], bs->origin[2], rarea, goal->origin[0], goal->origin[1], goal->origin[2], goal->areanum);
	}
	/* what the planner does not plan: the stock movement's */
	if (!igp_padmode && !ours && !x.hookonly && (((mr->traveltype & TRAVELTYPE_MASK) != TRAVEL_WALK &&
								   !(x.climbrn && (mr->traveltype & TRAVELTYPE_MASK) == TRAVEL_GRAPPLEHOOK)) ||
				  (mr->flags & (MOVERESULT_MOVEMENTVIEWSET | MOVERESULT_WAITING | MOVERESULT_ONTOPOFOBSTACLE)))) {
		if (trap_Cvar_VariableIntegerValue("ig_plandebug") == 2)
			BotAI_Print(PRT_MESSAGE, "igret %d stock travel %d flags %d ground %d speed %.0f\n", c, mr->traveltype & TRAVELTYPE_MASK, mr->flags, ground, IGX_HSpeed(bs));
		return 0;
	}
	if (x.hook && !igp_state[c].hookout) {		/* a climb route's hook: not ours */
		if (trap_Cvar_VariableIntegerValue("ig_plandebug") == 2 && igp_state[c].landhop)
			BotAI_Print(PRT_MESSAGE, "iglh %d stepped back: a hook not ours, sticky %d\n", c, igp_state[c].landhop);
		return 0;
	}
	if (AAS_PointContents(bs->origin) & (CONTENTS_LAVA | CONTENTS_SLIME)) return 0;
	if (!x.hookonly && (AAS_PointContents(bs->origin) & CONTENTS_WATER)) return 0;
	if (x.hookonly && !x.hook && !ours && !x.canfire) return 0;

	IGX_Start(&x, &pm);
	if (igp_padmode) {		/* a pad flight: the route from where the pad lands it */
		vec3_t up;
		int la;

		VectorCopy(igp_padland, up);
		up[2] += 16;
		la = AAS_PointAreaNum(up);
		VectorSubtract(igp_padland, bs->origin, igp_padtoland);
		igp_padtoland[2] = 0;
		VectorNormalize(igp_padtoland);
		igp_padroute = la && IGX_RouteDir(&x, up, la, routedir);
		if (!igp_padroute) {
			/* the landing's own area has no step (it is the goal's, say): toward the goal, else the landing */
			VectorSubtract(goal->origin, igp_padland, routedir);
			routedir[2] = 0;
			if (VectorNormalize(routedir) < 64) VectorCopy(igp_padtoland, routedir);
			else igp_padroute = 1;
		}
	} else if ((IGX_LookAhead(&x, pm.org, pm.area), IGX_JumpKeep(&x), IGX_RouteOn(&x), !IGX_RouteDir(&x, pm.org, pm.area, routedir))) {
		if (!ours) return 0;
		VectorSet(routedir, bs->cur_ps.velocity[0], bs->cur_ps.velocity[1], 0);
		if (VectorNormalize(routedir) < 1) return 0;
	}

	/* the options from here */
#define OPT(K, H, J0, A, F, R, L) do { if (n < PLAN_MAXOPT) { igopt_t *o_ = &opts[n++]; o_->kind = K; o_->hop = H; o_->hookmul = 1; o_->landhop = 0; o_->wallhit = 0; \
	o_->jump0 = J0; o_->anchor = A; o_->fire = F; o_->relafter = R; o_->letgo = L; o_->holdland = 0; o_->lead = 0; } } while (0)
	if (x.hook) {
		/* a hook of ours still flying, just fired: held until it bites (Billy
		 * commits; the bots let go of 40% of their lip slingshots before the
		 * bite, the hook wasted) -- unless every hold is bad (below: best < 0) */
		/* ...for at least ig_planhookcommit, and as long as the hook needs to
		 * reach its anchor: LMCTF's flies at 800 u/s, half OSP's, so a climb
		 * anchor 400 out took 0.5 s and the planner let go of it mid-flight
		 * (16% of its LMCTF climbs never bit, OSP 5%) */
		float commit = LibVarValue("ig_planhookcommit", "0.4"), reach;
		vec3_t ad;
		VectorSubtract(igp_state[c].anchor, bs->eye, ad);
		reach = VectorLength(ad) / LibVarValue("ig_hookfly", "1600") + LibVarValue("ig_planhookcommitpad", "0.15");
		if (reach > commit && reach < 2) commit = reach;
		int committed = x.hook == 1 && igp_state[c].hookout &&
						FloatTime() - igp_state[c].firetime < commit && FloatTime() >= igp_state[c].firetime;
		/* a grapple-down of ours (Billy's three): hold it until down, then let go */
		if (igp_state[c].hookout && igp_state[c].holdland) {
			if (ground) {
				trap_EA_Command(c, LibVarGetString("cmd_grappleoff"));
				igp_state[c].hookout = 0;
				igp_state[c].holdland = 0;
				igp_state[c].active = 0;
				return 0;
			}
			committed = 1;	/* no let-go options */
		}
		if (!committed) {
			OPT(PO_LETGO, 0, 0, -1, -1, 0, 1);
			{ OPT(PO_LANDHOP, 0, 0, -1, -1, 0, 1); opts[n - 1].landhop = 1; }	/* let go, hop the landing */
			OPT(PO_LETGOHOP, 1, 0, -1, -1, 0, 1);
		}
		if (igp_state[c].hookout && igp_state[c].holdland) { OPT(PO_HOLD, 0, 0, -1, -1, 0, 0); opts[n - 1].holdland = 1; }
		else for (k = 1; k <= 4; k++) OPT(PO_HOLD, 0, 0, -1, -1, k * k == 16 ? 8 : k, 0);	/* 1, 2, 3, 8 thinks */
		/* T3, the pull hop: hop off the floor while the hook drags (friction eats the pull) */
		if (ground) for (k = 2; k <= 3; k++) OPT(PO_HOLDHOP, 1, 0, -1, -1, k, 0);
	} else {
		/* Billy: bots hopped in place with nowhere to go; jumps should serve movement. A hop from a standstill gains nothing (the
		 * ground accelerates faster than the air), yet scored near the run and was
		 * picked now and then -- after a respawn, say. On the ground, hops only
		 * when already moving (ig_planhopmin u/s across, default 250). */
		int hopok = !igp_padmode && !x.hookonly && (!ground || IGX_HSpeed(bs) >= LibVarValue("ig_planhopmin", "250"));

		OPT(PO_RUN, 0, 0, -1, -1, 0, 0);
		if (hopok) OPT(PO_HOP, 1, ground, -1, -1, 0, 0);
		if (!x.hookonly && (!ground || groundhop) && (hopok || (igp_padmode && igp_state[c].padfired))) { OPT(PO_LANDHOP, 0, 0, -1, -1, 0, 0); opts[n - 1].landhop = 1; }	/* hop the (next) landing; after a pad-top slingshot too */
		/* flicked onto an anchor last think: it can go now (a grapple-down stays one) */
		if (igp_state[c].anchorset && FloatTime() - igp_state[c].flicktime < 0.15f &&
			FloatTime() - igp_state[c].flicktime > 0.001f && x.canfire) {
			{ OPT(PO_FIRE, 0, 0, -1, 0, igp_state[c].flickhold ? 0 : 3, 0); opts[n - 1].hookmul = IGX_ClassMul(igp_state[c].anchorclass);
			  opts[n - 1].landhop = igp_state[c].flickhold ? 0 : x.slinghop; opts[n - 1].holdland = igp_state[c].flickhold; }
		}
		if (x.hookonly) {	/* water or a ladder: the stock swim or climb, or a hook along the route; a drop: hooks down */
			x.numanchors = 0;
			if (x.hookonly == 2 && !IGX_DropAhead(&x)) { igp_state[c].active = 0; return 0; }	/* no real drop: as before */
			if (x.hookonly == 1 && x.canfire) IGX_RouteAnchors(&x, 1);
			{	int nr = x.numanchors, ns = 0;
				for (i = 0; i < nr; i++)
					for (k = 0; k < 3; k++) { if (k == 2 && i >= 6) break; OPT(PO_SLING, 0, 0, i, 1, k == 0 ? 3 : k == 1 ? 8 : 15, 0); opts[n - 1].hookmul = IGX_ClassMul(x.anchorclass[i]); }	/* (r15 for the first six: room for the water fan) */
				/* a drop (Billy, spot 2 of his q2ctf1 demo): always on the hook somewhere --
				 * a slingshot to a wall ahead, or a jump off and a grapple-down */
				if (x.hookonly == 2 && x.canfire) {
					IGX_Anchors(&x, routedir);
					ns = x.numanchors;
					for (i = nr; i < ns; i++) { OPT(PO_SLING, 0, ground, i, 1, 3, 0); opts[n - 1].hookmul = IGX_ClassMul(x.anchorclass[i]); opts[n - 1].landhop = x.slinghop; }
				} else ns = nr;
				{	int dropnow = x.canfire && (x.hookonly == 2 || IGX_DropAhead(&x));
				if (dropnow) IGX_DropAnchors(&x, routedir);	/* down a shaft too */
				for (i = ns; i < x.numanchors; i++) {	/* grapple-downs: held through the landing; off a jump too */
					if (x.anchornz[i] < -0.7f) {	/* the ceiling over it: a slingshot, let go to fly on */
						OPT(PO_SLING, 0, ground, i, 1, 3, 0); opts[n - 1].hookmul = IGX_ClassMul(x.anchorclass[i]); opts[n - 1].landhop = x.slinghop;
						continue;
					}
					OPT(PO_SLING, 0, 0, i, 1, 0, 0); opts[n - 1].hookmul = IGX_ClassMul(x.anchorclass[i]); opts[n - 1].holdland = 1;
					if (ground) { OPT(PO_SLING, 0, 1, i, 1, 0, 0); opts[n - 1].hookmul = IGX_ClassMul(x.anchorclass[i]); opts[n - 1].holdland = 1; }
				}
				if (dropnow) IGX_LANDOPTS();
				}
			}
		} else if (igp_padmode) {
			/* the top of the arc, once a flight (Billy fired falling at 214) */
			if (x.canfire && !igp_state[c].padfired && bs->cur_ps.velocity[2] < LibVarValue("ig_planpadtopvz", "150")) {
				IGX_PadAnchors(&x, routedir, igp_padtoland, igp_padroute);
				for (i = 0; i < x.numanchors; i++)
					{ OPT(PO_SLING, 0, 0, i, 1, 3, 0); opts[n - 1].hookmul = IGX_ClassMul(x.anchorclass[i]); opts[n - 1].landhop = x.slinghop; }
			}
		} else if (x.canfire) {
			int nland;

			IGX_Anchors(&x, routedir);
			nland = x.numanchors;
			IGX_RouteAnchors(&x, 1);		/* the route ahead swims or climbs: hooks along it too */
			for (i = nland; i < x.numanchors; i++)
				{ OPT(PO_SLING, 0, ground, i, 1, 8, 0); opts[n - 1].hookmul = IGX_ClassMul(x.anchorclass[i]); }
			{	int nd = x.numanchors;	/* a drop ahead: grapple-downs, held through the landing */
				IGX_DropAnchors(&x, routedir);
				for (i = nd; i < x.numanchors; i++) {
					if (x.anchornz[i] < -0.7f) { OPT(PO_SLING, 0, ground, i, 1, 3, 0); opts[n - 1].hookmul = IGX_ClassMul(x.anchorclass[i]); opts[n - 1].landhop = x.slinghop; continue; }
					OPT(PO_SLING, 0, ground, i, 1, 0, 0); opts[n - 1].hookmul = IGX_ClassMul(x.anchorclass[i]); opts[n - 1].holdland = 1;
				}
				if (LibVarValue("ig_plandropland", "0") && IGX_DropAhead(&x)) IGX_LANDOPTS();	/* off the jump: still on its way */
			}
			for (i = 0; i < nland; i++) {
				OPT(PO_SLING, 0, ground, i, 1, 3, 0); opts[n - 1].hookmul = IGX_ClassMul(x.anchorclass[i]); opts[n - 1].landhop = x.slinghop;
				/* IG-47, Billy's lip slingshot (ztn2dm3, 2026-11-28): a bite held
				 * one frame, let go at 943 u/s 130 units short of the anchor */
				if (x.anchorlip[i]) { OPT(PO_SLING, 0, ground, i, 1, 1, 0); opts[n - 1].hookmul = IGX_ClassMul(x.anchorclass[i]); opts[n - 1].landhop = x.slinghop; }
			}
		}
	}
#undef OPT

	/* no hooks away from home for a carrier (libvar ig_planfcback, off; Billy, 2026-12-06: the carrier went down the
	 * ramp, then back toward their base): the score reads where a 1-2 s simulation ends, speed counting for a lot, and
	 * fast hooks the wrong way won -- 14 of 35 carrier turn-backs in 3 q2ctf1 matches were hooks of 400+ units away
	 * from home (a 915-unit ceiling hook took one 1100 units back), most of the rest item detours flown the same way.
	 * More than 3 s from home (the standoff roams nearer), a hook whose simulation ends with home more than
	 * ig_planfcback (in 1/100 s) farther than now is out */
	int fcarea = 0, fcnow = 0;
	float fcback = LibVarValue("ig_planfcback", "0");
	if (fcback > 0 && gametype == GT_CTF && BotCTFCarryingFlag(bs)) {
		bot_goal_t *own = BotTeam(bs) == TEAM_RED ? &ctf_redflag : &ctf_blueflag;
		int sa = AAS_PointAreaNum(bs->origin);
		if (own->areanum > 0 && sa > 0 && (fcnow = AAS_AreaTravelTimeToGoalArea(sa, bs->origin, own->areanum, x.tfl)) > 300) fcarea = own->areanum;
	}
	for (i = 0; i < n; i++) {
		vec3_t keepview;

		VectorCopy(x.lastview, keepview);
		IGX_Simulate(&x, &opts[i]);
		if (fcarea && opts[i].ok && (opts[i].kind == PO_SLING || opts[i].kind == PO_FIRE)) {
			int ea = AAS_PointAreaNum(opts[i].endorg), ett = ea == fcarea ? 1 : ea > 0 ? AAS_AreaTravelTimeToGoalArea(ea, opts[i].endorg, fcarea, x.tfl) : 0;
			if (ett <= 0 || ett > fcnow + fcback) opts[i].ok = 0;
		}
		VectorCopy(keepview, x.lastview);
		/* water or a ladder: "run" is the stock swim or climb, which the
		 * simulation does not fly -- priced by the route's own time from here */
		if (x.hookonly && opts[i].kind == PO_RUN) {
			int sa = AAS_PointAreaNum(bs->origin), stt = sa == x.goalarea ? 1 : sa > 0 ? AAS_AreaTravelTimeToGoalArea(sa, bs->origin, x.goalarea, x.tfl) : 0;

			opts[i].ok = stt > 0;
			if (x.hookonly == 2) opts[i].cost = stt * 0.01f - LibVarValue("ig_plandropmargin", "0.1") + IGX_FallPrice(&x, IGX_StockDropDamage(&x));
			else opts[i].cost = stt * 0.01f - LibVarValue("ig_planwatermargin", "0.3") + IGX_LadderPen(&x, bs->origin, sa)
				+ (AAS_PointContents(bs->origin) & CONTENTS_WATER ? 0 : LibVarValue("ig_planstockpen", "1"));	/* by a ladder, dry: the stock move is slower than its navigation time (q2ctf1's shaft rim: 0.7 priced, 1.6 s taken) */
		}
		if (!opts[i].ok) continue;
		/* the option under way gets the benefit of the doubt */
		/* a bot that snapped its view onto a spot hooks it: flicks that came
		 * to nothing were half of them in v1, a view twitching at walls */
		/* a reposition urged (a kill, two misses): hook away now (IG-10's
		 * travelling half, which the old slingshot step did and the planner
		 * had dropped -- the urge waited for the next fight instead) */
		if (urge && (opts[i].kind == PO_SLING || opts[i].kind == PO_FIRE)) opts[i].cost -= 0.5f;
		/* a grapple-down is worth its controlled landing, not only its time (Billy's
		 * three on q2ctf1 were ~0.2 s slower than falling): ig_plandropbonus s */
		if (opts[i].holdland && !x.hook) opts[i].cost -= LibVarValue("ig_plandropbonus", "0.2");
		/* now and then a ceiling hook off the drop (Billy, spot 2), its follow-up held to the
		 * drop's reach: one drop in ig_plandropceilchance (0.2) the bot fancies the ceiling,
		 * which is slower here (3.8 s against 1.7 for the floor), so the edge is large */
		if (x.hookonly == 2 && !x.hook && igp_state[c].dropceil && opts[i].kind == PO_SLING && opts[i].anchor >= 0 && x.anchornz[opts[i].anchor] < -0.7f)
			opts[i].cost -= LibVarValue("ig_plandropceil", "2.5");
		if (opts[i].kind == PO_FIRE) opts[i].cost -= PLAN_COMMIT;
		/* a landing hop decided (every let-go decides one) is a promise too,
		 * kept through the simulation: forced presses instead doubled the
		 * wall hits and raised the lava trips */
		else if (opts[i].kind == PO_LANDHOP && (igp_state[c].landhop || groundhop)) opts[i].cost -= PLAN_COMMIT;
		/* in the air with speed, the landing is hopped as a habit (Billy hops
		 * every one; the planner's "run" handed the flight to the stock move,
		 * which never hops: 808 -> 302 u/s on the walkway). ig_planlandhopbonus */
		else if (opts[i].kind == PO_LANDHOP && !ground && IGX_HSpeed(bs) >= 400) opts[i].cost -= LibVarValue("ig_planlandhopbonus", "0.25");
		else if (opts[i].kind == igp_state[c].kind ||
				 (opts[i].kind == PO_HOLDHOP && igp_state[c].kind == PO_HOLD) || (opts[i].kind == PO_HOLD && igp_state[c].kind == PO_HOLDHOP))
			opts[i].cost -= PLAN_KEEP;
		if (opts[i].cost < bestcost) {
			bestcost = opts[i].cost;
			best = i;
		}
	}
	/* a drop: the walk-off only if no hook works -- where the walk-off would hurt (Billy's spot 2).
	 * Where it would not (spot 1, the drop beside the red flag that every carrier takes) the
	 * planner picks the faster: forcing the hook there cost the flag runs 27 -> 19% captured */
	if (x.hookonly == 2 && !x.hook && LibVarValue("ig_plandropalways", "1") &&
		(!LibVarValue("ig_plandropalwayshurt", "1") || IGX_StockDropDamage(&x) > 0)) {
		int anyhook = 0;
		/* a hook that goes down (ig_plandropdownonly): one ending ig_plandropmin/2 below at least -- the
		 * forced pick had taken a slingshot back the way the bot came, and hooks pulled into the lip */
		float downz = bs->origin[2] - LibVarValue("ig_plandropmin", "150") * 0.5f;
		int downonly = LibVarValue("ig_plandropdownonly", "1");
#define IGX_DOWNHOOK(o) ((o).ok && ((o).kind == PO_SLING || (o).kind == PO_FIRE) && (!downonly || (o).endorg[2] < downz))
		for (i = 0; i < n; i++) if (IGX_DOWNHOOK(opts[i])) anyhook = 1;
		if (anyhook) {
			best = -1; bestcost = 1e9f;
			for (i = 0; i < n; i++) {
				if (!IGX_DOWNHOOK(opts[i])) { opts[i].ok = 0; continue; }	/* out of the near-best pick too */
				if (opts[i].cost < bestcost) { bestcost = opts[i].cost; best = i; }
			}
		}
#undef IGX_DOWNHOOK
	}
	if ((trap_Cvar_VariableIntegerValue("ig_plandebug") == 5 && !ground && IGX_HSpeed(bs) >= 500) || trap_Cvar_VariableIntegerValue("ig_plandebug") == 6) {	/* every option, flying fast (6: always) */
		BotAI_Print(PRT_MESSAGE, "igopts %d at %.0f %.0f %.0f v %.0f n %d best %d:", c, bs->origin[0], bs->origin[1], bs->origin[2], IGX_HSpeed(bs), n, best);
		for (i = 0; i < n; i++)
			if (opts[i].anchor >= 0)
				BotAI_Print(PRT_MESSAGE, " %s/%s@%.0f,%.0f,%.0f(p%.0f,r%d)=%s%.2f/d%.0f", po_names[opts[i].kind], iga_names[x.anchorclass[opts[i].anchor]], x.anchors[opts[i].anchor][0], x.anchors[opts[i].anchor][1], x.anchors[opts[i].anchor][2], x.anchorview[opts[i].anchor][PITCH], opts[i].relafter, opts[i].ok ? "" : "X", opts[i].cost, opts[i].falldmg);
			else BotAI_Print(PRT_MESSAGE, " %s=%s%.2f/d%.0f", po_names[opts[i].kind], opts[i].ok ? "" : "X", opts[i].cost, opts[i].falldmg);
		BotAI_Print(PRT_MESSAGE, "\n");
	}
	if (trap_Cvar_VariableIntegerValue("ig_plandebug") == 7) {	/* every option: flown time, route time from its end, where, penalties */
		BotAI_Print(PRT_MESSAGE, "igopt7 %d at %.0f %.0f %.0f v %.0f best %d hookonly %d mt %d:", c, bs->origin[0], bs->origin[1], bs->origin[2], IGX_HSpeed(bs), best, x.hookonly, mr->traveltype & TRAVELTYPE_MASK);
		for (i = 0; i < n; i++)
			BotAI_Print(PRT_MESSAGE, " [%d %s%s%s %.0f,%.0f,%.0f r%d c%s%.2f t%.2f tt%d p%.2f e%.0f,%.0f,%.0f]", i, po_names[opts[i].kind], opts[i].anchor >= 0 ? "/" : "", opts[i].anchor >= 0 ? iga_names[x.anchorclass[opts[i].anchor]] : "",
				opts[i].anchor >= 0 ? x.anchors[opts[i].anchor][0] : 0, opts[i].anchor >= 0 ? x.anchors[opts[i].anchor][1] : 0, opts[i].anchor >= 0 ? x.anchors[opts[i].anchor][2] : 0,
				opts[i].relafter, opts[i].ok ? "" : "X", opts[i].cost, opts[i].simtime, opts[i].endtt, opts[i].pen, opts[i].endorg[0], opts[i].endorg[1], opts[i].endorg[2]);
		BotAI_Print(PRT_MESSAGE, "\n");
	}
	if (trap_Cvar_VariableIntegerValue("ig_plandebug") == 2 && igp_state[c].anchorset && FloatTime() - igp_state[c].flicktime < 0.15f) {
		int nf = 0, fok = 0;
		float fc = 0;

		for (i = 0; i < n; i++)
			if (opts[i].kind == PO_FIRE) { nf++; fok = opts[i].ok; fc = opts[i].cost; }
		BotAI_Print(PRT_MESSAGE, "igpafter %d fireopt %d ok %d cost %.2f best %.2f canfire %d hook %d dt %.3f ground %d\n", c, nf, fok, fc,
					bestcost, x.canfire, x.hook, FloatTime() - igp_state[c].flicktime, ground);
	}
	if (igp_padmode && trap_Cvar_VariableIntegerValue("ig_plandebug") == 3) {
		int ns = 0, nok = 0;
		float runc = -1, bests = 1e9f;

		for (i = 0; i < n; i++) {
			if (opts[i].kind == PO_RUN && opts[i].ok) runc = opts[i].cost;
			if (opts[i].kind == PO_SLING) { ns++; if (opts[i].ok) { nok++; if (opts[i].cost < bests) bests = opts[i].cost; } }
		}
		BotAI_Print(PRT_MESSAGE, "igpad %d vz %.0f anchors %d slings %d ok %d run %.2f bestsling %.2f pick %s fired %d canfire %d\n", c,
					bs->cur_ps.velocity[2], x.numanchors, ns, nok, runc, bests, best >= 0 ? po_names[opts[best].kind] : "-", igp_state[c].padfired, x.canfire);
	}
	if (best < 0) {
		/* every option ends in lava or a pit: let go if hooked, else the stock move */
		if (x.hook) trap_EA_Command(c, LibVarGetString("cmd_grappleoff"));
		igp_state[c].active = 0;
		return x.hook != 0;
	}
	/* a fair pick among the near-best: hooks weighted by the bot's affinity */
	total = 0;
	for (i = 0; i < n; i++) {
		w[i] = 0;
		if (!opts[i].ok || opts[i].cost > bestcost + PLAN_MARGIN) continue;
		/* ig_planhookpick: how much a hook is favoured among near-equal options (1 = not at all) */
		w[i] = opts[i].kind == PO_SLING || opts[i].kind == PO_FIRE ? 1 + (IG_PlanAffinity(bs) * 2 - 1) * LibVarValue("ig_planhookpick", "1") : 1;
		total += w[i];
	}
	r = random() * total;
	for (pick = best, i = 0; i < n; i++) {
		if (w[i] <= 0) continue;
		if (r < w[i]) { pick = i; break; }
		r -= w[i];
	}
	/* In the air with speed, the landing is hopped as a habit -- unless that is
	 * clearly worse (lava, a pit, a wall: ruled out or priced by the
	 * simulation). Roaming, 4 maps: 48% of fast landings were hopped (Billy
	 * nearly all); 500 of the flat ones were "run" (or "let go") picked
	 * by chance over a near-equal "hop the landing". ig_planairhop */
	/* ... and on the think after a landing with the hop still pending: Quake II
	 * checks the jump at the start of each step, so a press that came in the
	 * step that landed did not count, and "run" here went flat (262 of 4 maps'
	 * flat landings had jump down). */
	/* water or a ladder, no hook of ours: anything but a hook is the stock move */
	if (x.hookonly && !x.hook && opts[pick].kind != PO_SLING && opts[pick].kind != PO_FIRE) {
		/* ...but up to the surface first (ig_planwaterrise; Billy's pool exits): deep in open water with the
		 * goal well above the surface and the swim long (the navigation's way out is a pipe or the teleporter,
		 * ig_planwaterriseswim 3 s), swim straight up; at the surface the hooks out over the rim take over */
		if (LibVarValue("ig_planwaterrise", "1") && (AAS_PointContents(bs->origin) & CONTENTS_WATER)) {
			vec3_t sp, top, upd = {0, 0, 1};
			int dz, sa = AAS_PointAreaNum(bs->origin), stt;
			bsp_trace_t tr;
			VectorCopy(bs->origin, sp);
			for (dz = 0; dz < 400 && (AAS_PointContents(sp) & CONTENTS_WATER); dz += 8) sp[2] += 8;
			VectorCopy(sp, top); top[2] += 64;	/* air above the surface (not a sealed pipe); an overhang is fine: Billy hooked out under them */
			BotAI_Trace(&tr, sp, NULL, NULL, top, bs->entitynum, CONTENTS_SOLID);
			stt = sa > 0 && sa != x.goalarea ? AAS_AreaTravelTimeToGoalArea(sa, bs->origin, x.goalarea, x.tfl) : 0;
			if (trap_Cvar_VariableIntegerValue("ig_plandebug") == 8)
				BotAI_Print(PRT_MESSAGE, "igrise %d at %.0f %.0f %.0f dz %d open %.2f goalz %.0f surf %.0f stt %d\n", c, bs->origin[0], bs->origin[1], bs->origin[2], dz, tr.fraction, x.goalorg[2], sp[2], stt);
			if (dz > LibVarValue("ig_planwaterexitdepth", "48") + 24 && dz < 400 && tr.fraction >= 1 &&
				x.goalorg[2] > sp[2] + 100 && stt > LibVarValue("ig_planwaterriseswim", "3") * 100) {
				EA_IGMove(c, upd, 400, 1, 0);
				igp_state[c].steered = FloatTime();
				igp_state[c].setmove = 1;
				VectorCopy(upd, igp_state[c].wish);
				igp_state[c].jump = 1;
				igp_state[c].active = 0;
				return igp_state[c].ret = 1;
			}
		}
		igp_state[c].active = 0;
		return 0;
	}
	if (!x.hookonly && (!ground || groundhop) && IGX_HSpeed(bs) >= LibVarValue("ig_planairhopspeed", "300") && (opts[pick].kind == PO_RUN || opts[pick].kind == PO_LETGO) &&
		x.turnahead < LibVarValue("ig_planturnhop", "100") &&		/* a sharp corner within the hop: land and turn (Billy) */
		LibVarValue("ig_planairhop", "1")) {
		int want_letgo = opts[pick].kind == PO_LETGO;

		for (i = 0; i < n; i++)
			if (opts[i].kind == PO_LANDHOP && opts[i].ok && !opts[i].wallhit && (opts[i].letgo != 0) == want_letgo &&
				opts[i].cost <= opts[pick].cost + LibVarValue("ig_planairhopmargin", "0.5")) { pick = i; break; }
	}

	/* IG-40 pad flights (2026-11-28): in a route's pad flight the planner flies
	 * only its own hook -- the pad-top slingshot fired or under way. Picking
	 * "run" or a hop it took over the air steering anyway, along the route
	 * beyond the landing and for speed, and pushed bots off q2rdm11's twin-pad
	 * ledge (11 of 11 hook-free misses in 16 fight matches were these); the
	 * stock pad air control, which lands them, keeps the flight. */
	if (igp_padmode && !x.hook && opts[pick].kind != PO_SLING && opts[pick].kind != PO_FIRE && LibVarValue("ig_planpadkeep", "1")) {
		igp_state[c].active = 0;
		return 0;
	}
	/* do its first think */
	{
		igopt_t *o = &opts[pick];

		IGX_Input(&x, o, 0, &pm, routedir, x.hook == 2 ? 0 : -1, &in);
		if (in.letgo && x.hook) {
			trap_EA_Command(c, LibVarGetString("cmd_grappleoff"));
			igp_state[c].hookout = 0;
		}
		if (o->kind == PO_RUN) {
			igp_state[c].kind = PO_RUN;
			igp_state[c].anchorset = 0;
			if (!ground && igp_state[c].active) {	/* our flight: steer it */
				EA_IGMove(c, in.wish, 400, 0, 0);
				igp_state[c].steered = FloatTime();
				igp_state[c].setmove = 1;
				VectorCopy(in.wish, igp_state[c].wish);
				igp_state[c].jump = 0;
				return igp_state[c].ret = 1;
			}
			igp_state[c].active = 0;
			return 0;	/* the stock route move */
		}
		/* a landing hop is a decision: jump stays down on the way down until
		 * it lands (decided while rising, the hop was lost whenever a later
		 * think picked another option: 13% of landings hopped, Billy 100%) */
		if (o->kind == PO_LANDHOP) igp_state[c].landhop = 1;
		/* every let-go hops its landing, as Billy's all do, unless that
		 * landing hop was ruled out (lava, a pit) */
		if (in.letgo) {
			int lok = -1;

			for (i = 0; i < n; i++)
				if (opts[i].kind == PO_LANDHOP) { lok = opts[i].ok; if (opts[i].ok) igp_state[c].landhop = 1; }
			if (trap_Cvar_VariableIntegerValue("ig_plandebug") == 2)
				BotAI_Print(PRT_MESSAGE, "iglh %d letgo kind %s landhop-option %d sticky %d\n", c, po_names[o->kind], lok, igp_state[c].landhop);
		}
		if (o->kind == PO_SLING || o->kind == PO_FIRE) igp_state[c].landhop = 0;
		/* still rising, but down within this think (a step, stairs, a ledge):
		 * the jump goes down for its second half (a delayed jump), or the
		 * landing comes before the next think and goes flat. ig_planlatejump */
		if (!in.jump && o->landhop && !ground && pm.vel[2] >= 0 && LibVarValue("ig_planlatejump", "1")) {
			igpm_t p2 = pm;
			float fm, sm;
			int h;

			IGX_Moves(in.wish, x.lastview[YAW], &fm, &sm);
			for (h = 0; h < 2 && !p2.ground; h++)
				IG_Pmove(&p2, fm, sm, 0, x.lastview[PITCH], x.lastview[YAW], 50);
			if (p2.ground) in.jump = 2;
		}
		EA_IGMove(c, in.wish, 400, in.jump, 0);
		igp_state[c].steered = FloatTime();
		igp_state[c].setmove = 1;
		if (x.climbrn) IG_PlanClimbNote(c, x.climbrn);	/* IG-48: the stock grapple stands down next think only because the planner moved now */
		VectorCopy(in.wish, igp_state[c].wish);
		igp_state[c].jump = in.jump;
		if (o->anchor >= 0) {
			IGX_Flick(bs, x.anchorview[o->anchor]);
			VectorCopy(x.anchorview[o->anchor], igp_state[c].flickview);
			VectorCopy(x.anchors[o->anchor], igp_state[c].anchor);
			igp_state[c].anchorclass = x.anchorclass[o->anchor];
			igp_state[c].anchorline = x.anchorline[o->anchor];
			igp_state[c].anchornz = x.anchornz[o->anchor];
			igp_state[c].flickhold = o->holdland;
			igp_state[c].flicktime = FloatTime();
			igp_state[c].anchorset = 1;
		} else if (o->kind == PO_FIRE) {
			IGX_Flick(bs, igp_state[c].flickview);	/* hold the view the hook goes along */
		}
		if (in.fire) {
			vec3_t d;

			trap_EA_Command(c, LibVarGetString("cmd_grappleon"));
			IG_NoteHookFire(c);
			if (LibVarValue("ig_planoutcheck", "0") && o->nat > 0) {
				int k2;
				igp_state[c].chk0 = FloatTime(); igp_state[c].chkn = o->nat; igp_state[c].chkdone = 0;
				igp_state[c].chkkind = o->kind; igp_state[c].chklip = o->anchor >= 0 ? x.anchorlip[o->anchor] : 0;
				igp_state[c].chkcls = igp_state[c].anchorclass;
				VectorCopy(bs->cur_ps.origin, igp_state[c].chkfrom);
				for (k2 = 0; k2 < o->nat; k2++) { VectorCopy(o->at[k2], igp_state[c].chkat[k2]); VectorCopy(o->atvel[k2], igp_state[c].chkvel[k2]); igp_state[c].chkhook[k2] = o->athook[k2]; }
			}
			igp_state[c].firetime = FloatTime();
			if (igp_state[c].anchorclass == IGA_CLIMB) igpc_fired[c] = 1;	/* IG-40 climbs */
			IG_GrappleTravelNote(c);
			igp_state[c].hookout = 1;
			igp_state[c].holdland = o->holdland;
			if (x.hookonly == 2) igp_state[c].dropseq = 1;
			if (igp_padmode) { igp_state[c].padfired = 1; IG_PadDrillNoteTop(c); }
			igp_state[c].anchorset = 0;
			AngleVectors(x.lastview, igp_state[c].firedir, NULL, NULL);
			VectorSubtract(igp_state[c].anchor, eye, d);
			BotAI_Print(PRT_MESSAGE, "ig: slingshot %d length %.0f chain %d air %d class %s %s\n", c, VectorLength(d),
						igp_state[c].chain++, !ground, iga_names[igp_state[c].anchorclass],
						igp_state[c].anchornz > 0.7f ? "floor" : igp_state[c].anchornz < -0.7f ? "ceiling" : "wall");
			if (trap_Cvar_VariableIntegerValue("ig_plandebug") == 2)
				BotAI_Print(PRT_MESSAGE, "igfire %d view %.1f %.1f anchor %.0f %.0f %.0f eye %.0f %.0f %.0f hookonly %d travel %d ground %d line %d speed %.0f\n", c,
							x.lastview[PITCH], x.lastview[YAW], igp_state[c].anchor[0], igp_state[c].anchor[1],
							igp_state[c].anchor[2], eye[0], eye[1], eye[2], x.hookonly, mr->traveltype & TRAVELTYPE_MASK, ground, o->anchor >= 0 ? x.anchorline[o->anchor] : igp_state[c].anchorline,
							sqrt(bs->cur_ps.velocity[0] * bs->cur_ps.velocity[0] + bs->cur_ps.velocity[1] * bs->cur_ps.velocity[1]));
		}
		if (x.hook) IG_GrappleTravelNote(c);	/* ours: the watchdog keeps off */
		if (ground && o->kind != PO_HOLD && o->kind != PO_HOLDHOP) igp_state[c].chain = 0;
		igp_state[c].kind = o->kind;
		igp_state[c].active = 1;
		igp_state[c].picktime = FloatTime();
		if (trap_Cvar_VariableIntegerValue("ig_plandebug") && ((o->kind != PO_HOLD && o->kind != PO_HOLDHOP) || FloatTime() - igp_state[c].lastlog > 0.5f)) {
			igp_state[c].lastlog = FloatTime();
			BotAI_Print(PRT_MESSAGE, "ig: plan %d %s cost %.2f best %.2f options %d\n", c, po_names[o->kind], o->cost, bestcost, n);
		}
	}
	return igp_state[c].ret = 1;
}

/* ig_chasebrain: the planner's move this think ("sling", "hop", ...), or NULL when the stock movement had it */
const char *IG_PlanStatus(int c)
{
	if (c < 0 || c >= MAX_CLIENTS || FloatTime() - igp_state[c].picktime > 0.25f ||
		FloatTime() < igp_state[c].picktime) return NULL;	/* the clock restarts each map */
	return igp_state[c].kind >= 0 && igp_state[c].kind < (int) (sizeof(po_names) / sizeof(po_names[0])) ? po_names[igp_state[c].kind] : NULL;
}

/* ---------------------------------------------------------------- guard */

int ARS_MoveGuardOn(void);	/* ARS: ai_ars_move.c */
int ARS_MoveUnsafe(bot_state_t *bs, const igpm_t *pm, int end);

/* Does holding this input for GUARD_THINKS end in lava, slime or a pit?
 * The body as it is now, the bot's own hook included. */
#define GUARD_THINKS	5
static int IGX_Unsafe(igx_t *x, const vec3_t dir, float speed, int jump, int crouch, float yaw, float pitch)
{
	igpm_t pm;
	vec3_t wish;
	float fm, sm;
	int t, half;

	IGX_Start(x, &pm);
	VectorSet(wish, dir[0], dir[1], 0);
	if (VectorNormalize(wish) < 0.01f) speed = 0;
	IGX_Moves(wish, yaw, &fm, &sm);
	fm *= speed / 400;
	sm *= speed / 400;
	for (t = 0; t < GUARD_THINKS; t++) {
		for (half = 0; half < 2; half++)
			IG_Pmove(&pm, fm, sm, jump && t == 0 ? 400 : crouch ? -400 : 0, pitch, yaw, 50);
		if (pm.everhit & (CONTENTS_LAVA | CONTENTS_SLIME)) return 1;
		if (ARS_MoveUnsafe(x->bs, &pm, 0)) return 1;	/* ARS: into something the weapons mod left in the map (ars_moveguard, off) */
		if (pm.pad || pm.teleport) return 0;
	}
	if (IGX_EndUnsafe(x, &pm)) return 1;
	return ARS_MoveUnsafe(x->bs, &pm, 1);	/* ARS: or a fall that hurts badly (ars_moveguard, off) */
}

/* Every think, after the AI has made its input (be_interface_q2.c): an input
 * the planner did not make itself -- a fight's dodges, the stock route move --
 * that would take the bot into lava or a pit within half a second is changed
 * for the nearest safe one: the same without the jump, then turned 45, 90 and
 * 135 degrees either way, then still. Combat strafing walked bots off
 * q2rdm11's walkways into the lava; stopping or reversing outright, the first
 * version of this, cost brutalo's platform fights 40 u/s. */
static void IGX_InputCheck(bot_state_t *bs, const bot_input_t *bi)
{
	int c = bs->client, jump = (bi->actionflags & (ACTION_JUMP | ACTION_DELAYEDJUMP)) != 0;
	vec3_t d;

	if (trap_Cvar_VariableIntegerValue("ig_plandebug") == 4 && bs->cur_ps.groundEntityNum == ENTITYNUM_NONE) {
		vec3_t vh, dh;
		float sp = 0, ang = -1;

		VectorSet(vh, bs->cur_ps.velocity[0], bs->cur_ps.velocity[1], 0);
		VectorSet(dh, bi->dir[0], bi->dir[1], 0);
		sp = VectorNormalize(vh);
		if (VectorNormalize(dh) > 0.01f && sp > 1 && bi->speed > 0) ang = RAD2DEG(acos(DotProduct(vh, dh) > 1 ? 1 : DotProduct(vh, dh)));
		BotAI_Print(PRT_MESSAGE, "igair %d steered %d node %s speed %.0f input %.0f angle %.0f\n", c,
					FloatTime() - igp_state[c].steered < 0.001f, igp_node[c], sp, bi->speed, ang);
	}
	if (trap_Cvar_VariableIntegerValue("ig_plandebug") != 2 || FloatTime() - igp_state[c].steered > 0.001f) return;
	VectorSet(d, bi->dir[0], bi->dir[1], 0);
	VectorNormalize(d);
	BotAI_Print(PRT_MESSAGE, "igpin %d dirdot %.2f speed %.0f jump %d/%d keys %d view %.1f/%.1f %.1f/%.1f\n", c,
				DotProduct(d, igp_state[c].wish), bi->speed, jump, igp_state[c].jump,
				(bi->actionflags & (ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT | ACTION_CROUCH)) != 0,
				bi->viewangles[PITCH], bi->viewangles[YAW], igp_state[c].view[PITCH], igp_state[c].view[YAW]);
}

/* No jump from (near) a standstill (Billy: bots hopped in place with nowhere to go; jumps should serve movement). On the final input: a jump the planner or the fight
 * planner set this think, or the stock fight move's (its jumper trait), with
 * under ig_planhopmin u/s across (default 250; 0 = off) goes. Kept: the
 * slingshot's start (jump, then fire) and the stock route's own jumps (a
 * ledge, a gap): those have a purpose. 8 maps x 2: jumps from under 100 u/s
 * were 1544, of which landing hops after a slow landing were the most. */
static void IGX_NoStandingJump(bot_state_t *bs, bot_input_t *bi)
{
	int c = bs->client;
	float min = LibVarValue("ig_planhopmin", "250");

	if (min <= 0 || !(bi->actionflags & (ACTION_JUMP | ACTION_DELAYEDJUMP)) || IGX_HSpeed(bs) >= min) return;
	if (FloatTime() - igp_state[c].steered < 0.001f) {
		if (FloatTime() - igp_state[c].decided < 0.001f &&
			(igp_state[c].kind == PO_SLING || igp_state[c].kind == PO_FIRE)) return;	/* a slingshot's start */
	} else if (strcmp(igp_node[c], "battle fight")) return;		/* the route's own */
	bi->actionflags &= ~(ACTION_JUMP | ACTION_DELAYEDJUMP);
	igp_state[c].landhop = 0;
}

/* Q2 ladders (ig_ladder): never hang on one. Quake II holds a player on a
 * ladder who presses nothing, and the fight, escort and item-detour moves steer
 * only sideways, which a ladder ignores: bots froze mid-ladder (q2ctf1, 12
 * matches: 835 frozen thinks, two thirds alone -- retreating, fighting,
 * escorting a teammate up the same ladder -- a third under another frozen
 * bot). With no input on a ladder, keep climbing the way it last went, with
 * jump (up) or crouch (down): Quake II climbs on those whatever the view, so a
 * bot aiming at someone keeps its aim. */
static float igl_lastvz[MAX_CLIENTS], igl_since[MAX_CLIENTS];
static void IGX_LadderNoHang(bot_state_t *bs, bot_input_t *bi)
{
	int c = bs->client, area;
	vec3_t o;

	if (c < 0 || c >= MAX_CLIENTS || !LibVarValue("ig_ladder", "0")) return;
	if (bs->cur_ps.groundEntityNum != ENTITYNUM_NONE) return;
	VectorCopy(bs->cur_ps.origin, o);
	area = AAS_PointAreaNum(o);
	if (area <= 0 || !AAS_AreaLadder(area)) return;
	if (fabs(bs->cur_ps.velocity[2]) > 50) { igl_lastvz[c] = bs->cur_ps.velocity[2]; igl_since[c] = 0; return; }	/* climbing */
	/* not moving on it, whatever it presses (forward climbs only with the view
	 * 15+ deg up or down: a bot aiming level hangs too); blocked a second that
	 * way -- by a bot above, usually -- go the other way */
	if (!igl_since[c] || igl_since[c] > FloatTime()) igl_since[c] = FloatTime();
	else if (FloatTime() - igl_since[c] > LibVarValue("ig_ladderflip", "1")) { igl_lastvz[c] = -igl_lastvz[c] + (igl_lastvz[c] == 0 ? -1 : 0); igl_since[c] = FloatTime(); }
	bi->actionflags &= ~(ACTION_JUMP | ACTION_CROUCH);
	bi->actionflags |= igl_lastvz[c] < 0 ? ACTION_CROUCH : ACTION_JUMP;
}

void IG_PlanGuard(bot_state_t *bs, bot_input_t *bi)
{
	if (bs->client >= 0 && bs->client < MAX_CLIENTS && !BotIsDead(bs)) IGX_LadderNoHang(bs, bi);
	if (bs->client >= 0 && bs->client < MAX_CLIENTS) IGX_InputCheck(bs, bi);	/* diagnostics */
	if (IG_PlanOn() && bs->client >= 0 && bs->client < MAX_CLIENTS && !BotIsDead(bs)) IGX_NoStandingJump(bs, bi);
	igx_t x;
	vec3_t eye, back, zero = {0, 0, 0};
	int c = bs->client, jump, crouch;
	float pitch;

	if (!(IG_PlanOn() || ARS_MoveGuardOn()) || c < 0 || c >= MAX_CLIENTS || BotIsDead(bs)) return;	/* ARS: the guard alone, without the planner (ars_moveguard, off) */
	if (!LibVarValue("ig_planguard", "1")) return;	/* testing: the guard off */
	if (FloatTime() - igp_state[c].steered < 0.001f) return;	/* the planner's own, already flown */
	/* the route's own move follows the navigation file, which keeps off lava;
	 * fights dodge with no thought for edges */
	if (strncmp(igp_node[c], "battle", 6)) return;
	Com_Memset(&x, 0, sizeof(x));
	x.bs = bs;
	VectorCopy(bs->cur_ps.origin, eye);
	eye[2] += bs->cur_ps.viewheight;
	x.hook = IG_OwnHook(eye, VectorLength(bs->cur_ps.velocity), x.hookpos);
	if (x.hook == 1) {
		VectorSubtract(x.hookpos, eye, x.hookdir);
		VectorNormalize(x.hookdir);
	}
	jump = (bi->actionflags & (ACTION_JUMP | ACTION_DELAYEDJUMP)) != 0;
	crouch = (bi->actionflags & ACTION_CROUCH) != 0;
	pitch = bi->viewangles[PITCH] > 180 ? bi->viewangles[PITCH] - 360 : bi->viewangles[PITCH];
	if (bi->actionflags & (ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT)) return;	/* key moves: rare, left alone */
	if (!IGX_Unsafe(&x, bi->dir, bi->speed, jump, crouch, bi->viewangles[YAW], pitch)) return;
	if (jump && !IGX_Unsafe(&x, bi->dir, bi->speed, 0, crouch, bi->viewangles[YAW], pitch)) {
		bi->actionflags &= ~(ACTION_JUMP | ACTION_DELAYEDJUMP);
		if (IG_PlanOn() || LibVarValue("ars_movelog", "0")) BotAI_Print(PRT_MESSAGE, "ig: guard %d nojump node %s\n", c, igp_node[c]);
		return;
	}
	{
		static const float turns[6] = {45, -45, 90, -90, 135, -135};
		int i, first = random() < 0.5f;		/* either side first, by chance */

		for (i = 0; i < 6; i++) {
			float a = DEG2RAD(turns[i ^ (first && i < 6 ? 1 : 0)]);

			back[0] = bi->dir[0] * cos(a) - bi->dir[1] * sin(a);
			back[1] = bi->dir[0] * sin(a) + bi->dir[1] * cos(a);
			back[2] = 0;
			if (!IGX_Unsafe(&x, back, bi->speed, 0, crouch, bi->viewangles[YAW], pitch)) {
				VectorCopy(back, bi->dir);
				bi->actionflags &= ~(ACTION_JUMP | ACTION_DELAYEDJUMP);
				if (IG_PlanOn() || LibVarValue("ars_movelog", "0")) BotAI_Print(PRT_MESSAGE, "ig: guard %d turn%d node %s\n", c, (int)fabs(turns[i]), igp_node[c]);
				return;
			}
		}
	}
	if (!IGX_Unsafe(&x, zero, 0, 0, crouch, bi->viewangles[YAW], pitch)) {
		bi->speed = 0;
		bi->actionflags &= ~(ACTION_JUMP | ACTION_DELAYEDJUMP);
		if (IG_PlanOn() || LibVarValue("ars_movelog", "0")) BotAI_Print(PRT_MESSAGE, "ig: guard %d stop node %s\n", c, igp_node[c]);
	} else {
		if (IG_PlanOn() || LibVarValue("ars_movelog", "0")) BotAI_Print(PRT_MESSAGE, "ig: guard %d none node %s\n", c, igp_node[c]);
	}
}

/* ------------------------------------------------- the fight hook's checks */

/* Where a body that is not (any more) on the ground comes down: a pit or
 * lava below is unsafe. */
static int IGX_EndUnsafe(igx_t *x, igpm_t *pm)
{
	int t;

	(void)x;
	/* fly the fall out, up to 2.5 s: a pit's death zone is lava in the
	 * navigation file (IGPM_Categorize), and it lies near the bottom */
	IG_PmoveHookRelease(pm);
	for (t = 0; t < 50 && !pm->ground && !pm->pad && !pm->teleport && pm->waterlevel < 2; t++) {
		IG_Pmove(pm, 0, 0, 0, 0, 0, 50);
		if (pm->everhit & (CONTENTS_LAVA | CONTENTS_SLIME)) return 1;
	}
	return !pm->ground && !pm->pad && !pm->teleport && pm->waterlevel < 2;	/* in water: it swims on from there */
}

/* The hook out now (fire: or fired now at `anchor` along the flicked view)
 * held `hold` thinks after it bites, then let go, and the body left to fly:
 * does it end in lava, slime or a pit within PLAN_THINKS? */
static int IGX_HookUnsafe(bot_state_t *bs, const vec3_t anchor, int hold)
{
	igx_t x;
	igpm_t pm;
	vec3_t eye, d, view;
	int t, half, latch = -1;

	Com_Memset(&x, 0, sizeof(x));
	x.bs = bs;
	VectorCopy(bs->cur_ps.origin, eye);
	eye[2] += bs->cur_ps.viewheight;
	if (!anchor) {
		x.hook = IG_OwnHook(eye, VectorLength(bs->cur_ps.velocity), x.hookpos);
		if (!x.hook) return 0;
		if (x.hook == 1) {
			VectorSubtract(x.hookpos, eye, x.hookdir);
			VectorNormalize(x.hookdir);
		}
	}
	IGX_Start(&x, &pm);
	if (anchor) {
		VectorSubtract(anchor, eye, d);
		vectoangles(d, view);
		if (view[PITCH] > 180) view[PITCH] -= 360;
		IG_PmoveHookFire(&pm, view[PITCH], view[YAW]);
	}
	for (t = 0; t < PLAN_THINKS; t++) {
		if (pm.hook >= 2 && latch < 0) latch = t;
		if (latch >= 0 && t - latch >= hold) IG_PmoveHookRelease(&pm);
		for (half = 0; half < 2; half++)
			IG_Pmove(&pm, 0, 0, 0, 0, 0, 50);
		if (pm.everhit & (CONTENTS_LAVA | CONTENTS_SLIME)) return 1;
		if (pm.pad || pm.teleport) return 0;
	}
	return IGX_EndUnsafe(&x, &pm);
}

int IG_PlanFireUnsafe(bot_state_t *bs, const vec3_t anchor, int hold)
{
	return IGX_HookUnsafe(bs, anchor, hold);
}

int IG_PlanHookUnsafe(bot_state_t *bs, int hold)
{
	return IGX_HookUnsafe(bs, NULL, hold);
}

/* ------------------------------------------------------------- fights */

/* Fights: the planner keeps its own flights in a fight (IGX_FightFlight) and
 * leaves the rest to the stock attack move. (A fight planner -- dodges scored
 * for peeking and position, ig_planfight -- came out even with the stock
 * movement head to head and was removed 2026-11-28; numbers in IG-SPECS IG-40.) */

/* A fight that starts mid-flight: the planner's own flight is still the
 * planner's until it lands -- steered, its landing hopped -- and its own hook
 * (a slingshot's) is let go, nothing else would (the fight node does not run
 * the planner). The stock attack move took over 140 of 330 flights from a
 * let-go on q2rdm11, and none of them hopped the landing. */
/* A fight hook let go (ai_ig_sling.c): its flight is the planner's now, so
 * the landing is hopped -- through IGX_FightFlight's simulation, as every
 * planner flight's is. The old code hopped after every fight-hook let-go
 * (IG_Hop), and the planner had dropped it. */
void IG_PlanTakeFlight(int c)
{
	if (c < 0 || c >= MAX_CLIENTS) return;
	igp_state[c].active = 1;
	igp_state[c].landhop = 1;
}

/* The flight on from now, steering along the velocity, jump held coming
 * down when `hop`: lava, slime or a pit before it lands (and hops)? */
static int IGX_FlightUnsafe(bot_state_t *bs, const vec3_t wish, int hop)
{
	igx_t x;
	igpm_t pm;
	float fm, sm;
	int t, half;

	Com_Memset(&x, 0, sizeof(x));
	x.bs = bs;
	IGX_Start(&x, &pm);
	IGX_Moves(wish, bs->viewangles[YAW], &fm, &sm);
	for (t = 0; t < 25; t++) {
		int landed = pm.ground;

		for (half = 0; half < 2; half++)
			IG_Pmove(&pm, fm, sm, hop && pm.vel[2] < 0 ? 400 : 0, 0, bs->viewangles[YAW], 50);
		if (pm.everhit & (CONTENTS_LAVA | CONTENTS_SLIME)) return 1;
		if (pm.pad || pm.teleport) return 0;
		if (landed && (!hop || pm.jumped)) break;		/* down, and hopped if it was to */
	}
	return IGX_EndUnsafe(&x, &pm);
}

static int IGX_FightFlight(bot_state_t *bs)
{
	int c = bs->client, hs, hop;
	vec3_t eye, wish, hp;

	if (!IG_PlanOn() || c < 0 || c >= MAX_CLIENTS) return 0;
	VectorCopy(bs->cur_ps.origin, eye);
	eye[2] += bs->cur_ps.viewheight;
	hs = IG_OwnHook(eye, VectorLength(bs->cur_ps.velocity), hp);
	if (hs && igp_state[c].hookout && igp_state[c].anchorclass == IGA_CLIMB && LibVarValue("ig_planfightclimb", "1") &&
		FloatTime() - igp_state[c].goaltime < 5 && igp_state[c].goal.areanum) {
		/* a climb: finish it -- the planner keeps the move toward the goal it
		 * was climbing to and lets go when its simulation says so. Dropped at the
		 * fight's start, 71-73% of the climbs let go early fell back (both hooks) */
		bot_moveresult_t mr;
		Com_Memset(&mr, 0, sizeof(mr));
		return IG_Plan(bs, &igp_state[c].goal, &mr);
	}
	if (hs && igp_state[c].hookout) {
		/* our slingshot's hook: let go when that is safe, else hold on (the
		 * fight hook's own rule, IG_ARC_HOLD in ai_ig_sling.c) */
		if (IG_PlanHookUnsafe(bs, 0) && !IG_PlanHookUnsafe(bs, 3)) {
			IG_GrappleTravelNote(c);
			return 0;
		}
		trap_EA_Command(c, LibVarGetString("cmd_grappleoff"));
		igp_state[c].hookout = 0;
		igp_state[c].landhop = 1;
		igp_state[c].active = 1;
	}
	if (bs->cur_ps.groundEntityNum != ENTITYNUM_NONE) {
		igp_state[c].active = 0;
		return 0;
	}
	if (hs) return 0;						/* a fight hook's: its own code */
	/* In the air in a fight -- the planner's flight or any other: strafe at
	 * the strafe-jump angle, the side swapped every think so the path runs
	 * straight. Air time in fights was 40% of all a bot's, and it either
	 * pushed along its velocity (no speed in Q2 above 300) or nothing (the
	 * stock attack move), so it gained nothing; Billy gains 4-8 u/s every
	 * 50 ms in the air. */
	{
		vec3_t vh;
		float sp, th, s;

		VectorSet(vh, bs->cur_ps.velocity[0], bs->cur_ps.velocity[1], 0);
		sp = VectorNormalize(vh);
		if (sp < 1) return 0;
		igp_state[c].fightside = -igp_state[c].fightside;
		if (!igp_state[c].fightside) igp_state[c].fightside = 1;
		th = sp > 300 ? IGX_StrafeAngle(sp, IG_StrafeSkill(bs)) : 0;
		s = sin(th) * igp_state[c].fightside;
		VectorSet(wish, vh[0] * cos(th) - vh[1] * s, vh[0] * s + vh[1] * cos(th), 0);
	}
	/* flown first, as everything else: the hop if it is safe, else none, else
	 * the stock attack move and the guard (unchecked, this raised q2rdm11's
	 * lava trips from 0.195 to 0.29 a bot-minute) */
	hop = igp_state[c].landhop;
	if (hop && IGX_FlightUnsafe(bs, wish, 1)) hop = 0;
	if (!hop && IGX_FlightUnsafe(bs, wish, 0)) {
		igp_state[c].active = 0;
		return 0;
	}
	igp_state[c].landhop = hop;
	EA_IGMove(c, wish, 400, hop && bs->cur_ps.velocity[2] < 0, 0);
	igp_state[c].steered = FloatTime();
	return 1;
}

/* IG-40: a pad flight in a fight (Billy, 2026-11-27: bots hit the pads but steered away from the landing). The fight
 * node runs no travel, so the pad's air control never ran there and the
 * stock attack dodge steered the flight: q2rdm11's twin pads, 16 fight
 * matches, hook-free flights made the ledge 56% (the drill, no fight: 100%),
 * the air steering 114 degrees off the landing on the misses. From the launch
 * to the ground the fight's movement is the pad's own air control
 * (BotAirControl, as BotFinishTravel_JumpPad steers it); the aim and the
 * shots go on, and no fight hook starts (libvar ig_planpadfight, default 1).
 * Out of a fight too (IG_Slingshot): a bot that runs over a pad on its way
 * elsewhere is thrown off its route, and the route's own air control then
 * steered at its goal, not the pad's landing -- the misses that remained. */
static vec3_t igpf_end[MAX_CLIENTS];
int BotAirControl(vec3_t origin, vec3_t velocity, vec3_t goal, vec3_t dir, float *speed);

int IG_PlanPadFightActive(int c)
{
	return c >= 0 && c < MAX_CLIENTS && FloatTime() < igpf_until[c];
}

int IG_PlanPadFightFlight(bot_state_t *bs)
{
	int c = bs->client;
	vec3_t end, dir, o, v;
	float speed;

	if (!IG_PlanOn() || c < 0 || c >= MAX_CLIENTS || !LibVarValue("ig_planpadfight", "1")) return 0;
	if (bs->cur_ps.groundEntityNum != ENTITYNUM_NONE || bs->cur_ps.pm_type != PM_NORMAL) { igpf_until[c] = 0; return 0; }
	VectorCopy(bs->cur_ps.origin, o);
	VectorCopy(bs->cur_ps.velocity, v);
	if (IG_PadFlight(c, end)) { VectorCopy(end, igpf_end[c]); igpf_until[c] = FloatTime() + 3; }
	else if (FloatTime() >= igpf_until[c]) {
		if (v[2] < 300) return 0;
		if (!IG_PadLaunchEnd(o, end)) {	/* not rising off a pad */
			if (LibVarValue("ig_viewdebug", "0") && v[2] > 600) BotAI_Print(PRT_MESSAGE, "igpadsteer %d no pad under %.0f %.0f %.0f vz %.0f area %d\n", c, o[0], o[1], o[2], v[2], AAS_PointAreaNum(o));
			return 0;
		}
		VectorCopy(end, igpf_end[c]);
		igpf_until[c] = FloatTime() + 3;
		if (LibVarValue("ig_viewdebug", "0")) BotAI_Print(PRT_MESSAGE, "igpadsteer %d node %s end %.0f %.0f %.0f\n", c, igp_node[c], end[0], end[1], end[2]);
	}
	if (!BotAirControl(o, v, igpf_end[c], dir, &speed)) {
		VectorSubtract(igpf_end[c], o, dir); dir[2] = 0;
		VectorNormalize(dir);
		speed = 400;
	}
	EA_Move(c, dir, speed);
	return 1;
}

int IG_PlanFight(bot_state_t *bs)
{
	int c = bs->client;

	if (!IG_PlanOn() || c < 0 || c >= MAX_CLIENTS || BotIsDead(bs) || bs->enemy < 0) return 0;
	return IGX_FightFlight(bs);
}

/* IG-40 pad top (libvar ig_planpadsling, default 1 since ig-0.5): in a jump pad's flight,
 * the planner may slingshot from the top of the arc along the route past the
 * landing (IGX_PadAnchors); riding the pad on is its "run". Returns as IG_Plan:
 * 0 leaves the flight to the stock pad steering. */
int IG_PlanPadTop(bot_state_t *bs, bot_goal_t *goal, bot_moveresult_t *mr)
{
	int r;

	if (!IG_PlanOn() || !LibVarValue("ig_planpadsling", "1") || bs->client < 0 || bs->client >= MAX_CLIENTS) return 0;
	if (!IG_PadFlight(bs->client, igp_padland)) return 0;
	{ bot_goal_t *dg = IG_PadDrillGoal(bs->client); if (dg) goal = dg; }	/* IG-43's pad drill */
	igp_padmode = 1;
	r = IG_Plan(bs, goal, mr);
	igp_padmode = 0;
	return r;
}

/* A pad's flight ends at its first landing. The stock pad travel keeps
 * "finishing" the pad route until a think finds the bot on the ground, and a
 * landing hopped at once never gives it one: each later hop was flown as the
 * pad's (pad mode: ride it out, the stock air steering, no landing hop) and
 * the chain died on Billy's walkway (808 -> 396 u/s). Rising again from below
 * (a jump, not the pad's throw) with no hook out: the pad is done. */
static float igp_lastvz[MAX_CLIENTS];
static int igp_padover[MAX_CLIENTS];

int IG_PlanPadOver(bot_state_t *bs)
{
	int c = bs->client;
	float vz = bs->cur_ps.velocity[2];

	if (c < 0 || c >= MAX_CLIENTS) return 0;
	if (vz > 500 && igp_lastvz[c] < 350) igp_padover[c] = 0;		/* a pad's throw */
	else if (vz > 0 && igp_lastvz[c] <= 0 && !igp_state[c].hookout && LibVarValue("ig_planpadover", "1")) igp_padover[c] = 1;
	if (bs->cur_ps.groundEntityNum != ENTITYNUM_NONE && vz < 100) igp_padover[c] = 1;	/* on the launch think the state still stands on the pad */
	igp_lastvz[c] = vz;
	return igp_padover[c];
}

int IG_PlanPadSlingOn(void)
{
	return IG_PlanOn() && LibVarValue("ig_planpadsling", "1") != 0;
}

/* The view in a jump pad's flight (libvar ig_planpadview, default 1, with the
 * planner). The stock pad travel steers the air toward the landing and leaves
 * the view to the roam clamp (be_interface_q2.c), which follows that push as it
 * swings: on q2rdm11's twin pads the view sat 61 degrees off the travel, behind
 * the bot 25% of the flight, turning 226 deg/s (Billy: bots spun in pad flights; they should face where they land unless doing a trick or shooting). The bot's input is turned
 * by its view, so a spinning view also spoils the air control. Here: level,
 * toward the landing; within 48 units of it, along the travel. An enemy, a
 * hook's flick or the planner's own steering come first. */
int IG_PlanPadView(bot_state_t *bs)
{
	int c = bs->client;
	vec3_t end, d;

	if (!IG_PlanOn() || c < 0 || c >= MAX_CLIENTS || !LibVarValue("ig_planpadview", "1")) return 0;
	if (igp_state[c].hookout) return 0;
	if (bs->cur_ps.groundEntityNum != ENTITYNUM_NONE) {
		/* the last steps onto the pad: turn to the landing now, not in the air */
		vec3_t st;
		if (!IG_PadApproach2(c, st, end)) return 0;
		VectorSubtract(st, bs->origin, d);
		d[2] = 0;
		if (VectorLength(d) > LibVarValue("ig_planpadviewnear", "128")) return 0;
	}
	else if (!IG_PadFlight(c, end)) return 0;
	if (LibVarValue("ig_viewdebug", "0")) BotAI_Print(PRT_MESSAGE, "igpadview %d end %.0f %.0f %.0f\n", c, end[0], end[1], end[2]);
	VectorSubtract(end, bs->origin, d);
	d[2] = 0;
	if (VectorLength(d) < 48) {
		VectorSet(d, bs->cur_ps.velocity[0], bs->cur_ps.velocity[1], 0);
		if (VectorLength(d) < 50) return 0;
	}
	bs->ideal_viewangles[YAW] = AngleMod(atan2(d[1], d[0]) * 180 / M_PI);
	bs->ideal_viewangles[PITCH] = 0;
	return 1;
}

/* The view on a flight the planner steers (libvar ig_planflightview, default
 * 1). With no enemy the stock look-ahead (or a random roam spot), clamped near
 * the push direction (be_interface_q2.c), chased a target that jumped around
 * while the push sat 70-90 degrees off the travel at speed: the view turned at
 * its 360 deg/s limit nonstop and the model spun, strafing sideways or
 * backwards (Billy: the model ended up strafe-jumping backwards). A
 * player holds forward and a side key, so his view is 45 degrees from the push,
 * toward where he is going: that, and level. */
int IG_PlanFlightView(bot_state_t *bs)
{
	int c = bs->client;
	vec3_t vh;
	float sp, vyaw, wyaw, d;

	if (!IG_PlanOn() || c < 0 || c >= MAX_CLIENTS || !LibVarValue("ig_planflightview", "2")) return 0;
	if (FloatTime() - igp_state[c].steered > 0.001f || !igp_state[c].setmove) return 0;
	VectorSet(vh, bs->cur_ps.velocity[0], bs->cur_ps.velocity[1], 0);
	sp = VectorNormalize(vh);
	if (sp < 250) return 0;
	vyaw = atan2(vh[1], vh[0]) * 180 / M_PI;
	wyaw = atan2(igp_state[c].wish[1], igp_state[c].wish[0]) * 180 / M_PI;
	d = AngleMod(wyaw - vyaw + 180) - 180;	/* the push's side of the travel */
	/* Billy's route: his view 5 degrees (median) off his travel, the strafe in
	 * the keys; mode 2 (default): the travel, leaning a little toward the push;
	 * mode 1: 45 degrees from the push (28 degrees off the travel) */
	if (LibVarValue("ig_planflightview", "2") >= 2) bs->ideal_viewangles[YAW] = AngleMod(vyaw + d * 0.1f);
	else bs->ideal_viewangles[YAW] = AngleMod(fabs(d) < 45 ? vyaw : wyaw - (d > 0 ? 45 : -45));
	bs->ideal_viewangles[PITCH] = 0;
	return 1;
}

/* ------------------------------------------------------- shared helpers
 * (from ai_ig_roam.c, removed with IG-7 roaming and IG-8 revenge, 2026-11-28) */

/* IG-27 ig_peace: bots pick no enemies (BotFindEnemy) and keep no traces to
 * hunt, so they only move: for watching their movement and testing routes. */
int IG_Peace(void)
{
	return trap_Cvar_VariableIntegerValue("ig_peace") != 0;
}

/* Diagnostic (cvar ig_movedebug, default 0): a line per think while the bot
 * seeks its long-term goal -- where it is, the goal, the travel type it is
 * executing and any failure -- to see why a bot mills around a spot. 2: only
 * failures and blocks. */
void IG_MoveDebug(bot_state_t *bs, bot_goal_t *goal, bot_moveresult_t *mr)
{
	int level = trap_Cvar_VariableIntegerValue("ig_movedebug");

	if (!level) return;
	if (level >= 2 && !mr->failure && !mr->blocked) return;
	BotAI_Print(PRT_MESSAGE, "ig: move %d at %.0f %.0f %.0f area %d goal %.0f %.0f %.0f area %d travel %d fail %d blocked %d flags %d ent %d reach %d\n",
				bs->client, bs->origin[0], bs->origin[1], bs->origin[2], bs->areanum,
				goal->origin[0], goal->origin[1], goal->origin[2], goal->areanum,
				mr->traveltype, mr->failure, mr->blocked, mr->flags, mr->blockentity, trap_AAS_AreaReachability(bs->areanum));
}
