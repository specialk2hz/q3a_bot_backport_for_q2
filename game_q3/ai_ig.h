/* ai_ig.h -- the instagib fork's decision code (ai_ig_*.c), entries in the
 * Colosseum fork's IG-SPECS.md. Every switch is a libvar the game sets,
 * off by default: off is upstream behaviour. */
#ifndef AI_IG_H
#define AI_IG_H

/* ai_ig_highground.c: idle bots take the high ground (ig_botnav) */
void IG_HighGroundThink(bot_state_t *bs);
void IG_HighGroundReplace(bot_state_t *bs);
/* ai_ig_plan.c: peace mode (IG-27) and the move debug line */
int  IG_Peace(void);
void IG_MoveDebug(bot_state_t *bs, bot_goal_t *goal, bot_moveresult_t *mr);

/* ai_ig_sling.c */
void IG_Slingshot(bot_state_t *bs, bot_goal_t *goal, bot_moveresult_t *moveresult);
void IG_CombatHook(bot_state_t *bs);

/* ai_ig_pmove.c -- Quake II's player movement, for prediction (IG-40) */
typedef struct {
	vec3_t	org, vel, groundnormal;
	int		ground, jumpheld, passent, mask, ducked;
	float	gravity, friction, maxspeed, time;
	int		contents, everhit;		/* at the feet now; ever, over the run */
	int		blocked, hitplayer, jumped;	/* hit a wall / a player, jumped, over the run */
	/* the hook (IG-40 step 2): 0 none, 1 flying, 2 pulling, 3 hanging (OSP, inside 64) */
	int		hook, hookstyle, hooksky, hooklost;	/* style 0 OSP, 1 LMCTF; lost: missed or hit sky */
	vec3_t	hookpos, hookdir;
	float	hookfly, hookpull, hookflytime;
	int		steps;	/* pmoves run; the hook flies after every second (the game frame's end) */
	int		area, pad, teleport;	/* the navigation area now; entered a jump pad / teleporter (sticky) */
	int		jumps;					/* jumps made over the run */
	int		waterlevel, waterjump;	/* PM_CatagorizePosition's 0-3; a jump out of water under way (no control) */
	float	falldmg, reltime;		/* fall damage taken over the run (P_FallingDamage); when the hook was let go (-1: never) */
	int		falldmgon, hookfallsafe;	/* the mode has fall damage; a hooked landing is spared (CTF's grapple) */
} igpm_t;
void IG_PmoveHookFire(igpm_t *p, float pitch, float yaw);
void IG_PmoveHookRelease(igpm_t *p);
void IG_PmoveHookAt(igpm_t *p, int state, const vec3_t pos, const vec3_t dir);
void IG_PmoveInit(igpm_t *p, const vec3_t org, const vec3_t vel, int ground, int passent, int withplayers);
void IG_Pmove(igpm_t *p, float fmove, float smove, float upmove, float pitch, float yaw, int msec);
int  IG_PmoveTraces(void);

/* ai_ig_plan.c -- the movement planner (IG-40) */
int  IG_PlanOn(void);
int  IG_PlanPadTop(bot_state_t *bs, bot_goal_t *goal, bot_moveresult_t *mr);
int  IG_PlanPadSlingOn(void);
int  IG_PlanFlightView(bot_state_t *bs);
int  IG_PlanPadOver(bot_state_t *bs);
int  IG_Plan(bot_state_t *bs, bot_goal_t *goal, bot_moveresult_t *mr);
float IG_PlanAffinity(bot_state_t *bs);		/* ai_ig_sling.c */
void IG_PlanNode(int c, const char *node);
int  IG_PlanViewSet(int c);
void IG_PlanTick(bot_state_t *bs);
void IG_PlanGuard(bot_state_t *bs, bot_input_t *bi);
int  IG_PlanFireUnsafe(bot_state_t *bs, const vec3_t anchor, int hold);
int  IG_PlanHookUnsafe(bot_state_t *bs, int hold);
int  IG_PlanFight(bot_state_t *bs);
int  IG_PlanPadFightFlight(bot_state_t *bs);	/* IG-40: a pad flight in a fight steers to its landing */
int  IG_PlanPadFightActive(int client);
void IG_PlanTakeFlight(int c);
int  IG_PlanRepositionUrge(int c);		/* ai_ig_sling.c */


/* ai_ig_arm.c: B2, arm up and fight only when armed (libvar ig_arm) */
int  IG_ArmOn(void);
int  IG_ArmArmed(bot_state_t *bs);
int  IG_ArmUpWanted(bot_state_t *bs);
int  IG_ArmUpGoal(bot_state_t *bs, int tfl, bot_goal_t *goal);
int IG_ArmDrillGoal(bot_state_t *bs, bot_goal_t *goal);
void IG_ArmRespawn(bot_state_t *bs);
int IG_ArmTripOn(bot_state_t *bs);	/* on an arm trip: short nearby detours */
int IG_ArmStatus(bot_state_t *bs, char *out, int size);	/* ig_chasebrain: the arm-up as a line */
const char *IG_PlanStatus(int c);	/* ig_chasebrain: the planner's move, or NULL (ai_ig_plan.c) */
void IG_AttackLog(bot_state_t *bs);	/* ig_attacklog: ai_ig_status.c */
void IG_CarryLog(bot_state_t *bs);	/* ig_carrylog: ai_ig_status.c */
void IG_FireLog(bot_state_t *bs);	/* ig_firelog: ai_ig_status.c */
void IG_BrainStatus(bot_state_t *bs);	/* ig_chasebrain: ai_ig_status.c */	/* a death: the next life starts its arm-up afresh */	/* the re-arm drill: back to the flag */
int  IG_ArmUnarmed(bot_state_t *bs);
int  IG_ArmRun(bot_state_t *bs);
int  IG_ArmHoldFire(bot_state_t *bs);
int  IG_SwimFire(bot_state_t *bs, bot_moveresult_t *mr);	/* a swimmer aims at its enemy: ai_ig_arm.c */
int  IG_CarrierDash(bot_state_t *bs);	/* B3: the capture dash: ai_ig_carrier.c */
int  IG_GrabAndGo(bot_state_t *bs);	/* B3: get in and get out: ai_ig_carrier.c */
int  IG_IgnoreEnemies(bot_state_t *bs);
int  IG_ArmTaskGoal(bot_state_t *bs, bot_goal_t *goal);	/* the task's goal for detour pricing: ai_ig_arm.c */
int  IG_RedArmourGoal(bot_state_t *bs, bot_goal_t *goal);	/* B7, the red armour for whoever is near (ig_raany): ai_ig_ra.c */
const char *IG_RedArmourState(int client);	/* B3: the dash or a grab: ai_ig_carrier.c */
int  IG_StandoffGoal(bot_state_t *bs, bot_goal_t *goal);
int  IG_ArmCarrierItem(bot_state_t *bs, int tfl, bot_goal_t *goal);	/* B3: a standoff carrier re-arms in our base: ai_ig_arm.c */	/* B3: the standoff hold: ai_ig_carrier.c */
const char *IG_HoldState(int client);
int  IG_ReturnDropped(bot_state_t *bs, bot_goal_t *goal);	/* B5: ai_ig_carrier.c */
int  IG_HuntGoal(bot_state_t *bs, bot_goal_t *goal);	/* B5: ai_ig_carrier.c */
int  IG_SearchGoal(bot_state_t *bs, bot_goal_t *goal);	/* B5: ai_ig_carrier.c */
/* CTF roles by share (ig_roles): ai_ig_roles.c */
enum { IGR_NONE, IGR_DEFEND, IGR_MID, IGR_ATTACK };
int  IG_RolesOn(void);
int  IG_Role(int client);
const char *IG_RoleName(int role);
void IG_RolesThink(bot_state_t *bs);
int  IG_MidGoal(bot_state_t *bs, bot_goal_t *goal);
/* role jobs (ig_rolejobs): ai_ig_roles.c */
enum { IGJ_NONE, IGJ_ESCORT, IGJ_CUTOFF, IGJ_RETURN, IGJ_WAIT, IGJ_HELPDEF };
int  IG_Job(int client);
int  IG_JobGoal(bot_state_t *bs, bot_goal_t *goal);
int  IG_GuardGoal(bot_state_t *bs, bot_goal_t *goal);	/* the defender's guard spots (ig_guard): ai_ig_guard.c */
void IG_GuardView(bot_state_t *bs);
const char *IG_GuardState(int client);
int  IG_Prefire(bot_state_t *bs, int weapon, float projspeed, int enemy, const vec3_t enemyorg, const vec3_t enemyvel, vec3_t aim);	/* pre-fire at our stand (ig_prefire) */
int  IG_PrefireHold(bot_state_t *bs);
int  IG_AltRoutesUse(void);	/* two-flag CTF's alternate routes (ig_altroutes): ai_ig_route.c */
void IG_RouteThink(bot_state_t *bs);	/* run log (ig_routelog) */
int  IG_TaskFocus(bot_state_t *bs);
int  IG_Runner(bot_state_t *bs);
int  IG_QuadGoal(bot_state_t *bs, bot_goal_t *goal);	/* the quad: runs and pushes (ig_quad) */
int  IG_QuadHolding(bot_state_t *bs);
int  IG_QuadRun(bot_state_t *bs);
int  IG_FCLocked(bot_state_t *bs);	/* a defender locked on to the enemy carrier (ig_fclock) */
int  IG_FCLockGoal(bot_state_t *bs, bot_goal_t *goal);
int  IG_FCLockSkip(bot_state_t *bs, aas_entityinfo_t *e);
const char *IG_FCLockState(bot_state_t *bs);
void IG_FCLockDied(bot_state_t *bs);
void IG_StillWatch(bot_state_t *bs);
int  IG_StillGoal(bot_state_t *bs, int ok, bot_goal_t *goal);
int  IG_CarrierDetourOff(bot_state_t *bs, bot_goal_t *goal);
void IG_RoleReport(bot_state_t *bs);
int IG_EscortFirst(bot_state_t *bs);
int IG_EscortJoinGoal(bot_state_t *bs, bot_goal_t *goal);
int IG_EscortJoined(int client);
int  IG_InterceptGoal(bot_state_t *bs, bot_goal_t *goal);
void IG_CallSee(bot_state_t *bs, int carrier, const vec3_t where);
void IG_CallThink(bot_state_t *bs);
float IG_CallAlong(bot_state_t *bs, const vec3_t p);
void IG_StatusText(bot_state_t *bs, char *out, int size);	/* the chase line's text (ai_ig_status.c) */	/* the standstill watch (ig_stilllog) */
int  IG_StackNeed(bot_state_t *bs);	/* an attacker's armour before it leaves its half (ig_stack) */
int  IG_DoorRound(bot_state_t *bs, aas_entityinfo_t *e, vec3_t movedir);	/* round a rotating door's slab (ig_doorround) */
const char *IG_QuadState(int client);
int  IG_CarrierOnly(bot_state_t *bs);	/* after our carrier: no other enemy (ig_carrierfocus) */	/* the team's flag runner (ig_runner) */	/* returners keep to the task (ig_taskfocus) */
int  IG_WaysOn(bot_state_t *bs);	/* the way by the situation (ig_altroutes 3) */
int  IG_WayPick(bot_state_t *bs, int base, struct aas_altroutegoal_s *ways, int n);
int  IG_PrefireDrillNoItems(bot_state_t *bs);	/* the pre-fire drill (ig_prefiredrill): ai_ig_guard.c */
int  IG_FCChaseEnemy(bot_state_t *bs);	/* chasing the enemy carrier (ig_fcchase): ai_ig_fcchase.c */
int  IG_FCChaseNoItems(bot_state_t *bs);
int  IG_FCChaseRun(bot_state_t *bs);
int  IG_FCChaseGoal(bot_state_t *bs, bot_goal_t *goal);
const char *IG_JobState(int client);
int  IG_OurFlagCarried(bot_state_t *bs);	/* an enemy carries our flag: ai_ig_carrier.c */
const char *IG_ReturnState(int client);	/* B5, for the chase line: ai_ig_carrier.c */	/* B3: the hold, for the chase line: ai_ig_carrier.c */
void IG_ArmAttackDist(bot_state_t *bs, float *dist, float *range);
int  IG_WeapKeep(bot_state_t *bs, int pick);

#endif

