/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

/*****************************************************************************
 * name:		be_ai_move.c
 *
 * desc:		bot movement AI
 *
 * $Archive: /MissionPack/code/botlib/be_ai_move.c $
 *
 *****************************************************************************/

#include "../game_q3/q_shared.h"
#include "l_memory.h"
#include "l_libvar.h"
#include "l_utils.h"
#include "l_script.h"
#include "l_precomp.h"
#include "l_struct.h"
#include "aasfile.h"
#include "../game_q3/botlib.h"
#include "../game_q3/be_aas.h"
#include "be_aas_funcs.h"
#include "be_interface.h"

#include "../game_q3/be_ea.h"
#include "../game_q3/be_ai_goal.h"
#include "../game_q3/be_ai_move.h"
#include "be_ig_hook.h" /* IG: */
#include "be_aas_def.h" /* IG: IG-37, the drill reads the reachabilities */


//#define DEBUG_AI_MOVE
//#define DEBUG_ELEVATOR
//#define DEBUG_GRAPPLE

//movement state
//NOTE: the moveflags MFL_ONGROUND, MFL_TELEPORTED, MFL_WATERJUMP and
//		MFL_GRAPPLEPULL must be set outside the movement code
typedef struct bot_movestate_s
{
	//input vars (all set outside the movement code)
	vec3_t origin;								//origin of the bot
	vec3_t velocity;							//velocity of the bot
	vec3_t viewoffset;							//view offset
	int entitynum;								//entity number of the bot
	int client;									//client number of the bot
	float thinktime;							//time the bot thinks
	int presencetype;							//presencetype of the bot
	vec3_t viewangles;							//view angles of the bot
	//state vars
	int areanum;								//area the bot is in
	int lastareanum;							//last area the bot was in
	int lastgoalareanum;						//last goal area number
	int lastreachnum;							//last reachability number
	vec3_t lastorigin;							//origin previous cycle
	int reachareanum;							//area number of the reachabilty
	int moveflags;								//movement flags
	int jumpreach;								//set when jumped
	int trainreach;								//Q2: set when on the train of a ride
	float grapplevisible_time;					//last time the grapple was visible
	float lastgrappledist;						//last distance to the grapple end
	float reachability_time;					//time to use current reachability
	int avoidreach[MAX_AVOIDREACH];				//reachabilities to avoid
	float avoidreachtimes[MAX_AVOIDREACH];		//times to avoid the reachabilities
	int avoidreachtries[MAX_AVOIDREACH];		//number of tries before avoiding
	//
	bot_avoidspot_t avoidspots[MAX_AVOIDSPOTS];	//spots to avoid
	int numavoidspots;
} bot_movestate_t;

//used to avoid reachability links for some time after being used
#define AVOIDREACH
#define AVOIDREACH_TIME			6		//avoid links for 6 seconds after use
#define AVOIDREACH_TRIES		4
//prediction times
#define PREDICTIONTIME_JUMP	3		//in seconds
#define PREDICTIONTIME_MOVE	2		//in seconds
//weapon indexes for weapon jumping
#define WEAPONINDEX_ROCKET_LAUNCHER		5
#define WEAPONINDEX_BFG					9

#define MODELTYPE_FUNC_PLAT		1
#define MODELTYPE_FUNC_BOB		2
#define MODELTYPE_FUNC_DOOR		3
#define MODELTYPE_FUNC_STATIC	4
#define MODELTYPE_FUNC_PLAT2	5		//Q2: Rogue's lift, it waits to be called
#define MODELTYPE_FUNC_TRAIN	6		//Q2: func_train, ridden (TRAVEL_FUNCTRAIN)

libvar_t *sv_maxstep;
libvar_t *sv_maxbarrier;
libvar_t *sv_gravity;
libvar_t *weapindex_rocketlauncher;
libvar_t *weapindex_bfg10k;
libvar_t *weapindex_grapple;
libvar_t *entitytypemissile;
libvar_t *offhandgrapple;
libvar_t *cmd_grappleoff;
libvar_t *cmd_grappleon;
//type of model, func_plat or func_bobbing
int modeltypes[MAX_MODELS];
static char ig_modelwall[MAX_MODELS];	/* IG: func_wall models (ig_funcwall) */
//Q2: func_plat2 used by a button or a trigger (it has a targetname)
int modeltargeted[MAX_MODELS];
//Q2: origin of a func_plat2 in its top position
float modeltopz[MAX_MODELS];
//Q2: where each func_train is along its path, followed from frame to frame
//(a train going to and fro is on two segments at once)
static float trainpos[MAX_MODELS], trainpostime[MAX_MODELS];

bot_movestate_t *botmovestates[MAX_CLIENTS+1];

//========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//========================================================================
int BotAllocMoveState(void)
{
	int i;

	for (i = 1; i <= MAX_CLIENTS; i++)
	{
		if (!botmovestates[i])
		{
			botmovestates[i] = GetClearedMemory(sizeof(bot_movestate_t));
			return i;
		} //end if
	} //end for
	return 0;
} //end of the function BotAllocMoveState
//========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//========================================================================
void BotFreeMoveState(int handle)
{
	if (handle <= 0 || handle > MAX_CLIENTS)
	{
		botimport.Print(PRT_FATAL, "move state handle %d out of range\n", handle);
		return;
	} //end if
	if (!botmovestates[handle])
	{
		botimport.Print(PRT_FATAL, "invalid move state %d\n", handle);
		return;
	} //end if
	FreeMemory(botmovestates[handle]);
	botmovestates[handle] = NULL;
} //end of the function BotFreeMoveState
//========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//========================================================================
bot_movestate_t *BotMoveStateFromHandle(int handle)
{
	if (handle <= 0 || handle > MAX_CLIENTS)
	{
		botimport.Print(PRT_FATAL, "move state handle %d out of range\n", handle);
		return NULL;
	} //end if
	if (!botmovestates[handle])
	{
		botimport.Print(PRT_FATAL, "invalid move state %d\n", handle);
		return NULL;
	} //end if
	return botmovestates[handle];
} //end of the function BotMoveStateFromHandle
//========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//========================================================================
void BotInitMoveState(int handle, bot_initmove_t *initmove)
{
	bot_movestate_t *ms;

	ms = BotMoveStateFromHandle(handle);
	if (!ms) return;
	VectorCopy(initmove->origin, ms->origin);
	VectorCopy(initmove->velocity, ms->velocity);
	VectorCopy(initmove->viewoffset, ms->viewoffset);
	ms->entitynum = initmove->entitynum;
	ms->client = initmove->client;
	ms->thinktime = initmove->thinktime;
	ms->presencetype = initmove->presencetype;
	VectorCopy(initmove->viewangles, ms->viewangles);
	//
	ms->moveflags &= ~MFL_ONGROUND;
	if (initmove->or_moveflags & MFL_ONGROUND) ms->moveflags |= MFL_ONGROUND;
	ms->moveflags &= ~MFL_TELEPORTED;	
	if (initmove->or_moveflags & MFL_TELEPORTED) ms->moveflags |= MFL_TELEPORTED;
	ms->moveflags &= ~MFL_WATERJUMP;
	if (initmove->or_moveflags & MFL_WATERJUMP) ms->moveflags |= MFL_WATERJUMP;
	ms->moveflags &= ~MFL_WALK;
	if (initmove->or_moveflags & MFL_WALK) ms->moveflags |= MFL_WALK;
	ms->moveflags &= ~MFL_GRAPPLEPULL;
	if (initmove->or_moveflags & MFL_GRAPPLEPULL) ms->moveflags |= MFL_GRAPPLEPULL;
} //end of the function BotInitMoveState
//========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//========================================================================
float AngleDiff(float ang1, float ang2)
{
	float diff;

	diff = ang1 - ang2;
	if (ang1 > ang2)
	{
		if (diff > 180.0) diff -= 360.0;
	} //end if
	else
	{
		if (diff < -180.0) diff += 360.0;
	} //end else
	return diff;
} //end of the function AngleDiff
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotFuzzyPointReachabilityArea(vec3_t origin)
{
	int firstareanum, j, x, y, z;
	int areas[10], numareas, areanum, bestareanum;
	float dist, bestdist;
	vec3_t points[10], v, end;

	firstareanum = 0;
	areanum = AAS_PointAreaNum(origin);
	if (areanum)
	{
		firstareanum = areanum;
		if (AAS_AreaReachability(areanum)) return areanum;
	} //end if
	VectorCopy(origin, end);
	end[2] += 4;
	numareas = AAS_TraceAreas(origin, end, areas, points, 10);
	for (j = 0; j < numareas; j++)
	{
		if (AAS_AreaReachability(areas[j])) return areas[j];
	} //end for
	bestdist = 999999;
	bestareanum = 0;
	for (z = 1; z >= -1; z -= 1)
	{
		for (x = 1; x >= -1; x -= 1)
		{
			for (y = 1; y >= -1; y -= 1)
			{
				VectorCopy(origin, end);
				end[0] += x * 8;
				end[1] += y * 8;
				end[2] += z * 12;
				numareas = AAS_TraceAreas(origin, end, areas, points, 10);
				for (j = 0; j < numareas; j++)
				{
					if (AAS_AreaReachability(areas[j]))
					{
						VectorSubtract(points[j], origin, v);
						dist = VectorLength(v);
						if (dist < bestdist)
						{
							bestareanum = areas[j];
							bestdist = dist;
						} //end if
					} //end if
					if (!firstareanum) firstareanum = areas[j];
				} //end for
			} //end for
		} //end for
		if (bestareanum) return bestareanum;
	} //end for
	return firstareanum;
} //end of the function BotFuzzyPointReachabilityArea
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotReachabilityArea(vec3_t origin, int client)
{
	int modelnum, modeltype, reachnum, areanum;
	aas_reachability_t reach;
	vec3_t org, end, mins, maxs, up = {0, 0, 1};
	bsp_trace_t bsptrace;
	aas_trace_t trace;

	//check if the bot is standing on something
	AAS_PresenceTypeBoundingBox(PRESENCE_CROUCH, mins, maxs);
	VectorMA(origin, -3, up, end);
	bsptrace = AAS_Trace(origin, mins, maxs, end, client, CONTENTS_SOLID|CONTENTS_PLAYERCLIP);
	if (!bsptrace.startsolid && bsptrace.fraction < 1 && bsptrace.ent != ENTITYNUM_NONE)
	{
		//if standing on the world the bot should be in a valid area
		if (bsptrace.ent == ENTITYNUM_WORLD)
		{
			return BotFuzzyPointReachabilityArea(origin);
		} //end if

		modelnum = AAS_EntityModelindex(bsptrace.ent);
		modeltype = modeltypes[modelnum];

		//if standing on a func_plat or func_bobbing then the bot is assumed to be
		//in the area the reachability points to
		if (modeltype == MODELTYPE_FUNC_PLAT || modeltype == MODELTYPE_FUNC_PLAT2 ||
			modeltype == MODELTYPE_FUNC_BOB)
		{
			reachnum = AAS_NextModelReachability(0, modelnum);
			if (reachnum)
			{
				AAS_ReachabilityFromNum(reachnum, &reach);
				// IG (ig_platarea, with ig_botnav): a plat well below its top is not there yet --
				// the area it is really in, so a bot that grappled down a lift shaft onto the plat
				// steps off toward a goal down there, instead of standing still as the plat carries
				// it back up (q2ctf1's railguns, 2026-11-29: 5 s of an 11 s trip). Riding up still
				// works: from the bottom the route is the elevator itself.
				if (LibVarValue("ig_platarea", "0") && origin[2] < reach.end[2] - 64)
				{
					int real = BotFuzzyPointReachabilityArea(origin);
					if (real && AAS_AreaReachability(real)) return real;
				} //end if
				return reach.areanum;
			} //end if
		} //end else if

		//if the bot is swimming the bot should be in a valid area
		if (AAS_Swimming(origin))
		{
			return BotFuzzyPointReachabilityArea(origin);
		} //end if
		//
		areanum = BotFuzzyPointReachabilityArea(origin);
		//if the bot is in an area with reachabilities
		if (areanum && AAS_AreaReachability(areanum)) return areanum;
		//trace down till the ground is hit because the bot is standing on some other entity
		VectorCopy(origin, org);
		VectorCopy(org, end);
		end[2] -= 800;
		trace = AAS_TraceClientBBox(org, end, PRESENCE_CROUCH, -1);
		if (!trace.startsolid)
		{
			VectorCopy(trace.endpos, org);
		} //end if
		//
		return BotFuzzyPointReachabilityArea(org);
	} //end if
	//
	return BotFuzzyPointReachabilityArea(origin);
} //end of the function BotReachabilityArea
//===========================================================================
// returns the reachability area the bot is in
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
/*
int BotReachabilityArea(vec3_t origin, int testground)
{
	int firstareanum, i, j, x, y, z;
	int areas[10], numareas, areanum, bestareanum;
	float dist, bestdist;
	vec3_t org, end, points[10], v;
	aas_trace_t trace;

	firstareanum = 0;
	for (i = 0; i < 2; i++)
	{
		VectorCopy(origin, org);
		//if test at the ground (used when bot is standing on an entity)
		if (i > 0)
		{
			VectorCopy(origin, end);
			end[2] -= 800;
			trace = AAS_TraceClientBBox(origin, end, PRESENCE_CROUCH, -1);
			if (!trace.startsolid)
			{
				VectorCopy(trace.endpos, org);
			} //end if
		} //end if

		firstareanum = 0;
		areanum = AAS_PointAreaNum(org);
		if (areanum)
		{
			firstareanum = areanum;
			if (AAS_AreaReachability(areanum)) return areanum;
		} //end if
		bestdist = 999999;
		bestareanum = 0;
		for (z = 1; z >= -1; z -= 1)
		{
			for (x = 1; x >= -1; x -= 1)
			{
				for (y = 1; y >= -1; y -= 1)
				{
					VectorCopy(org, end);
					end[0] += x * 8;
					end[1] += y * 8;
					end[2] += z * 12;
					numareas = AAS_TraceAreas(org, end, areas, points, 10);
					for (j = 0; j < numareas; j++)
					{
						if (AAS_AreaReachability(areas[j]))
						{
							VectorSubtract(points[j], org, v);
							dist = VectorLength(v);
							if (dist < bestdist)
							{
								bestareanum = areas[j];
								bestdist = dist;
							} //end if
						} //end if
					} //end for
				} //end for
			} //end for
			if (bestareanum) return bestareanum;
		} //end for
		if (!testground) break;
	} //end for
//#ifdef DEBUG
	//botimport.Print(PRT_MESSAGE, "no reachability area\n");
//#endif //DEBUG
	return firstareanum;
} //end of the function BotReachabilityArea*/
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotOnMover(vec3_t origin, int entnum, aas_reachability_t *reach)
{
	int i, modelnum;
	vec3_t mins, maxs, modelorigin, org, end;
	vec3_t angles = {0, 0, 0};
	vec3_t boxmins = {-16, -16, -8}, boxmaxs = {16, 16, 8};
	bsp_trace_t trace;

	modelnum = reach->facenum & 0x0000FFFF;
	//get some bsp model info
	AAS_BSPModelMinsMaxsOrigin(modelnum, angles, mins, maxs, NULL);
	//
	if (!AAS_OriginOfMoverWithModelNum(modelnum, modelorigin))
	{
		botimport.Print(PRT_MESSAGE, "no entity with model %d\n", modelnum);
		return false;
	} //end if
	//
	for (i = 0; i < 2; i++)
	{
		if (origin[i] > modelorigin[i] + maxs[i] + 16) return false;
		if (origin[i] < modelorigin[i] + mins[i] - 16) return false;
	} //end for
	//
	VectorCopy(origin, org);
	org[2] += 24;
	VectorCopy(origin, end);
	end[2] -= 48;
	//
	trace = AAS_Trace(org, boxmins, boxmaxs, end, entnum, CONTENTS_SOLID|CONTENTS_PLAYERCLIP);
	if (!trace.startsolid && !trace.allsolid)
	{
		//NOTE: the reachability face number is the model number of the elevator
		if (trace.ent != ENTITYNUM_NONE && AAS_EntityModelNum(trace.ent) == modelnum)
		{
			return true;
		} //end if
	} //end if
	return false;
} //end of the function BotOnMover
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int MoverDown(aas_reachability_t *reach)
{
	int modelnum;
	vec3_t mins, maxs, origin;
	vec3_t angles = {0, 0, 0};

	modelnum = reach->facenum & 0x0000FFFF;
	//get some bsp model info
	AAS_BSPModelMinsMaxsOrigin(modelnum, angles, mins, maxs, origin);
	//
	if (!AAS_OriginOfMoverWithModelNum(modelnum, origin))
	{
		botimport.Print(PRT_MESSAGE, "no entity with model %d\n", modelnum);
		return false;
	} //end if
	//if the top of the plat is below the reachability start point
	if (origin[2] + maxs[2] < reach->start[2]) return true;
	return false;
} //end of the function MoverDown
//========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//========================================================================
void BotSetBrushModelTypes(void)
{
	int ent, modelnum;
	char classname[MAX_EPAIRKEY], model[MAX_EPAIRKEY];
	vec3_t origin;

	Com_Memset(modeltypes, 0, MAX_MODELS * sizeof(int));
	Com_Memset(modeltargeted, 0, MAX_MODELS * sizeof(int));
	Com_Memset(ig_modelwall, 0, sizeof(ig_modelwall));
	//Q2: the func_train paths (AAS_InitTrainPaths, be_aas_reach.c)
	AAS_InitTrainPaths();
	Com_Memset(trainpostime, 0, sizeof(trainpostime));
	Com_Memset(modeltopz, 0, MAX_MODELS * sizeof(float));
	//
	for (ent = AAS_NextBSPEntity(0); ent; ent = AAS_NextBSPEntity(ent))
	{
		if (!AAS_ValueForBSPEpairKey(ent, "classname", classname, MAX_EPAIRKEY)) continue;
		if (!AAS_ValueForBSPEpairKey(ent, "model", model, MAX_EPAIRKEY)) continue;
		if (model[0]) modelnum = atoi(model+1);
		else modelnum = 0;

		if (modelnum < 0 || modelnum >= MAX_MODELS)
		{
			botimport.Print(PRT_MESSAGE, "entity %s model number out of range\n", classname);
			continue;
		} //end if

		if (!Q_stricmp(classname, "func_bobbing"))
			modeltypes[modelnum] = MODELTYPE_FUNC_BOB;
		else if (!Q_stricmp(classname, "func_plat"))
			modeltypes[modelnum] = MODELTYPE_FUNC_PLAT;
		else if (!Q_stricmp(classname, "func_plat2"))
		{
			modeltypes[modelnum] = MODELTYPE_FUNC_PLAT2;
			modeltargeted[modelnum] = AAS_ValueForBSPEpairKey(ent, "targetname", model, MAX_EPAIRKEY);
			if (AAS_VectorForBSPEpairKey(ent, "origin", origin)) modeltopz[modelnum] = origin[2];
		} //end else if
		else if (!Q_stricmp(classname, "func_train"))
			modeltypes[modelnum] = MODELTYPE_FUNC_TRAIN;
		else if (!Q_stricmp(classname, "func_door"))
			modeltypes[modelnum] = MODELTYPE_FUNC_DOOR;
		else if (!Q_stricmp(classname, "func_static"))
			modeltypes[modelnum] = MODELTYPE_FUNC_STATIC;
		/* IG: noted for ig_funcwall, whatever its setting (read per move) */
		else if (!Q_stricmp(classname, "func_wall"))
			ig_modelwall[modelnum] = 1;
	} //end for
} //end of the function BotSetBrushModelTypes
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotOnTopOfEntity(bot_movestate_t *ms)
{
	vec3_t mins, maxs, end, up = {0, 0, 1};
	bsp_trace_t trace;

	AAS_PresenceTypeBoundingBox(ms->presencetype, mins, maxs);
	VectorMA(ms->origin, -3, up, end);
	trace = AAS_Trace(ms->origin, mins, maxs, end, ms->entitynum, CONTENTS_SOLID|CONTENTS_PLAYERCLIP);
	if (!trace.startsolid && (trace.ent != ENTITYNUM_WORLD && trace.ent != ENTITYNUM_NONE) )
	{
		return trace.ent;
	} //end if
	return -1;
} //end of the function BotOnTopOfEntity
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotValidTravel(vec3_t origin, aas_reachability_t *reach, int travelflags)
{
	//if the reachability uses an unwanted travel type
	if (AAS_TravelFlagForType(reach->traveltype) & ~travelflags) return false;
	//don't go into areas with bad travel types
	if (AAS_AreaContentsTravelFlags(reach->areanum) & ~travelflags) return false;
	return true;
} //end of the function BotValidTravel
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
void BotAddToAvoidReach(bot_movestate_t *ms, int number, float avoidtime)
{
	int i;

	for (i = 0; i < MAX_AVOIDREACH; i++)
	{
		if (ms->avoidreach[i] == number)
		{
			if (ms->avoidreachtimes[i] > AAS_Time()) ms->avoidreachtries[i]++;
			else ms->avoidreachtries[i] = 1;
			ms->avoidreachtimes[i] = AAS_Time() + avoidtime;
			return;
		} //end if
	} //end for
	//add the reachability to the reachabilities to avoid for a while
	for (i = 0; i < MAX_AVOIDREACH; i++)
	{
		if (ms->avoidreachtimes[i] < AAS_Time())
		{
			ms->avoidreach[i] = number;
			ms->avoidreachtimes[i] = AAS_Time() + avoidtime;
			ms->avoidreachtries[i] = 1;
			return;
		} //end if
	} //end for
} //end of the function BotAddToAvoidReach
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
float DistanceFromLineSquared(vec3_t p, vec3_t lp1, vec3_t lp2)
{
	vec3_t proj, dir;
	int j;

	AAS_ProjectPointOntoVector(p, lp1, lp2, proj);
	for (j = 0; j < 3; j++)
		if ((proj[j] > lp1[j] && proj[j] > lp2[j]) ||
			(proj[j] < lp1[j] && proj[j] < lp2[j]))
			break;
	if (j < 3) {
		if (fabs(proj[j] - lp1[j]) < fabs(proj[j] - lp2[j]))
			VectorSubtract(p, lp1, dir);
		else
			VectorSubtract(p, lp2, dir);
		return VectorLengthSquared(dir);
	}
	VectorSubtract(p, proj, dir);
	return VectorLengthSquared(dir);
} //end of the function DistanceFromLineSquared
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
float VectorDistanceSquared(vec3_t p1, vec3_t p2)
{
	vec3_t dir;
	VectorSubtract(p2, p1, dir);
	return VectorLengthSquared(dir);
} //end of the function VectorDistanceSquared
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotAvoidSpots(vec3_t origin, aas_reachability_t *reach, bot_avoidspot_t *avoidspots, int numavoidspots)
{
	int checkbetween, i, type;
	float squareddist, squaredradius;

	switch(reach->traveltype & TRAVELTYPE_MASK)
	{
		case TRAVEL_WALK: checkbetween = true; break;
		case TRAVEL_CROUCH: checkbetween = true; break;
		case TRAVEL_BARRIERJUMP: checkbetween = true; break;
		case TRAVEL_LADDER: checkbetween = true; break;
		case TRAVEL_WALKOFFLEDGE: checkbetween = false; break;
		case TRAVEL_JUMP: checkbetween = false; break;
		case TRAVEL_STRAFEJUMP: checkbetween = false; break;	// IG: IG-47
		case TRAVEL_SWIM: checkbetween = true; break;
		case TRAVEL_WATERJUMP: checkbetween = true; break;
		case TRAVEL_TELEPORT: checkbetween = false; break;
		case TRAVEL_ELEVATOR: checkbetween = false; break;
		case TRAVEL_GRAPPLEHOOK: checkbetween = false; break;
		case TRAVEL_ROCKETJUMP: checkbetween = false; break;
		case TRAVEL_BFGJUMP: checkbetween = false; break;
		case TRAVEL_JUMPPAD: checkbetween = false; break;
		case TRAVEL_FUNCBOB: checkbetween = false; break;
		case TRAVEL_FUNCTRAIN: checkbetween = false; break;
		default: checkbetween = true; break;
	} //end switch

	type = AVOID_CLEAR;
	for (i = 0; i < numavoidspots; i++)
	{
		squaredradius = Square(avoidspots[i].radius);
		squareddist = DistanceFromLineSquared(avoidspots[i].origin, origin, reach->start);
		// if moving towards the avoid spot
		if (squareddist < squaredradius &&
			VectorDistanceSquared(avoidspots[i].origin, origin) > squareddist)
		{
			type = avoidspots[i].type;
		} //end if
		else if (checkbetween) {
			squareddist = DistanceFromLineSquared(avoidspots[i].origin, reach->start, reach->end);
			// if moving towards the avoid spot
			if (squareddist < squaredradius &&
				VectorDistanceSquared(avoidspots[i].origin, reach->start) > squareddist)
			{
				type = avoidspots[i].type;
			} //end if
		} //end if
		else
		{
			VectorDistanceSquared(avoidspots[i].origin, reach->end);
			// if the reachability leads closer to the avoid spot
			if (squareddist < squaredradius && 
				VectorDistanceSquared(avoidspots[i].origin, reach->start) > squareddist)
			{
				type = avoidspots[i].type;
			} //end if
		} //end else
		if (type == AVOID_ALWAYS)
			return type;
	} //end for
	return type;
} //end of the function BotAvoidSpots
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
void BotAddAvoidSpot(int movestate, vec3_t origin, float radius, int type)
{
	bot_movestate_t *ms;

	ms = BotMoveStateFromHandle(movestate);
	if (!ms) return;
	if (type == AVOID_CLEAR)
	{
		ms->numavoidspots = 0;
		return;
	} //end if

	if (ms->numavoidspots >= MAX_AVOIDSPOTS)
		return;
	VectorCopy(origin, ms->avoidspots[ms->numavoidspots].origin);
	ms->avoidspots[ms->numavoidspots].radius = radius;
	ms->avoidspots[ms->numavoidspots].type = type;
	ms->numavoidspots++;
} //end of the function BotAddAvoidSpot
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotGetReachabilityToGoal(vec3_t origin, int areanum,
									  int lastgoalareanum, int lastareanum,
									  int *avoidreach, float *avoidreachtimes, int *avoidreachtries,
									  bot_goal_t *goal, int travelflags,
									  struct bot_avoidspot_s *avoidspots, int numavoidspots, int *flags)
{
	int i, t, besttime, bestreachnum, reachnum;
	aas_reachability_t reach;

	//if not in a valid area
	if (!areanum) return 0;
	//
	if (AAS_AreaDoNotEnter(areanum) || AAS_AreaDoNotEnter(goal->areanum))
	{
		travelflags |= TFL_DONOTENTER;
	} //end if
	//use the routing to find the next area to go to
	besttime = 0;
	bestreachnum = 0;
	//
	for (reachnum = AAS_NextAreaReachability(areanum, 0); reachnum;
		reachnum = AAS_NextAreaReachability(areanum, reachnum))
	{
#ifdef AVOIDREACH
		//check if it isn't a reachability to avoid
		for (i = 0; i < MAX_AVOIDREACH; i++)
		{
			if (avoidreach[i] == reachnum && avoidreachtimes[i] >= AAS_Time()) break;
		} //end for
		if (i != MAX_AVOIDREACH && avoidreachtries[i] > AVOIDREACH_TRIES)
		{
#ifdef DEBUG
			if (botDeveloper)
			{
				botimport.Print(PRT_MESSAGE, "avoiding reachability %d\n", avoidreach[i]);
			} //end if
#endif //DEBUG
			continue;
		} //end if
#endif //AVOIDREACH
		//get the reachability from the number
		AAS_ReachabilityFromNum(reachnum, &reach);
		//NOTE: do not go back to the previous area if the goal didn't change
		//NOTE: is this actually avoidance of local routing minima between two areas???
		if (lastgoalareanum == goal->areanum && reach.areanum == lastareanum) continue;
		//if (AAS_AreaContentsTravelFlags(reach.areanum) & ~travelflags) continue;
		//if the travel isn't valid
		if (!BotValidTravel(origin, &reach, travelflags)) continue;
		//get the travel time
		t = AAS_AreaTravelTimeToGoalArea(reach.areanum, reach.end, goal->areanum, travelflags);
		//if the goal area isn't reachable from the reachable area
		if (!t) continue;
		//if the bot should not use this reachability to avoid bad spots
		if (BotAvoidSpots(origin, &reach, avoidspots, numavoidspots)) {
			if (flags) {
				*flags |= MOVERESULT_BLOCKEDBYAVOIDSPOT;
			}
			continue;
		}
		//add the travel time towards the area
		t += reach.traveltime;// + AAS_AreaTravelTime(areanum, origin, reach.start);
		//if the travel time is better than the ones already found
		if (!besttime || t < besttime)
		{
			besttime = t;
			bestreachnum = reachnum;
		} //end if
	} //end for
	//
	return bestreachnum;
} //end of the function BotGetReachabilityToGoal
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
int BotAddToTarget(vec3_t start, vec3_t end, float maxdist, float *dist, vec3_t target)
{
	vec3_t dir;
	float curdist;

	VectorSubtract(end, start, dir);
	curdist = VectorNormalize(dir);
	if (*dist + curdist < maxdist)
	{
		VectorCopy(end, target);
		*dist += curdist;
		return false;
	} //end if
	else
	{
		VectorMA(start, maxdist - *dist, dir, target);
		*dist = maxdist;
		return true;
	} //end else
} //end of the function BotAddToTarget

int BotMovementViewTarget(int movestate, bot_goal_t *goal, int travelflags, float lookahead, vec3_t target)
{
	aas_reachability_t reach;
	int reachnum, lastareanum;
	bot_movestate_t *ms;
	vec3_t end;
	float dist;

	ms = BotMoveStateFromHandle(movestate);
	if (!ms) return false;
	//if the bot has no goal or no last reachability
	if (!ms->lastreachnum || !goal) return false;

	reachnum = ms->lastreachnum;
	VectorCopy(ms->origin, end);
	lastareanum = ms->lastareanum;
	dist = 0;
	while(reachnum && dist < lookahead)
	{
		AAS_ReachabilityFromNum(reachnum, &reach);
		if (BotAddToTarget(end, reach.start, lookahead, &dist, target)) return true;
		//never look beyond teleporters
		if ((reach.traveltype & TRAVELTYPE_MASK) == TRAVEL_TELEPORT) return true;
		//never look beyond the weapon jump point
		if ((reach.traveltype & TRAVELTYPE_MASK) == TRAVEL_ROCKETJUMP) return true;
		if ((reach.traveltype & TRAVELTYPE_MASK) == TRAVEL_BFGJUMP) return true;
		//don't add jump pad distances
		if ((reach.traveltype & TRAVELTYPE_MASK) != TRAVEL_JUMPPAD &&
			(reach.traveltype & TRAVELTYPE_MASK) != TRAVEL_ELEVATOR &&
			(reach.traveltype & TRAVELTYPE_MASK) != TRAVEL_FUNCBOB &&
			(reach.traveltype & TRAVELTYPE_MASK) != TRAVEL_FUNCTRAIN)
		{
			if (BotAddToTarget(reach.start, reach.end, lookahead, &dist, target)) return true;
		} //end if
		reachnum = BotGetReachabilityToGoal(reach.end, reach.areanum,
						ms->lastgoalareanum, lastareanum,
							ms->avoidreach, ms->avoidreachtimes, ms->avoidreachtries,
									goal, travelflags, NULL, 0, NULL);
		VectorCopy(reach.end, end);
		lastareanum = reach.areanum;
		if (lastareanum == goal->areanum)
		{
			BotAddToTarget(reach.end, goal->origin, lookahead, &dist, target);
			return true;
		} //end if
	} //end while
	//
	return false;
} //end of the function BotMovementViewTarget
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotVisible(int ent, vec3_t eye, vec3_t target)
{
	bsp_trace_t trace;

	trace = AAS_Trace(eye, NULL, NULL, target, ent, CONTENTS_SOLID|CONTENTS_PLAYERCLIP);
	if (trace.fraction >= 1) return true;
	return false;
} //end of the function BotVisible
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotPredictVisiblePosition(vec3_t origin, int areanum, bot_goal_t *goal, int travelflags, vec3_t target)
{
	aas_reachability_t reach;
	int reachnum, lastgoalareanum, lastareanum, i;
	int avoidreach[MAX_AVOIDREACH];
	float avoidreachtimes[MAX_AVOIDREACH];
	int avoidreachtries[MAX_AVOIDREACH];
	vec3_t end;

	//if the bot has no goal or no last reachability
	if (!goal) return false;
	//if the areanum is not valid
	if (!areanum) return false;
	//if the goal areanum is not valid
	if (!goal->areanum) return false;

	Com_Memset(avoidreach, 0, MAX_AVOIDREACH * sizeof(int));
	lastgoalareanum = goal->areanum;
	lastareanum = areanum;
	VectorCopy(origin, end);
	//only do 20 hops
	for (i = 0; i < 20 && (areanum != goal->areanum); i++)
	{
		//
		reachnum = BotGetReachabilityToGoal(end, areanum,
						lastgoalareanum, lastareanum,
							avoidreach, avoidreachtimes, avoidreachtries,
									goal, travelflags, NULL, 0, NULL);
		if (!reachnum) return false;
		AAS_ReachabilityFromNum(reachnum, &reach);
		//
		if (BotVisible(goal->entitynum, goal->origin, reach.start))
		{
			VectorCopy(reach.start, target);
			return true;
		} //end if
		//
		if (BotVisible(goal->entitynum, goal->origin, reach.end))
		{
			VectorCopy(reach.end, target);
			return true;
		} //end if
		//
		if (reach.areanum == goal->areanum)
		{
			VectorCopy(reach.end, target);
			return true;
		} //end if
		//
		lastareanum = areanum;
		areanum = reach.areanum;
		VectorCopy(reach.end, end);
		//
	} //end while
	//
	return false;
} //end of the function BotPredictVisiblePosition
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
void MoverBottomCenter(aas_reachability_t *reach, vec3_t bottomcenter)
{
	int modelnum;
	vec3_t mins, maxs, origin, mids;
	vec3_t angles = {0, 0, 0};

	modelnum = reach->facenum & 0x0000FFFF;
	//get some bsp model info
	AAS_BSPModelMinsMaxsOrigin(modelnum, angles, mins, maxs, origin);
	//
	if (!AAS_OriginOfMoverWithModelNum(modelnum, origin))
	{
		botimport.Print(PRT_MESSAGE, "no entity with model %d\n", modelnum);
	} //end if
	//get a point just above the plat in the bottom position
	VectorAdd(mins, maxs, mids);
	VectorMA(origin, 0.5, mids, bottomcenter);
	bottomcenter[2] = reach->start[2];
} //end of the function MoverBottomCenter
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
static float BotGapDistance2(vec3_t origin, vec3_t hordir, int entnum, int steep)
{
	int dist;
	float startz;
	vec3_t start, end;
	aas_trace_t trace;
	int areanum;

	//do gap checking
	//startz = origin[2];
	//this enables walking down stairs more fluidly
	{
		VectorCopy(origin, start);
		VectorCopy(origin, end);
		end[2] -= 60;
		trace = AAS_TraceClientBBox(start, end, PRESENCE_CROUCH, entnum);
		if (trace.fraction >= 1) return 1;
		startz = trace.endpos[2] + 1;
	}
	//
	for (dist = 8; dist <= 100; dist += 8)
	{
		VectorMA(origin, dist, hordir, start);
		start[2] = startz + 24;
		VectorCopy(start, end);
		end[2] -= 48 + sv_maxbarrier->value;
		trace = AAS_TraceClientBBox(start, end, PRESENCE_CROUCH, entnum);
		//if solid is found the bot can't walk any further and fall into a gap
		if (!trace.startsolid)
		{
			//if it is a gap
			if (trace.endpos[2] < startz - sv_maxstep->value - 8)
			{
				VectorCopy(trace.endpos, end);
				end[2] -= 20;
				if (AAS_PointContents(end) & CONTENTS_WATER) break;
				//if a gap is found slow down
				//botimport.Print(PRT_MESSAGE, "gap at %i\n", dist);
				return dist;
			} //end if
			//ground too steep to stand on: Q2 slides the bot off it
			if (steep && !trace.ent)
			{
				VectorCopy(trace.endpos, end);
				end[2] += 1;
				areanum = AAS_PointAreaNum(end);
				if (areanum && !AAS_AreaGrounded(areanum) &&
					!AAS_OnGround(end, PRESENCE_CROUCH, entnum)) return dist;
			} //end if
			startz = trace.endpos[2];
		} //end if
	} //end for
	return 0;
} //end of the function BotGapDistance2
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
float BotGapDistance(vec3_t origin, vec3_t hordir, int entnum)
{
	return BotGapDistance2(origin, hordir, entnum, false);
} //end of the function BotGapDistance
//===========================================================================
// brakes when the velocity the bot will have after this frame's movement
// command runs into a gap or onto ground too steep to stand on before
// friction alone could stop it: the bot steers towards points at 10 Hz,
// and its momentum carries it on when a route turns at an edge or the AI
// stops steering
//
// Parameter:			-
// Returns:				true if the bot brakes
// Changes Globals:		-
//===========================================================================
int BotMomentumBrake(vec3_t origin, vec3_t velocity, int entnum, int client, vec3_t cmddir, float cmdspeed)
{
	vec3_t vel, dir, none = {0, 0, 0};
	float speed, coast, travel, dist;

	coast = AAS_GroundMoveFrame(velocity, cmddir, cmdspeed, 0.1f, vel);
	VectorCopy(vel, dir);
	speed = VectorNormalize(dir);
	if (speed < 50) return false;
	travel = (sqrt(velocity[0] * velocity[0] + velocity[1] * velocity[1]) + speed) * 0.5f * 0.1f;
	dist = BotGapDistance2(origin, dir, entnum, true);
	if (dist < 8 || dist > 40 + travel + coast) return false;
	//brake against the velocity, as hard as cancels it and no harder: a
	//bot thrown back the other way brakes again at a gap behind it
	AAS_GroundMoveFrame(velocity, none, 0, 0.1f, vel);
	VectorNegate(vel, dir);
	speed = VectorNormalize(dir);
	if (speed < 1) return false;
	EA_Move(client, dir, speed);
	return true;
} //end of the function BotMomentumBrake
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotCheckBarrierJump(bot_movestate_t *ms, vec3_t dir, float speed)
{
	vec3_t start, hordir, end;
	aas_trace_t trace;

	VectorCopy(ms->origin, end);
	end[2] += sv_maxbarrier->value;
	//trace right up
	trace = AAS_TraceClientBBox(ms->origin, end, PRESENCE_NORMAL, ms->entitynum);
	//this shouldn't happen... but we check anyway
	if (trace.startsolid) return false;
	//if very low ceiling it isn't possible to jump up to a barrier
	if (trace.endpos[2] - ms->origin[2] < sv_maxstep->value) return false;
	//
	hordir[0] = dir[0];
	hordir[1] = dir[1];
	hordir[2] = 0;
	VectorNormalize(hordir);
	VectorMA(ms->origin, ms->thinktime * speed * 0.5, hordir, end);
	VectorCopy(trace.endpos, start);
	end[2] = trace.endpos[2];
	//trace from previous trace end pos horizontally in the move direction
	trace = AAS_TraceClientBBox(start, end, PRESENCE_NORMAL, ms->entitynum);
	//again this shouldn't happen
	if (trace.startsolid) return false;
	//
	VectorCopy(trace.endpos, start);
	VectorCopy(trace.endpos, end);
	end[2] = ms->origin[2];
	//trace down from the previous trace end pos
	trace = AAS_TraceClientBBox(start, end, PRESENCE_NORMAL, ms->entitynum);
	//if solid
	if (trace.startsolid) return false;
	//if no obstacle at all
	if (trace.fraction >= 1.0) return false;
	//if less than the maximum step height
	if (trace.endpos[2] - ms->origin[2] < sv_maxstep->value) return false;
	//
	EA_Jump(ms->client);
	EA_Move(ms->client, hordir, speed);
	ms->moveflags |= MFL_BARRIERJUMP;
	//there is a barrier
	return true;
} //end of the function BotCheckBarrierJump
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotSwimInDirection(bot_movestate_t *ms, vec3_t dir, float speed, int type)
{
	vec3_t normdir;

	VectorCopy(dir, normdir);
	VectorNormalize(normdir);
	EA_Move(ms->client, normdir, speed);
	return true;
} //end of the function BotSwimInDirection
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotWalkInDirection(bot_movestate_t *ms, vec3_t dir, float speed, int type)
{
	vec3_t hordir, cmdmove, velocity, tmpdir, origin;
	int presencetype, maxframes, cmdframes, stopevent;
	aas_clientmove_t move;
	float dist;

	if (AAS_OnGround(ms->origin, ms->presencetype, ms->entitynum)) ms->moveflags |= MFL_ONGROUND;
	//if the bot is on the ground
	if (ms->moveflags & MFL_ONGROUND)
	{
		//if there is a barrier the bot can jump on
		if (BotCheckBarrierJump(ms, dir, speed)) return true;
		//remove barrier jump flag
		ms->moveflags &= ~MFL_BARRIERJUMP;
		//get the presence type for the movement
		if ((type & MOVE_CROUCH) && !(type & MOVE_JUMP)) presencetype = PRESENCE_CROUCH;
		else presencetype = PRESENCE_NORMAL;
		//horizontal direction
		hordir[0] = dir[0];
		hordir[1] = dir[1];
		hordir[2] = 0;
		VectorNormalize(hordir);
		//if the bot is not supposed to jump
		if (!(type & MOVE_JUMP))
		{
			//if there is a gap, try to jump over it
			if (BotGapDistance(ms->origin, hordir, ms->entitynum) > 0) type |= MOVE_JUMP;
		} //end if
		//get command movement
		VectorScale(hordir, speed, cmdmove);
		VectorCopy(ms->velocity, velocity);
		//
		if (type & MOVE_JUMP)
		{
			//botimport.Print(PRT_MESSAGE, "trying jump\n");
			cmdmove[2] = 400;
			maxframes = PREDICTIONTIME_JUMP / 0.1;
			cmdframes = 1;
			stopevent = SE_HITGROUND|SE_HITGROUNDDAMAGE|
						SE_ENTERWATER|SE_ENTERSLIME|SE_ENTERLAVA;
		} //end if
		else
		{
			maxframes = 2;
			cmdframes = 2;
			stopevent = SE_HITGROUNDDAMAGE|
						SE_ENTERWATER|SE_ENTERSLIME|SE_ENTERLAVA;
		} //end else
		//AAS_ClearShownDebugLines();
		//
		VectorCopy(ms->origin, origin);
		origin[2] += 0.5;
		AAS_PredictClientMovement(&move, ms->entitynum, origin, presencetype, true,
									velocity, cmdmove, cmdframes, maxframes, 0.1f,
									stopevent, 0, false);//true);
		//if prediction time wasn't enough to fully predict the movement
		if (move.frames >= maxframes && (type & MOVE_JUMP))
		{
			//botimport.Print(PRT_MESSAGE, "client %d: max prediction frames\n", ms->client);
			return false;
		} //end if
		//don't enter slime or lava and don't fall from too high
		if (move.stopevent & (SE_ENTERSLIME|SE_ENTERLAVA|SE_HITGROUNDDAMAGE))
		{
			//botimport.Print(PRT_MESSAGE, "client %d: would be hurt ", ms->client);
			//if (move.stopevent & SE_ENTERSLIME) botimport.Print(PRT_MESSAGE, "slime\n");
			//if (move.stopevent & SE_ENTERLAVA) botimport.Print(PRT_MESSAGE, "lava\n");
			//if (move.stopevent & SE_HITGROUNDDAMAGE) botimport.Print(PRT_MESSAGE, "hitground\n");
			return false;
		} //end if
		//if ground was hit
		if (move.stopevent & SE_HITGROUND)
		{
			//check for nearby gap
			VectorNormalize2(move.velocity, tmpdir);
			dist = BotGapDistance(move.endpos, tmpdir, ms->entitynum);
			if (dist > 0) return false;
			//
			dist = BotGapDistance(move.endpos, hordir, ms->entitynum);
			if (dist > 0) return false;
		} //end if
		//get horizontal movement
		tmpdir[0] = move.endpos[0] - ms->origin[0];
		tmpdir[1] = move.endpos[1] - ms->origin[1];
		tmpdir[2] = 0;
		//
		//AAS_DrawCross(move.endpos, 4, LINECOLOR_BLUE);
		//the bot is blocked by something
		if (VectorLength(tmpdir) < speed * ms->thinktime * 0.5) return false;
		//perform the movement
		if (type & MOVE_JUMP) EA_Jump(ms->client);
		if (type & MOVE_CROUCH) EA_Crouch(ms->client);
		EA_Move(ms->client, hordir, speed);
		//movement was succesfull
		return true;
	} //end if
	else
	{
		if (ms->moveflags & MFL_BARRIERJUMP)
		{
			//if near the top or going down
			if (ms->velocity[2] < 50)
			{
				EA_Move(ms->client, dir, speed);
			} //end if
		} //end if
		//FIXME: do air control to avoid hazards
		return true;
	} //end else
} //end of the function BotWalkInDirection
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotMoveInDirection(int movestate, vec3_t dir, float speed, int type)
{
	bot_movestate_t *ms;

	ms = BotMoveStateFromHandle(movestate);
	if (!ms) return false;
	//if swimming
	if (AAS_Swimming(ms->origin))
	{
		return BotSwimInDirection(ms, dir, speed, type);
	} //end if
	else
	{
		return BotWalkInDirection(ms, dir, speed, type);
	} //end else
} //end of the function BotMoveInDirection
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int Intersection(vec2_t p1, vec2_t p2, vec2_t p3, vec2_t p4, vec2_t out)
{
   float x1, dx1, dy1, x2, dx2, dy2, d;

   dx1 = p2[0] - p1[0];
   dy1 = p2[1] - p1[1];
   dx2 = p4[0] - p3[0];
   dy2 = p4[1] - p3[1];

   d = dy1 * dx2 - dx1 * dy2;
   if (d != 0)
   {
      x1 = p1[1] * dx1 - p1[0] * dy1;
      x2 = p3[1] * dx2 - p3[0] * dy2;
      out[0] = (int) ((dx1 * x2 - dx2 * x1) / d);
      out[1] = (int) ((dy1 * x2 - dy2 * x1) / d);
		return true;
   } //end if
   else
   {
      return false;
   } //end else
} //end of the function Intersection
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
void BotCheckBlocked(bot_movestate_t *ms, vec3_t dir, int checkbottom, bot_moveresult_t *result)
{
	vec3_t mins, maxs, end, up = {0, 0, 1};
	bsp_trace_t trace;

	//test for entities obstructing the bot's path
	AAS_PresenceTypeBoundingBox(ms->presencetype, mins, maxs);
	//
	if (fabs(DotProduct(dir, up)) < 0.7)
	{
		mins[2] += sv_maxstep->value; //if the bot can step on
		maxs[2] -= 10; //a little lower to avoid low ceiling
	} //end if
	VectorMA(ms->origin, 3, dir, end);
	trace = AAS_Trace(ms->origin, mins, maxs, end, ms->entitynum, CONTENTS_SOLID|CONTENTS_PLAYERCLIP|CONTENTS_BODY);
	//if not started in solid and not hitting the world entity
	if (!trace.startsolid && (trace.ent != ENTITYNUM_WORLD && trace.ent != ENTITYNUM_NONE) )
	{
		result->blocked = true;
		result->blockentity = trace.ent;
		/* IG (ig_shafthook, with ig_botnav): a plat's edge a step too high, on the ground: up onto it. At
		 * the foot of q2ctf1's red shaft a bot stood in the 17-unit pit beside the lowered plat, called
		 * blocked by it, and waited till the stuck kill (8 a three-match bench, 2026-11-30) */
		if (LibVarValue("ig_shafthook", "0") && (ms->moveflags & MFL_ONGROUND))
		{
			int mn = AAS_EntityModelindex(trace.ent);
			if (mn > 0 && mn < MAX_MODELS && (modeltypes[mn] == MODELTYPE_FUNC_PLAT || modeltypes[mn] == MODELTYPE_FUNC_PLAT2))
				EA_Jump(ms->client);
		} //end if
#ifdef DEBUG
		//botimport.Print(PRT_MESSAGE, "%d: BotCheckBlocked: I'm blocked\n", ms->client);
#endif //DEBUG
	} //end if
	//if not in an area with reachability
	else if (checkbottom && !AAS_AreaReachability(ms->areanum))
	{
		//check if the bot is standing on something
		AAS_PresenceTypeBoundingBox(ms->presencetype, mins, maxs);
		VectorMA(ms->origin, -3, up, end);
		trace = AAS_Trace(ms->origin, mins, maxs, end, ms->entitynum, CONTENTS_SOLID|CONTENTS_PLAYERCLIP);
		if (!trace.startsolid && (trace.ent != ENTITYNUM_WORLD && trace.ent != ENTITYNUM_NONE) )
		{
			result->blocked = true;
			result->blockentity = trace.ent;
			result->flags |= MOVERESULT_ONTOPOFOBSTACLE;
#ifdef DEBUG
			//botimport.Print(PRT_MESSAGE, "%d: BotCheckBlocked: I'm blocked\n", ms->client);
#endif //DEBUG
		} //end if
	} //end else
} //end of the function BotCheckBlocked
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
void BotClearMoveResult(bot_moveresult_t *moveresult)
{
	Com_Memset(moveresult, 0, sizeof(bot_moveresult_t));
} //end of the function BotClearMoveResult
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotTravel_Walk(bot_movestate_t *ms, aas_reachability_t *reach)
{
	float dist, speed;
	vec3_t hordir;
	bot_moveresult_t_cleared( result );

	//first walk straight to the reachability start
	hordir[0] = reach->start[0] - ms->origin[0];
	hordir[1] = reach->start[1] - ms->origin[1];
	hordir[2] = 0;
	dist = VectorNormalize(hordir);
	//
	BotCheckBlocked(ms, hordir, true, &result);
	//
	if (dist < 10)
	{
		//walk straight to the reachability end
		hordir[0] = reach->end[0] - ms->origin[0];
		hordir[1] = reach->end[1] - ms->origin[1];
		hordir[2] = 0;
		dist = VectorNormalize(hordir);
	} //end if
	//if going towards a crouch area
	if (!(AAS_AreaPresenceType(reach->areanum) & PRESENCE_NORMAL))
	{
		//if pretty close to the reachable area
		if (dist < 20) EA_Crouch(ms->client);
	} //end if
	//
	dist = BotGapDistance(ms->origin, hordir, ms->entitynum);
	//Gladiator's slow-down near a gap (2 * dist, Q3 40 + 2 * dist): the 40
	//ups a Q3 bot keeps carry it off an 8-unit ledge when it turns (q2dm6)
	if (ms->moveflags & MFL_WALK)
	{
		if (dist > 0) speed = 200 - (200 - 1 * dist);
		else speed = 200;
		EA_Walk(ms->client);
	} //end if
	else
	{
		if (dist > 0) speed = 400 - (400 - 2 * dist);
		else speed = 400;
	} //end else
	//elemantary action move in direction
	if (!BotMomentumBrake(ms->origin, ms->velocity, ms->entitynum, ms->client, hordir, speed))
		EA_Move(ms->client, hordir, speed);
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotTravel_Walk
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotFinishTravel_Walk(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t hordir;
	float dist, speed;
	bot_moveresult_t_cleared( result );
	//if not on the ground and changed areas... don't walk back!!
	//(doesn't seem to help)
	/*
	ms->areanum = BotFuzzyPointReachabilityArea(ms->origin);
	if (ms->areanum == reach->areanum)
	{
#ifdef DEBUG
		botimport.Print(PRT_MESSAGE, "BotFinishTravel_Walk: already in reach area\n");
#endif //DEBUG
		return result;
	} //end if*/
	//go straight to the reachability end
	hordir[0] = reach->end[0] - ms->origin[0];
	hordir[1] = reach->end[1] - ms->origin[1];
	hordir[2] = 0;
	dist = VectorNormalize(hordir);
	//
	if (dist > 100) dist = 100;
	speed = 400 - (400 - 3 * dist);
	//
	EA_Move(ms->client, hordir, speed);
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotFinishTravel_Walk
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotTravel_Crouch(bot_movestate_t *ms, aas_reachability_t *reach)
{
	float speed;
	vec3_t hordir;
	bot_moveresult_t_cleared( result );

	//
	speed = 400;
	//walk straight to reachability end
	hordir[0] = reach->end[0] - ms->origin[0];
	hordir[1] = reach->end[1] - ms->origin[1];
	hordir[2] = 0;
	VectorNormalize(hordir);
	//
	BotCheckBlocked(ms, hordir, true, &result);
	//elemantary actions
	EA_Crouch(ms->client);
	EA_Move(ms->client, hordir, speed);
	//
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotTravel_Crouch
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotTravel_BarrierJump(bot_movestate_t *ms, aas_reachability_t *reach)
{
	float dist, speed;
	vec3_t hordir;
	bot_moveresult_t_cleared( result );

	//walk straight to reachability start
	hordir[0] = reach->start[0] - ms->origin[0];
	hordir[1] = reach->start[1] - ms->origin[1];
	hordir[2] = 0;
	dist = VectorNormalize(hordir);
	//
	BotCheckBlocked(ms, hordir, true, &result);
	//if pretty close to the barrier
	if (dist < 9)
	{
		EA_Jump(ms->client);
	} //end if
	else
	{
		if (dist > 60) dist = 60;
		speed = 360 - (360 - 6 * dist);
		EA_Move(ms->client, hordir, speed);
	} //end else
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotTravel_BarrierJump
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotFinishTravel_BarrierJump(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t hordir;
	bot_moveresult_t_cleared( result );

	//if near the top or going down
	if (ms->velocity[2] < 250)
	{
		hordir[0] = reach->end[0] - ms->origin[0];
		hordir[1] = reach->end[1] - ms->origin[1];
		hordir[2] = 0;
		VectorNormalize(hordir);
		//
		BotCheckBlocked(ms, hordir, true, &result);
		//
		EA_Move(ms->client, hordir, 400);
		VectorCopy(hordir, result.movedir);
	} //end if
	//
	return result;
} //end of the function BotFinishTravel_BarrierJump
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotTravel_Swim(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t dir;
	bot_moveresult_t_cleared( result );

	//swim straight to reachability end
	VectorSubtract(reach->start, ms->origin, dir);
	VectorNormalize(dir);
	//
	BotCheckBlocked(ms, dir, true, &result);
	//elemantary actions
	EA_Move(ms->client, dir, 400);
	//
	VectorCopy(dir, result.movedir);
	Vector2Angles(dir, result.ideal_viewangles);
	result.flags |= MOVERESULT_SWIMVIEW;
	//
	return result;
} //end of the function BotTravel_Swim
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotTravel_WaterJump(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t dir, hordir;
	float dist;
	bot_moveresult_t_cleared( result );

	//swim straight to reachability end
	VectorSubtract(reach->end, ms->origin, dir);
	VectorCopy(dir, hordir);
	hordir[2] = 0;
	dir[2] += 15 + crandom() * 40;
	//botimport.Print(PRT_MESSAGE, "BotTravel_WaterJump: dir[2] = %f\n", dir[2]);
	VectorNormalize(dir);
	dist = VectorNormalize(hordir);
	//elemantary actions
	//EA_Move(ms->client, dir, 400);
	EA_MoveForward(ms->client);
	//move up if close to the actual out of water jump spot
	if (dist < 40) EA_MoveUp(ms->client);
	//set the ideal view angles
	Vector2Angles(dir, result.ideal_viewangles);
	result.flags |= MOVERESULT_MOVEMENTVIEW;
	//
	VectorCopy(dir, result.movedir);
	//
	return result;
} //end of the function BotTravel_WaterJump
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotFinishTravel_WaterJump(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t dir, pnt;
	bot_moveresult_t_cleared( result );

	//botimport.Print(PRT_MESSAGE, "BotFinishTravel_WaterJump\n");
	//if waterjumping there's nothing to do
	if (ms->moveflags & MFL_WATERJUMP) return result;
	//if not touching any water anymore don't do anything
	//otherwise the bot sometimes keeps jumping?
	VectorCopy(ms->origin, pnt);
	pnt[2] -= 32;	//extra for q2dm4 near red armor/mega health
	if (!(AAS_PointContents(pnt) & (CONTENTS_LAVA|CONTENTS_SLIME|CONTENTS_WATER))) return result;
	//swim straight to reachability end
	VectorSubtract(reach->end, ms->origin, dir);
	dir[0] += crandom() * 10;
	dir[1] += crandom() * 10;
	dir[2] += 70 + crandom() * 10;
	VectorNormalize(dir);
	//elemantary actions
	EA_Move(ms->client, dir, 400);
	//set the ideal view angles
	Vector2Angles(dir, result.ideal_viewangles);
	result.flags |= MOVERESULT_MOVEMENTVIEW;
	//
	VectorCopy(dir, result.movedir);
	//
	return result;
} //end of the function BotFinishTravel_WaterJump
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotTravel_WalkOffLedge(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t hordir, dir;
	float dist, speed, reachhordist;
	bot_moveresult_t_cleared( result );

	//check if the bot is blocked by anything
	VectorSubtract(reach->start, ms->origin, dir);
	VectorNormalize(dir);
	BotCheckBlocked(ms, dir, true, &result);
	//if the reachability start and end are practically above each other
	VectorSubtract(reach->end, reach->start, dir);
	dir[2] = 0;
	reachhordist = VectorLength(dir);
	//walk straight to the reachability start
	hordir[0] = reach->start[0] - ms->origin[0];
	hordir[1] = reach->start[1] - ms->origin[1];
	hordir[2] = 0;
	dist = VectorNormalize(hordir);
	//if pretty close to the start focus on the reachability end
	if (dist < 48)
	{
		hordir[0] = reach->end[0] - ms->origin[0];
		hordir[1] = reach->end[1] - ms->origin[1];
		hordir[2] = 0;
		VectorNormalize(hordir);
		//
		if (reachhordist < 20)
		{
			speed = 100;
		} //end if
		else if (!AAS_HorizontalVelocityForJump(0, reach->start, reach->end, &speed))
		{
			speed = 400;
		} //end if
	} //end if
	else
	{
		if (reachhordist < 20)
		{
			if (dist > 64) dist = 64;
			speed = 400 - (256 - 4 * dist);
		} //end if
		else
		{
			speed = 400;
		} //end else
	} //end else
	//
	BotCheckBlocked(ms, hordir, true, &result);
	//elemantary action
	EA_Move(ms->client, hordir, speed);
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotTravel_WalkOffLedge
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotAirControl(vec3_t origin, vec3_t velocity, vec3_t goal, vec3_t dir, float *speed)
{
	vec3_t org, vel;
	float dist;
	int i;

	VectorCopy(origin, org);
	VectorScale(velocity, 0.1, vel);
	for (i = 0; i < 50; i++)
	{
		vel[2] -= sv_gravity->value * 0.01;
		//if going down and next position would be below the goal
		if (vel[2] < 0 && org[2] + vel[2] < goal[2])
		{
			VectorScale(vel, (goal[2] - org[2]) / vel[2], vel);
			VectorAdd(org, vel, org);
			VectorSubtract(goal, org, dir);
			dist = VectorNormalize(dir);
			if (dist > 32) dist = 32;
			*speed = 400 - (400 - 13 * dist);
			return true;
		} //end if
		else
		{
			VectorAdd(org, vel, org);
		} //end else
	} //end for
	VectorSet(dir, 0, 0, 0);
	*speed = 400;
	return false;
} //end of the function BotAirControl
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotFinishTravel_WalkOffLedge(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t dir, hordir, end, v;
	float dist, speed;
	bot_moveresult_t_cleared( result );

	//
	VectorSubtract(reach->end, ms->origin, dir);
	BotCheckBlocked(ms, dir, true, &result);
	//
	VectorSubtract(reach->end, ms->origin, v);
	v[2] = 0;
	dist = VectorNormalize(v);
	if (dist > 16) VectorMA(reach->end, 16, v, end);
	else VectorCopy(reach->end, end);
	//
	if (!BotAirControl(ms->origin, ms->velocity, end, hordir, &speed))
	{
		//go straight to the reachability end
		VectorCopy(dir, hordir);
		hordir[2] = 0;
		//
		VectorNormalize(hordir);
		speed = 400;
	} //end if
	//
	EA_Move(ms->client, hordir, speed);
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotFinishTravel_WalkOffLedge
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
/*
bot_moveresult_t BotTravel_Jump(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t hordir;
	float dist, gapdist, speed, horspeed, sv_jumpvel;
	bot_moveresult_t_cleared( result );

	//
	sv_jumpvel = botlibglobals.sv_jumpvel->value;
	//walk straight to the reachability start
	hordir[0] = reach->start[0] - ms->origin[0];
	hordir[1] = reach->start[1] - ms->origin[1];
	hordir[2] = 0;
	dist = VectorNormalize(hordir);
	//
	speed = 350;
	//
	gapdist = BotGapDistance(ms, hordir, ms->entitynum);
	//if pretty close to the start focus on the reachability end
	if (dist < 50 || (gapdist && gapdist < 50))
	{
		//NOTE: using max speed (400) works best
		//if (AAS_HorizontalVelocityForJump(sv_jumpvel, ms->origin, reach->end, &horspeed))
		//{
		//	speed = horspeed * 400 / botlibglobals.sv_maxwalkvelocity->value;
		//} //end if
		hordir[0] = reach->end[0] - ms->origin[0];
		hordir[1] = reach->end[1] - ms->origin[1];
		VectorNormalize(hordir);
		//elemantary action jump
		EA_Jump(ms->client);
		//
		ms->jumpreach = ms->lastreachnum;
		speed = 600;
	} //end if
	else
	{
		if (AAS_HorizontalVelocityForJump(sv_jumpvel, reach->start, reach->end, &horspeed))
		{
			speed = horspeed * 400 / botlibglobals.sv_maxwalkvelocity->value;
		} //end if
	} //end else
	//elemantary action
	EA_Move(ms->client, hordir, speed);
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotTravel_Jump*/
/*
bot_moveresult_t BotTravel_Jump(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t hordir, dir1, dir2, mins, maxs, start, end;
	int gapdist;
	float dist1, dist2, speed;
	bot_moveresult_t_cleared( result );
	bsp_trace_t trace;

	//
	hordir[0] = reach->start[0] - reach->end[0];
	hordir[1] = reach->start[1] - reach->end[1];
	hordir[2] = 0;
	VectorNormalize(hordir);
	//
	VectorCopy(reach->start, start);
	start[2] += 1;
	//minus back the bouding box size plus 16
	VectorMA(reach->start, 80, hordir, end);
	//
	AAS_PresenceTypeBoundingBox(PRESENCE_NORMAL, mins, maxs);
	//check for solids
	trace = AAS_Trace(start, mins, maxs, end, ms->entitynum, MASK_PLAYERSOLID);
	if (trace.startsolid) VectorCopy(start, trace.endpos);
	//check for a gap
	for (gapdist = 0; gapdist < 80; gapdist += 10)
	{
		VectorMA(start, gapdist+10, hordir, end);
		end[2] += 1;
		if (AAS_PointAreaNum(end) != ms->reachareanum) break;
	} //end for
	if (gapdist < 80) VectorMA(reach->start, gapdist, hordir, trace.endpos);
//	dist1 = BotGapDistance(start, hordir, ms->entitynum);
//	if (dist1 && dist1 <= trace.fraction * 80) VectorMA(reach->start, dist1-20, hordir, trace.endpos);
	//
	VectorSubtract(ms->origin, reach->start, dir1);
	dir1[2] = 0;
	dist1 = VectorNormalize(dir1);
	VectorSubtract(ms->origin, trace.endpos, dir2);
	dir2[2] = 0;
	dist2 = VectorNormalize(dir2);
	//if just before the reachability start
	if (DotProduct(dir1, dir2) < -0.8 || dist2 < 5)
	{
		//botimport.Print(PRT_MESSAGE, "between jump start and run to point\n");
		hordir[0] = reach->end[0] - ms->origin[0];
		hordir[1] = reach->end[1] - ms->origin[1];
		hordir[2] = 0;
		VectorNormalize(hordir);
		//elemantary action jump
		if (dist1 < 24) EA_Jump(ms->client);
		else if (dist1 < 32) EA_DelayedJump(ms->client);
		EA_Move(ms->client, hordir, 600);
		//
		ms->jumpreach = ms->lastreachnum;
	} //end if
	else
	{
		//botimport.Print(PRT_MESSAGE, "going towards run to point\n");
		hordir[0] = trace.endpos[0] - ms->origin[0];
		hordir[1] = trace.endpos[1] - ms->origin[1];
		hordir[2] = 0;
		VectorNormalize(hordir);
		//
		if (dist2 > 80) dist2 = 80;
		speed = 400 - (400 - 5 * dist2);
		EA_Move(ms->client, hordir, speed);
	} //end else
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotTravel_Jump*/
//*
bot_moveresult_t BotTravel_Jump(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t hordir, dir1, dir2, start, end, runstart;
//	vec3_t runstart, dir1, dir2, hordir;
	int gapdist;
	float dist1, dist2, speed;
	bot_moveresult_t_cleared( result );

	//
	AAS_JumpReachRunStart(reach, runstart);
	//*
	hordir[0] = runstart[0] - reach->start[0];
	hordir[1] = runstart[1] - reach->start[1];
	hordir[2] = 0;
	VectorNormalize(hordir);
	//
	VectorCopy(reach->start, start);
	start[2] += 1;
	VectorMA(reach->start, 80, hordir, runstart);
	//check for a gap
	for (gapdist = 0; gapdist < 80; gapdist += 10)
	{
		VectorMA(start, gapdist+10, hordir, end);
		end[2] += 1;
		if (AAS_PointAreaNum(end) != ms->reachareanum) break;
	} //end for
	if (gapdist < 80) VectorMA(reach->start, gapdist, hordir, runstart);
	//
	VectorSubtract(ms->origin, reach->start, dir1);
	dir1[2] = 0;
	dist1 = VectorNormalize(dir1);
	VectorSubtract(ms->origin, runstart, dir2);
	dir2[2] = 0;
	dist2 = VectorNormalize(dir2);
	//if just before the reachability start
	if (DotProduct(dir1, dir2) < -0.8 || dist2 < 5)
	{
//		botimport.Print(PRT_MESSAGE, "between jump start and run start point\n");
		hordir[0] = reach->end[0] - ms->origin[0];
		hordir[1] = reach->end[1] - ms->origin[1];
		hordir[2] = 0;
		VectorNormalize(hordir);
		//elemantary action jump
		if (dist1 < 24) EA_Jump(ms->client);
		else if (dist1 < 32) EA_DelayedJump(ms->client);
		EA_Move(ms->client, hordir, 600);
		//
		ms->jumpreach = ms->lastreachnum;
	} //end if
	else
	{
//		botimport.Print(PRT_MESSAGE, "going towards run start point\n");
		hordir[0] = runstart[0] - ms->origin[0];
		hordir[1] = runstart[1] - ms->origin[1];
		hordir[2] = 0;
		VectorNormalize(hordir);
		//
		if (dist2 > 80) dist2 = 80;
		speed = 400 - (400 - 5 * dist2);
		EA_Move(ms->client, hordir, speed);
	} //end else
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotTravel_Jump*/
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotFinishTravel_Jump(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t hordir, hordir2;
	float speed, dist;
	bot_moveresult_t_cleared( result );

	//if not jumped yet
	if (!ms->jumpreach) return result;
	//go straight to the reachability end
	hordir[0] = reach->end[0] - ms->origin[0];
	hordir[1] = reach->end[1] - ms->origin[1];
	hordir[2] = 0;
	dist = VectorNormalize(hordir);
	//
	hordir2[0] = reach->end[0] - reach->start[0];
	hordir2[1] = reach->end[1] - reach->start[1];
	hordir2[2] = 0;
	VectorNormalize(hordir2);
	//
	if (DotProduct(hordir, hordir2) < -0.5 && dist < 24) return result;
	//always use max speed when traveling through the air
	speed = 800;
	//
	EA_Move(ms->client, hordir, speed);
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotFinishTravel_Jump
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotTravel_Ladder(bot_movestate_t *ms, aas_reachability_t *reach)
{
	//float dist, speed;
	vec3_t dir, viewdir;//, hordir;
	vec3_t origin = {0, 0, 0};
//	vec3_t up = {0, 0, 1};
	bot_moveresult_t_cleared( result );

	//
//	if ((ms->moveflags & MFL_AGAINSTLADDER))
		//NOTE: not a good idea for ladders starting in water
		// || !(ms->moveflags & MFL_ONGROUND))
	{
		//botimport.Print(PRT_MESSAGE, "against ladder or not on ground\n");
		VectorSubtract(reach->end, ms->origin, dir);
		VectorNormalize(dir);
		//set the ideal view angles, facing the ladder up or down
		viewdir[0] = dir[0];
		viewdir[1] = dir[1];
		viewdir[2] = 3 * dir[2];
		Vector2Angles(viewdir, result.ideal_viewangles);
		//elemantary action
		EA_Move(ms->client, origin, 0);
		if (LibVarValue("ig_ladder", "0") &&	// IG: Q2 ladders -- face the ladder; down: step back off the top first
			IG_LadderView(ms->origin, ms->viewangles, reach->start, reach->end, result.ideal_viewangles))
			EA_MoveBack(ms->client);
		else
			EA_MoveForward(ms->client);
		//set movement view flag so the AI can see the view is focussed
		result.flags |= MOVERESULT_MOVEMENTVIEW;
	} //end if
/*	else
	{
		//botimport.Print(PRT_MESSAGE, "moving towards ladder\n");
		VectorSubtract(reach->end, ms->origin, dir);
		//make sure the horizontal movement is large enough
		VectorCopy(dir, hordir);
		hordir[2] = 0;
		dist = VectorNormalize(hordir);
		//
		dir[0] = hordir[0];
		dir[1] = hordir[1];
		if (dir[2] > 0) dir[2] = 1;
		else dir[2] = -1;
		if (dist > 50) dist = 50;
		speed = 400 - (200 - 4 * dist);
		EA_Move(ms->client, dir, speed);
	} //end else*/
	//save the movement direction
	VectorCopy(dir, result.movedir);
	//
	return result;
} //end of the function BotTravel_Ladder
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotTravel_Teleport(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t hordir;
	float dist;
	bot_moveresult_t_cleared( result );

	//if the bot is being teleported
	if (ms->moveflags & MFL_TELEPORTED) return result;

	//walk straight to center of the teleporter
	VectorSubtract(reach->start, ms->origin, hordir);
	if (!(ms->moveflags & MFL_SWIMMING)) hordir[2] = 0;
	dist = VectorNormalize(hordir);
	//
	BotCheckBlocked(ms, hordir, true, &result);

	if (dist < 30) EA_Move(ms->client, hordir, 200);
	else EA_Move(ms->client, hordir, 400);

	if (ms->moveflags & MFL_SWIMMING) result.flags |= MOVERESULT_SWIMVIEW;

	VectorCopy(hordir, result.movedir);
	return result;
} //end of the function BotTravel_Teleport
//===========================================================================
// Q2: where to wait for a plat that is not down: the reachability start, but
// clear of the plat's floor plan.  A reachability from the middle of the plat
// starts under it, and the plat coming down on the bot reverses (q2dm plats,
// Rogue's lifts in a pool).
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
void BotPlatWaitPoint(aas_reachability_t *reach, vec3_t waitpoint)
{
	int modelnum, i, side;
	float d, bestd;
	vec3_t mins, maxs, origin, angles = {0, 0, 0};

	VectorCopy(reach->start, waitpoint);
	modelnum = reach->facenum & 0x0000FFFF;
	if (!AAS_OriginOfMoverWithModelNum(modelnum, origin)) return;
	AAS_BSPModelMinsMaxsOrigin(modelnum, angles, mins, maxs, NULL);
	//the floor plan grown by the bounding box
	for (i = 0; i < 2; i++)
	{
		mins[i] += origin[i] - 16;
		maxs[i] += origin[i] + 16;
		if (waitpoint[i] <= mins[i] || waitpoint[i] >= maxs[i]) return;
	} //end for
	//out over the nearest edge
	bestd = 999999;
	side = 0;
	for (i = 0; i < 4; i++)
	{
		d = (i & 1) ? maxs[i >> 1] - waitpoint[i >> 1] : waitpoint[i >> 1] - mins[i >> 1];
		if (d < bestd)
		{
			bestd = d;
			side = i;
		} //end if
	} //end for
	waitpoint[side >> 1] = (side & 1) ? maxs[side >> 1] + 8 : mins[side >> 1] - 8;
} //end of the function BotPlatWaitPoint
//===========================================================================
// Q2: Rogue's func_plat2 stays where it stopped until it is called.  Its
// trigger fills the plat's column inset by 15 units, so a bot at the edge of
// the plat's floor plan touches it; once the plat moves the bot gets clear of
// it.  A func_plat2 with a targetname is worked by a button or a trigger (and
// disabled until one uses it): it is reported as the blocking entity, and
// BotAIBlocked goes and activates what works it.
//
// Parameter:			-
// Returns:				true if the movement to call the plat is done
// Changes Globals:		-
//===========================================================================
int BotCallPlat2(bot_movestate_t *ms, aas_reachability_t *reach, bot_moveresult_t *result)
{
	int modelnum, entnum, i;
	float dist;
	vec3_t mins, maxs, origin, callpoint, dir, angles = {0, 0, 0};

	modelnum = reach->facenum & 0x0000FFFF;
	if (modeltypes[modelnum] != MODELTYPE_FUNC_PLAT2) return false;
	if (!AAS_OriginOfMoverWithModelNum(modelnum, origin)) return false;
	if (modeltargeted[modelnum])
	{
		//once the bot waits at the reachability start
		dir[0] = reach->start[0] - ms->origin[0];
		dir[1] = reach->start[1] - ms->origin[1];
		dir[2] = 0;
		if (VectorLength(dir) > 48) return false;
		entnum = AAS_MoverWithModelNum(modelnum);
		if (entnum)
		{
			result->blocked = true;
			result->blockentity = entnum;
		} //end if
		return false;
	} //end if
	AAS_BSPModelMinsMaxsOrigin(modelnum, angles, mins, maxs, NULL);
	VectorAdd(origin, mins, mins);
	VectorAdd(origin, maxs, maxs);
	//while the plat moves stay clear of its floor plan
	if (origin[2] < modeltopz[modelnum] - 1)
	{
		for (i = 0; i < 2; i++)
		{
			if (ms->origin[i] < mins[i] - 16 || ms->origin[i] > maxs[i] + 16) return false;
		} //end for
		dir[0] = ms->origin[0] - (mins[0] + maxs[0]) * 0.5;
		dir[1] = ms->origin[1] - (mins[1] + maxs[1]) * 0.5;
		dir[2] = 0;
		VectorNormalize(dir);
		EA_Move(ms->client, dir, 400);
		VectorCopy(dir, result->movedir);
		return true;
	} //end if
	//at the top: step to the edge of the floor plan nearest the reachability start
	for (i = 0; i < 2; i++)
	{
		callpoint[i] = reach->start[i];
		if (callpoint[i] < mins[i] + 8) callpoint[i] = mins[i] + 8;
		if (callpoint[i] > maxs[i] - 8) callpoint[i] = maxs[i] - 8;
	} //end for
	dir[0] = callpoint[0] - ms->origin[0];
	dir[1] = callpoint[1] - ms->origin[1];
	dir[2] = 0;
	dist = VectorNormalize(dir);
	if (dist > 80) dist = 80;
	EA_Move(ms->client, dir, 5 * dist);
	VectorCopy(dir, result->movedir);
	return true;
} //end of the function BotCallPlat2
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotTravel_Elevator(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t dir, dir1, dir2, hordir, bottomcenter, end;
	float dist, dist1, dist2, speed;
	bot_moveresult_t_cleared( result );

	//if standing on the plat
	if (BotOnMover(ms->origin, ms->entitynum, reach))
	{
#ifdef DEBUG_ELEVATOR
		botimport.Print(PRT_MESSAGE, "bot on elevator\n");
#endif //DEBUG_ELEVATOR
		//if vertically not too far from the end point
		if (fabsf(ms->origin[2] - reach->end[2]) < sv_maxbarrier->value)
		{
#ifdef DEBUG_ELEVATOR
			botimport.Print(PRT_MESSAGE, "bot moving to end\n");
#endif //DEBUG_ELEVATOR
			//move to the end point
			VectorSubtract(reach->end, ms->origin, hordir);
			hordir[2] = 0;
			VectorNormalize(hordir);
			if (!BotCheckBarrierJump(ms, hordir, 100))
			{
				EA_Move(ms->client, hordir, 400);
			} //end if
			VectorCopy(hordir, result.movedir);
		} //end else
		//if not really close to the center of the elevator
		else
		{
			MoverBottomCenter(reach, bottomcenter);
			VectorSubtract(bottomcenter, ms->origin, hordir);
			hordir[2] = 0;
			dist = VectorNormalize(hordir);
			//
			if (dist > 10)
			{
#ifdef DEBUG_ELEVATOR
				botimport.Print(PRT_MESSAGE, "bot moving to center\n");
#endif //DEBUG_ELEVATOR
				//move to the center of the plat
				if (dist > 100) dist = 100;
				speed = 400 - (400 - 4 * dist);
				//
				EA_Move(ms->client, hordir, speed);
				VectorCopy(hordir, result.movedir);
			} //end if
		} //end else
	} //end if
	else
	{
#ifdef DEBUG_ELEVATOR
		botimport.Print(PRT_MESSAGE, "bot not on elevator\n");
#endif //DEBUG_ELEVATOR
		//if very near the reachability end
		VectorSubtract(reach->end, ms->origin, dir);
		dist = VectorLength(dir);
		if (dist < 64)
		{
			if (dist > 60) dist = 60;
			speed = 360 - (360 - 6 * dist);
			//
			if ((ms->moveflags & MFL_SWIMMING) || !BotCheckBarrierJump(ms, dir, 50))
			{
				if (speed > 5) EA_Move(ms->client, dir, speed);
			} //end if
			VectorCopy(dir, result.movedir);
			//
			if (ms->moveflags & MFL_SWIMMING) result.flags |= MOVERESULT_SWIMVIEW;
			//stop using this reachability
			ms->reachability_time = 0;
			return result;
		} //end if
		//get direction and distance to reachability start
		VectorSubtract(reach->start, ms->origin, dir1);
		if (!(ms->moveflags & MFL_SWIMMING)) dir1[2] = 0;
		dist1 = VectorNormalize(dir1);
		//if the elevator isn't down
		if (!MoverDown(reach))
		{
#ifdef DEBUG_ELEVATOR
			botimport.Print(PRT_MESSAGE, "elevator not down\n");
#endif //DEBUG_ELEVATOR
			if (BotCallPlat2(ms, reach, &result))
			{
				result.type = RESULTTYPE_ELEVATORUP;
				result.flags |= MOVERESULT_WAITING;
				return result;
			} //end if
			//Q2: wait clear of the plat and, in water, with the head above it
			BotPlatWaitPoint(reach, dir);
			VectorSubtract(dir, ms->origin, dir);
			dir[2] = 0;
			dist = VectorNormalize(dir);
			//
			BotCheckBlocked(ms, dir, false, &result);
			//
			if (dist > 60) dist = 60;
			speed = 360 - (360 - 6 * dist);
			//
			if (ms->moveflags & MFL_SWIMMING)
			{
				VectorAdd(ms->origin, ms->viewoffset, end);
				if (AAS_PointContents(end) & (CONTENTS_WATER|CONTENTS_SLIME|CONTENTS_LAVA))
					EA_MoveUp(ms->client);
				if (speed > 5) EA_Move(ms->client, dir, speed);
			} //end if
			else if (!BotCheckBarrierJump(ms, dir, 50))
			{
				if (speed > 5) EA_Move(ms->client, dir, speed);
			} //end if
			VectorCopy(dir, result.movedir);
			//
			if (ms->moveflags & MFL_SWIMMING) result.flags |= MOVERESULT_SWIMVIEW;
			//this isn't a failure... just wait till the elevator comes down
			result.type = RESULTTYPE_ELEVATORUP;
			result.flags |= MOVERESULT_WAITING;
			return result;
		} //end if
		//get direction and distance to elevator bottom center
		MoverBottomCenter(reach, bottomcenter);
		VectorSubtract(bottomcenter, ms->origin, dir2);
		if (!(ms->moveflags & MFL_SWIMMING)) dir2[2] = 0;
		dist2 = VectorNormalize(dir2);
		//if very close to the reachability start or
		//closer to the elevator center or
		//between reachability start and elevator center
		if (dist1 < 20 || dist2 < dist1 || DotProduct(dir1, dir2) < 0)
		{
#ifdef DEBUG_ELEVATOR
			botimport.Print(PRT_MESSAGE, "bot moving to center\n");
#endif //DEBUG_ELEVATOR
			dist = dist2;
			VectorCopy(dir2, dir);
		} //end if
		else //closer to the reachability start
		{
#ifdef DEBUG_ELEVATOR
			botimport.Print(PRT_MESSAGE, "bot moving to start\n");
#endif //DEBUG_ELEVATOR
			dist = dist1;
			VectorCopy(dir1, dir);
		} //end else
		//
		BotCheckBlocked(ms, dir, false, &result);
		//
		if (dist > 60) dist = 60;
		speed = 400 - (400 - 6 * dist);
		//Q2: Rogue has lifts at the bottom of a pool, swim to them
		if ((ms->moveflags & MFL_SWIMMING) || !BotCheckBarrierJump(ms, dir, 50))
		{
			EA_Move(ms->client, dir, speed);
		} //end if
		VectorCopy(dir, result.movedir);
		//
		if (ms->moveflags & MFL_SWIMMING) result.flags |= MOVERESULT_SWIMVIEW;
	} //end else
	return result;
} //end of the function BotTravel_Elevator
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotFinishTravel_Elevator(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t bottomcenter, bottomdir, topdir;
	bot_moveresult_t_cleared( result );

	//
	MoverBottomCenter(reach, bottomcenter);
	VectorSubtract(bottomcenter, ms->origin, bottomdir);
	//
	VectorSubtract(reach->end, ms->origin, topdir);
	//
	if (fabs(bottomdir[2]) < fabs(topdir[2]))
	{
		VectorNormalize(bottomdir);
		EA_Move(ms->client, bottomdir, 300);
	} //end if
	else
	{
		VectorNormalize(topdir);
		EA_Move(ms->client, topdir, 300);
	} //end else
	return result;
} //end of the function BotFinishTravel_Elevator
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
void BotFuncBobStartEnd(aas_reachability_t *reach, vec3_t start, vec3_t end, vec3_t origin)
{
	int spawnflags, modelnum;
	vec3_t mins, maxs, mid, angles = {0, 0, 0};
	int num0, num1;

	modelnum = reach->facenum & 0x0000FFFF;
	if (!AAS_OriginOfMoverWithModelNum(modelnum, origin))
	{
		botimport.Print(PRT_MESSAGE, "BotFuncBobStartEnd: no entity with model %d\n", modelnum);
		VectorSet(start, 0, 0, 0);
		VectorSet(end, 0, 0, 0);
		return;
	} //end if
	AAS_BSPModelMinsMaxsOrigin(modelnum, angles, mins, maxs, NULL);
	VectorAdd(mins, maxs, mid);
	VectorScale(mid, 0.5, mid);
	VectorCopy(mid, start);
	VectorCopy(mid, end);
	spawnflags = reach->facenum >> 16;
	num0 = reach->edgenum >> 16;
	if (num0 > 0x00007FFF) num0 |= 0xFFFF0000;
	num1 = reach->edgenum & 0x0000FFFF;
	if (num1 > 0x00007FFF) num1 |= 0xFFFF0000;
	if (spawnflags & 1)
	{
		start[0] = num0;
		end[0] = num1;
		//
		origin[0] += mid[0];
		origin[1] = mid[1];
		origin[2] = mid[2];
	} //end if
	else if (spawnflags & 2)
	{
		start[1] = num0;
		end[1] = num1;
		//
		origin[0] = mid[0];
		origin[1] += mid[1];
		origin[2] = mid[2];
	} //end else if
	else
	{
		start[2] = num0;
		end[2] = num1;
		//
		origin[0] = mid[0];
		origin[1] = mid[1];
		origin[2] += mid[2];
	} //end else
} //end of the function BotFuncBobStartEnd
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotTravel_FuncBobbing(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t dir, dir1, dir2, hordir, bottomcenter, bob_start, bob_end, bob_origin;
	float dist, dist1, dist2, speed;
	bot_moveresult_t_cleared( result );

	//
	BotFuncBobStartEnd(reach, bob_start, bob_end, bob_origin);
	//if standing ontop of the func_bobbing
	if (BotOnMover(ms->origin, ms->entitynum, reach))
	{
#ifdef DEBUG_FUNCBOB
		botimport.Print(PRT_MESSAGE, "bot on func_bobbing\n");
#endif
		//if near end point of reachability
		VectorSubtract(bob_origin, bob_end, dir);
		if (VectorLength(dir) < 24)
		{
#ifdef DEBUG_FUNCBOB
			botimport.Print(PRT_MESSAGE, "bot moving to reachability end\n");
#endif
			//move to the end point
			VectorSubtract(reach->end, ms->origin, hordir);
			hordir[2] = 0;
			VectorNormalize(hordir);
			if (!BotCheckBarrierJump(ms, hordir, 100))
			{
				EA_Move(ms->client, hordir, 400);
			} //end if
			VectorCopy(hordir, result.movedir);
		} //end else
		//if not really close to the center of the elevator
		else
		{
			MoverBottomCenter(reach, bottomcenter);
			VectorSubtract(bottomcenter, ms->origin, hordir);
			hordir[2] = 0;
			dist = VectorNormalize(hordir);
			//
			if (dist > 10)
			{
#ifdef DEBUG_FUNCBOB
				botimport.Print(PRT_MESSAGE, "bot moving to func_bobbing center\n");
#endif
				//move to the center of the plat
				if (dist > 100) dist = 100;
				speed = 400 - (400 - 4 * dist);
				//
				EA_Move(ms->client, hordir, speed);
				VectorCopy(hordir, result.movedir);
			} //end if
		} //end else
	} //end if
	else
	{
#ifdef DEBUG_FUNCBOB
		botimport.Print(PRT_MESSAGE, "bot not ontop of func_bobbing\n");
#endif
		//if very near the reachability end
		VectorSubtract(reach->end, ms->origin, dir);
		dist = VectorLength(dir);
		if (dist < 64)
		{
#ifdef DEBUG_FUNCBOB
			botimport.Print(PRT_MESSAGE, "bot moving to end\n");
#endif
			if (dist > 60) dist = 60;
			speed = 360 - (360 - 6 * dist);
			//if swimming or no barrier jump
			if ((ms->moveflags & MFL_SWIMMING) || !BotCheckBarrierJump(ms, dir, 50))
			{
				if (speed > 5) EA_Move(ms->client, dir, speed);
			} //end if
			VectorCopy(dir, result.movedir);
			//
			if (ms->moveflags & MFL_SWIMMING) result.flags |= MOVERESULT_SWIMVIEW;
			//stop using this reachability
			ms->reachability_time = 0;
			return result;
		} //end if
		//get direction and distance to reachability start
		VectorSubtract(reach->start, ms->origin, dir1);
		if (!(ms->moveflags & MFL_SWIMMING)) dir1[2] = 0;
		dist1 = VectorNormalize(dir1);
		//if func_bobbing is Not its start position
		VectorSubtract(bob_origin, bob_start, dir);
		if (VectorLength(dir) > 16)
		{
#ifdef DEBUG_FUNCBOB
			botimport.Print(PRT_MESSAGE, "func_bobbing not at start\n");
#endif
			dist = dist1;
			VectorCopy(dir1, dir);
			//
			BotCheckBlocked(ms, dir, false, &result);
			//
			if (dist > 60) dist = 60;
			speed = 360 - (360 - 6 * dist);
			//
			if (!(ms->moveflags & MFL_SWIMMING) && !BotCheckBarrierJump(ms, dir, 50))
			{
				if (speed > 5) EA_Move(ms->client, dir, speed);
			} //end if
			VectorCopy(dir, result.movedir);
			//
			if (ms->moveflags & MFL_SWIMMING) result.flags |= MOVERESULT_SWIMVIEW;
			//this isn't a failure... just wait till the func_bobbing arrives
			result.type = RESULTTYPE_WAITFORFUNCBOBBING;
			result.flags |= MOVERESULT_WAITING;
			return result;
		} //end if
		//get direction and distance to func_bob bottom center
		MoverBottomCenter(reach, bottomcenter);
		VectorSubtract(bottomcenter, ms->origin, dir2);
		if (!(ms->moveflags & MFL_SWIMMING)) dir2[2] = 0;
		dist2 = VectorNormalize(dir2);
		//if very close to the reachability start or
		//closer to the elevator center or
		//between reachability start and func_bobbing center
		if (dist1 < 20 || dist2 < dist1 || DotProduct(dir1, dir2) < 0)
		{
#ifdef DEBUG_FUNCBOB
			botimport.Print(PRT_MESSAGE, "bot moving to func_bobbing center\n");
#endif
			dist = dist2;
			VectorCopy(dir2, dir);
		} //end if
		else //closer to the reachability start
		{
#ifdef DEBUG_FUNCBOB
			botimport.Print(PRT_MESSAGE, "bot moving to reachability start\n");
#endif
			dist = dist1;
			VectorCopy(dir1, dir);
		} //end else
		//
		BotCheckBlocked(ms, dir, false, &result);
		//
		if (dist > 60) dist = 60;
		speed = 400 - (400 - 6 * dist);
		//
		if (!(ms->moveflags & MFL_SWIMMING) && !BotCheckBarrierJump(ms, dir, 50))
		{
			EA_Move(ms->client, dir, speed);
		} //end if
		VectorCopy(dir, result.movedir);
		//
		if (ms->moveflags & MFL_SWIMMING) result.flags |= MOVERESULT_SWIMVIEW;
	} //end else
	return result;
} //end of the function BotTravel_FuncBobbing
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotFinishTravel_FuncBobbing(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t bob_origin, bob_start, bob_end, dir, hordir, bottomcenter;
	bot_moveresult_t_cleared( result );
	float dist, speed;

	//
	BotFuncBobStartEnd(reach, bob_start, bob_end, bob_origin);
	//
	VectorSubtract(bob_origin, bob_end, dir);
	dist = VectorLength(dir);
	//if the func_bobbing is near the end
	if (dist < 16)
	{
		VectorSubtract(reach->end, ms->origin, hordir);
		if (!(ms->moveflags & MFL_SWIMMING)) hordir[2] = 0;
		dist = VectorNormalize(hordir);
		//
		if (dist > 60) dist = 60;
		speed = 360 - (360 - 6 * dist);
		//
		if (speed > 5) EA_Move(ms->client, dir, speed);
		VectorCopy(dir, result.movedir);
		//
		if (ms->moveflags & MFL_SWIMMING) result.flags |= MOVERESULT_SWIMVIEW;
	} //end if
	else
	{
		MoverBottomCenter(reach, bottomcenter);
		VectorSubtract(bottomcenter, ms->origin, hordir);
		if (!(ms->moveflags & MFL_SWIMMING)) hordir[2] = 0;
		dist = VectorNormalize(hordir);
		//
		if (dist > 5)
		{
			//move to the center of the plat
			if (dist > 100) dist = 100;
			speed = 400 - (400 - 4 * dist);
			//
			EA_Move(ms->client, hordir, speed);
			VectorCopy(hordir, result.movedir);
		} //end if
	} //end else
	return result;
} //end of the function BotFinishTravel_FuncBobbing
//===========================================================================
// Q2: a ride on a func_train (AAS_Reachability_FuncTrain, be_aas_reach.c).
// The bot waits at the start, beside the train's way, and gets on when a
// train of the path comes by -- jumping if its top is higher than a step --
// stays on the middle of the top, and gets off towards the end once the
// train is where the ride leaves it.  The facenum is a model of the path,
// the edgenum the path positions where the ride gets on and off.
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
static int BotTrainMins(int modelnum, vec3_t mins)
{
	vec3_t origin, bmins, bmaxs, angles = {0, 0, 0};

	if (!AAS_OriginOfMoverWithModelNum(modelnum, origin)) return false;
	AAS_BSPModelMinsMaxsOrigin(modelnum, angles, bmins, bmaxs, NULL);
	VectorAdd(origin, bmins, mins);
	return true;
} //end of the function BotTrainMins

static int BotTrainPos(aas_trainpath_t *path, int modelnum, float *pos, vec3_t mins)
{
	float guess, dt;

	if (modelnum <= 0 || modelnum >= MAX_MODELS) return false;
	if (!BotTrainMins(modelnum, mins)) return false;
	guess = -1;
	dt = AAS_Time() - trainpostime[modelnum];
	if (trainpostime[modelnum] > 0 && dt >= 0 && dt < 1)
		guess = fmod(trainpos[modelnum] + path->speed * dt, path->length);
	*pos = AAS_TrainPathPos(path, mins, guess);
	trainpos[modelnum] = *pos;
	trainpostime[modelnum] = AAS_Time();
	return true;
} //end of the function BotTrainPos

//the entity under the bot's feet, with a box that stays clear of a ceiling
//as low as a rider's head (the tunnels of q2dm8's crates)
static int BotStandingOn(bot_movestate_t *ms)
{
	vec3_t mins = {-15, -15, -24}, maxs = {15, 15, -16}, end;
	bsp_trace_t trace;

	VectorCopy(ms->origin, end);
	end[2] -= 4;
	trace = AAS_Trace(ms->origin, mins, maxs, end, ms->entitynum, CONTENTS_SOLID|CONTENTS_PLAYERCLIP);
	if (trace.startsolid || trace.fraction >= 1) return -1;
	if (trace.ent == ENTITYNUM_WORLD || trace.ent == ENTITYNUM_NONE) return -1;
	return trace.ent;
} //end of the function BotStandingOn

int BotRidingTrain(bot_movestate_t *ms, int modelnum)
{
	aas_reachability_t reach;
	aas_trainpath_t *path;

	if (!ms->lastreachnum) return false;
	AAS_ReachabilityFromNum(ms->lastreachnum, &reach);
	if ((reach.traveltype & TRAVELTYPE_MASK) != TRAVEL_FUNCTRAIN) return false;
	path = AAS_TrainPathForModel(reach.facenum);
	return path && path == AAS_TrainPathForModel(modelnum);
} //end of the function BotRidingTrain

bot_moveresult_t BotTravel_FuncTrain(bot_movestate_t *ms, aas_reachability_t *reach)
{
	int ent, modelnum, i;
	float onpos, offpos, pos, t, bestt, ridden, ride, dist, facedist, speed, go;
	vec3_t mins, center, dir, face, wait;
	aas_trainpath_t *path;
	bot_moveresult_t result;

	BotClearMoveResult(&result);
	path = AAS_TrainPathForModel(reach->facenum);
	if (!path)
	{
		result.failure = true;
		return result;
	} //end if
	onpos = (reach->edgenum >> 16) & 0x0000FFFF;
	offpos = reach->edgenum & 0x0000FFFF;
	ride = AAS_TrainPathTime(path, onpos, offpos);
	//on a train of the path
	ent = BotStandingOn(ms);
	modelnum = (ent > 0) ? AAS_EntityModelindex(ent) : 0;
	if (modelnum > 0 && AAS_TrainPathForModel(modelnum) == path && BotTrainPos(path, modelnum, &pos, mins))
	{
		ms->trainreach = ms->lastreachnum;
		//how far the train has gone since the bot got on (on one not there
		//yet, less than nothing)
		ridden = AAS_TrainPathTime(path, onpos, pos);
		if (ridden > 0.5 * path->looptime) ridden -= path->looptime;
		//while riding give it time
		if (ridden < ride + 3) ms->reachability_time = AAS_Time() + 2;
		if (ridden >= ride - 0.1)
		{
			//get off towards the end
			VectorSubtract(reach->end, ms->origin, dir);
			dir[2] = 0;
			VectorNormalize(dir);
			EA_Move(ms->client, dir, 400);
		} //end if
		else
		{
			//stay on the middle of the top
			VectorSet(center, mins[0] + 0.5 * path->size[0], mins[1] + 0.5 * path->size[1], ms->origin[2]);
			VectorSubtract(center, ms->origin, dir);
			dir[2] = 0;
			dist = VectorNormalize(dir);
			if (dist > 8) EA_Move(ms->client, dir, dist * 4 > 200 ? 200 : dist * 4);
			result.flags |= MOVERESULT_WAITING;
		} //end else
		VectorCopy(dir, result.movedir);
		return result;
	} //end if
	//the top of the train when it is where the ride gets on
	AAS_TrainPathPoint(path, onpos, mins);
	VectorSet(face, mins[0] + 0.5 * path->size[0], mins[1] + 0.5 * path->size[1], mins[2] + path->size[2] + 24);
	//where the bot waits (bspc put it back from the edge)
	VectorCopy(reach->start, wait);
	//when the first train of the path is where the ride gets on
	bestt = 999999;
	for (i = 0; i < path->numtrains; i++)
	{
		if (!BotTrainPos(path, path->trainmodel[i], &pos, mins)) continue;
		t = AAS_TrainPathTime(path, pos, onpos);
		if (t < bestt) bestt = t;
	} //end for
	//the run onto the train's top
	VectorSubtract(face, ms->origin, dir);
	dir[2] = 0;
	facedist = VectorNormalize(dir);
	go = facedist / 300 + 0.2;
	VectorSubtract(wait, ms->origin, center);
	center[2] = 0;
	dist = VectorLength(center);
	if (dist < 48 && bestt <= go && bestt >= go - 0.3)
	{
		//jump onto a top higher than a step, once close to it
		if (face[2] - ms->origin[2] > sv_maxstep->value && facedist < 72) EA_Jump(ms->client);
		EA_Move(ms->client, dir, 400);
		//a missed train is soon given up
		if (ms->jumpreach != ms->lastreachnum) ms->reachability_time = AAS_Time() + 1.5;
		ms->jumpreach = ms->lastreachnum;
		VectorCopy(dir, result.movedir);
		return result;
	} //end if
	//walk to where the bot waits and wait there
	VectorSubtract(wait, ms->origin, dir);
	dir[2] = 0;
	dist = VectorNormalize(dir);
	if (dist > 64) speed = 400;
	else speed = 5 * dist;
	BotCheckBlocked(ms, dir, true, &result);
	if (speed > 10) EA_Move(ms->client, dir, speed);
	VectorCopy(dir, result.movedir);
	if (dist < 48) result.flags |= MOVERESULT_WAITING;
	return result;
} //end of the function BotTravel_FuncTrain
//===========================================================================
// Q2: in the air getting on a train (towards the top of the train nearest
// the bot) or getting off it (towards the end)
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotFinishTravel_FuncTrain(bot_movestate_t *ms, aas_reachability_t *reach)
{
	int i;
	float dist, bestdist;
	vec3_t mins, center, dir, bestdir;
	aas_trainpath_t *path;
	bot_moveresult_t result;

	BotClearMoveResult(&result);
	path = AAS_TrainPathForModel(reach->facenum);
	if (!path) return result;
	VectorSubtract(reach->end, ms->origin, bestdir);
	if (!ms->trainreach)
	{
		//getting on
		bestdist = 999999;
		for (i = 0; i < path->numtrains; i++)
		{
			if (!BotTrainMins(path->trainmodel[i], mins)) continue;
			VectorSet(center, mins[0] + 0.5 * path->size[0], mins[1] + 0.5 * path->size[1], mins[2] + path->size[2] + 24);
			VectorSubtract(center, ms->origin, dir);
			dist = VectorLength(dir);
			if (dist < bestdist)
			{
				bestdist = dist;
				VectorCopy(dir, bestdir);
			} //end if
		} //end for
	} //end if
	bestdir[2] = 0;
	VectorNormalize(bestdir);
	EA_Move(ms->client, bestdir, 400);
	VectorCopy(bestdir, result.movedir);
	return result;
} //end of the function BotFinishTravel_FuncTrain
//===========================================================================
// 0  no valid grapple hook visible
// 1  the grapple hook is still flying
// 2  the grapple hooked into a wall
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
int GrappleState(bot_movestate_t *ms, aas_reachability_t *reach)
{
	int i;
	aas_entityinfo_t entinfo;

	//if the grapple hook is pulling
	if (ms->moveflags & MFL_GRAPPLEPULL)
		return 2;
	if (IG_HookDetect()) return IG_GrappleState(ms->origin, ms->viewoffset, reach->end); /* IG: IG-6 */
	//check for a visible grapple missile entity
	//or visible grapple entity
	for (i = AAS_NextEntity(0); i; i = AAS_NextEntity(i))
	{
		if (AAS_EntityType(i) == (int) entitytypemissile->value)
		{
			AAS_EntityInfo(i, &entinfo);
			if (entinfo.weapon == (int) weapindex_grapple->value)
			{
				return 1;
			} //end if
		} //end if
	} //end for
	//no valid grapple at all
	return 0;
} //end of the function GrappleState
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
void BotResetGrapple(bot_movestate_t *ms)
{
	aas_reachability_t reach;

	AAS_ReachabilityFromNum(ms->lastreachnum, &reach);
	//if not using the grapple hook reachability anymore
	if ((reach.traveltype & TRAVELTYPE_MASK) != TRAVEL_GRAPPLEHOOK)
	{
		if ((ms->moveflags & MFL_ACTIVEGRAPPLE) || ms->grapplevisible_time)
		{
			if (offhandgrapple->value)
				EA_Command(ms->client, cmd_grappleoff->string);
			ms->moveflags &= ~MFL_ACTIVEGRAPPLE;
			ms->grapplevisible_time = 0;
#ifdef DEBUG_GRAPPLE
			botimport.Print(PRT_MESSAGE, "reset grapple\n");
#endif //DEBUG_GRAPPLE
		} //end if
	} //end if
} //end of the function BotResetGrapple
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotTravel_Grapple(bot_movestate_t *ms, aas_reachability_t *reach)
{
	bot_moveresult_t_cleared( result );
	float dist, speed;
	vec3_t dir, viewdir, org;
	int state, areanum;
	bsp_trace_t trace;

	aas_reachability_t ig_reach; /* IG-36 */
	int ig_mine = 0;

	IG_GrappleTravelNote(ms->client); /* IG: the hook watchdog (IG-6) */
	/* IG: IG-40 -- the planner climbs this route itself (ig_planclimb): no stock move, aim or fire meanwhile */
	if (IG_HookDetect() && !(ms->moveflags & MFL_ACTIVEGRAPPLE) && IG_PlanClimbOwns(ms->client, ms->lastreachnum)) return result;
	if (IG_HookDetect()) ig_mine = IG_ClimbAimReach(ms->client, ms->lastreachnum, reach, &ig_reach); /* IG: IG-36, 1 frame anchor, 2 landing only */
	if (ig_mine == 1) reach = &ig_reach;
#ifdef DEBUG_GRAPPLE
	static int debugline;
	if (!debugline) debugline = botimport.DebugLineCreate();
	botimport.DebugLineShow(debugline, reach->start, reach->end, LINECOLOR_BLUE);
#endif //DEBUG_GRAPPLE

	//
	if (ms->moveflags & MFL_GRAPPLERESET)
	{
		if (offhandgrapple->value)
			EA_Command(ms->client, cmd_grappleoff->string);
		ms->moveflags &= ~MFL_ACTIVEGRAPPLE;
		return result;
	} //end if
	//
	if (!(int) offhandgrapple->value)
	{
		result.weapon = weapindex_grapple->value;
		result.flags |= MOVERESULT_MOVEMENTWEAPON;
	} //end if
	//
	if (ms->moveflags & MFL_ACTIVEGRAPPLE)
	{
#ifdef DEBUG_GRAPPLE
		botimport.Print(PRT_MESSAGE, "BotTravel_Grapple: active grapple\n");
#endif //DEBUG_GRAPPLE
		//
		state = GrappleState(ms, reach);
		//
		VectorSubtract(reach->end, ms->origin, dir);
		dir[2] = 0;
		dist = VectorLength(dir);
		if (IG_HookDetect()) dist = IG_GrappleDist(ms->client, ms->lastreachnum, ms->origin, ms->viewoffset, reach, ms->lastgrappledist); /* IG: IG-6 */
		//if very close to the grapple end or the grappled is hooked and
		//the bot doesn't get any closer
		/* IG-36: with its own anchor, let go over the landing whatever the hook's
		 * state -- it bites the frame a little off the aimed point, the latch
		 * test missed it, and the bot held on at the door (Billy) */
		if (IG_HookDetect() && ((state == 2 && !(ig_mine == 1 && IG_ClimbAimOverhead(ms->client)) && IG_ClimbLetGo(ms->origin, reach)) || (ig_mine && state && (IG_ClimbAimLetGoArc(ms->client, ms->origin, ms->velocity) || IG_ClimbAimLetGo(ms->client, ms->origin, ms->velocity))))) { dist = 0; ms->lastgrappledist = 0; botimport.Print(PRT_MESSAGE, "ig: climb letgo %d\n", ms->client); } /* IG: IG-32 */
		if (state && dist < 48)
		{
			if (ms->lastgrappledist - dist < 1)
			{
#ifdef DEBUG_GRAPPLE
				botimport.Print(PRT_ERROR, "grapple normal end\n");
#endif //DEBUG_GRAPPLE
				if (offhandgrapple->value)
					EA_Command(ms->client, cmd_grappleoff->string);
				ms->moveflags &= ~MFL_ACTIVEGRAPPLE;
				ms->moveflags |= MFL_GRAPPLERESET;
				ms->reachability_time = 0;	//end the reachability
				return result;
			} //end if
		} //end if
		//if no valid grapple at all, or the grapple hooked and the bot
		//isn't moving anymore
		else if (!state || (state == 2 && dist > ms->lastgrappledist - 2))
		{
			if (ms->grapplevisible_time < AAS_Time() - 0.4)
			{
#ifdef DEBUG_GRAPPLE
				botimport.Print(PRT_ERROR, "grapple not visible\n");
#endif //DEBUG_GRAPPLE
				if (offhandgrapple->value)
					EA_Command(ms->client, cmd_grappleoff->string);
				ms->moveflags &= ~MFL_ACTIVEGRAPPLE;
				ms->moveflags |= MFL_GRAPPLERESET;
				ms->reachability_time = 0;	//end the reachability
				return result;
			} //end if
		} //end if
		else
		{
			ms->grapplevisible_time = AAS_Time();
		} //end else
		//
		if (!(int) offhandgrapple->value)
		{
			EA_Attack(ms->client);
		} //end if
		/* IG-32: while the hook flies (not bitten yet), keep running toward the
		 * anchor instead of standing still (Billy) */
		if (IG_HookDetect() && (IG_ClimbRun() & 1) && state == 1 && (ms->moveflags & MFL_ONGROUND)) {
			vec3_t rd;
			VectorSubtract(reach->end, ms->origin, rd); rd[2] = 0;
			if (VectorNormalize(rd) > 32) EA_Move(ms->client, rd, 400);
		}
		//remember the current grapple distance
		ms->lastgrappledist = dist;
		/* IG-36: look where it is going -- at the landing, level -- not around
		 * (Billy: it turned around during the climb to the lava-room door) */
		if (ig_mine && IG_ClimbLookDir(ms->client, ms->origin, dir))
		{
			Vector2Angles(dir, result.ideal_viewangles);
			result.flags |= MOVERESULT_MOVEMENTVIEW;
		}
	} //end if
	else
	{
#ifdef DEBUG_GRAPPLE
		botimport.Print(PRT_MESSAGE, "BotTravel_Grapple: inactive grapple\n");
#endif //DEBUG_GRAPPLE
		//
		ms->grapplevisible_time = AAS_Time();
		//
		VectorSubtract(reach->start, ms->origin, dir);
		if (!(ms->moveflags & MFL_SWIMMING)) dir[2] = 0;
		VectorAdd(ms->origin, ms->viewoffset, org);
		VectorSubtract(reach->end, org, viewdir);
		if (IG_HookDetect() && ig_mine != 1) IG_GrappleAim(org, reach->end, ms->viewoffset[2], ms->entitynum, viewdir); /* IG: IG-6; IG-36's anchors are exact */
		//
		dist = VectorNormalize(dir);
		if (IG_HookDetect()) dist = IG_GrappleStartDist(dist); /* IG: IG-6, no running in place */
		Vector2Angles(viewdir, result.ideal_viewangles);
		result.flags |= MOVERESULT_MOVEMENTVIEW;
		//
		if ((dist < 5 &&
			fabs(AngleDiff(result.ideal_viewangles[0], ms->viewangles[0])) < 2 &&
			fabs(AngleDiff(result.ideal_viewangles[1], ms->viewangles[1])) < 2) ||
			(IG_HookDetect() && IG_ClimbFireNow(ms->origin, ms->viewoffset, ms->viewangles, reach->start, viewdir, ms->entitynum, sqrt(ms->velocity[0] * ms->velocity[0] + ms->velocity[1] * ms->velocity[1])))) /* IG: IG-32 */
		{
#ifdef DEBUG_GRAPPLE
			botimport.Print(PRT_MESSAGE, "BotTravel_Grapple: activating grapple\n");
#endif //DEBUG_GRAPPLE
			//check if the grapple missile path is clear
			VectorAdd(ms->origin, ms->viewoffset, org);
			trace = AAS_Trace(org, NULL, NULL, reach->end, ms->entitynum, CONTENTS_SOLID);
			VectorSubtract(reach->end, trace.endpos, dir);
			if (VectorLength(dir) > 16)
			{
				if (IG_HookDetect()) IG_GrappleBlocked(ms->lastreachnum); /* IG: IG-6, no retry loop */
				result.failure = true;
				return result;
			} //end if
			//activate the grapple
			if (offhandgrapple->value)
			{
				EA_Command(ms->client, cmd_grappleon->string);
				IG_NoteHookFire(ms->client); /* IG: one hook clock (IG-9) */
				if (IG_HookDetect()) botimport.Print(PRT_MESSAGE, "ig: climb fire %d reach %d\n", ms->client, ms->lastreachnum); /* IG: IG-32 */
			} //end if
			else
			{
				EA_Attack(ms->client);
			} //end else
			ms->moveflags |= MFL_ACTIVEGRAPPLE;
			ms->lastgrappledist = 999999;
		} //end if
		else
		{
			if (dist < 70) speed = 300 - (300 - 4 * dist);
			else speed = 400;
			/* IG: IG-32, run in -- past the start too, along the line to the
			 * anchor -- once the aim is nearly there (15 degrees); turning still,
			 * the stock approach: slow to the start and fire there (running in
			 * unaimed lost a third to two thirds of the climbs) */
			if (IG_HookDetect() && (IG_ClimbRun() & 1) &&
				fabs(AngleDiff(result.ideal_viewangles[0], ms->viewangles[0])) < 15 &&
				fabs(AngleDiff(result.ideal_viewangles[1], ms->viewangles[1])) < 15) {
				speed = 400;
				if (IG_ClimbRunWindow(ms->origin, reach->start, viewdir, sqrt(ms->velocity[0] * ms->velocity[0] + ms->velocity[1] * ms->velocity[1]))) { dir[0] = viewdir[0]; dir[1] = viewdir[1]; dir[2] = 0; VectorNormalize(dir); }
			}
			//
			BotCheckBlocked(ms, dir, true, &result);
			//elemantary action move in direction
			EA_Move(ms->client, dir, speed);
			VectorCopy(dir, result.movedir);
		} //end else
		//if in another area before actually grappling
		areanum = AAS_PointAreaNum(ms->origin);
		if (areanum && areanum != ms->reachareanum &&
			!(IG_HookDetect() && (IG_ClimbRun() & 1) && IG_ClimbRunWindow(ms->origin, reach->start, viewdir, sqrt(ms->velocity[0] * ms->velocity[0] + ms->velocity[1] * ms->velocity[1])))) ms->reachability_time = 0; /* IG: IG-32, the run-in window keeps the climb */
	} //end else
	return result;
} //end of the function BotTravel_Grapple
//===========================================================================
// Q2: a rocket jump times the shot and the jump to Q2's frames.  The bot
// waits at the start looking down, with the launcher idle and fire released
// (Q2_BotRocketJumpReady), then fires in the first half of its frame and
// jumps in the second (EA_DelayedJump).  The rocket explodes in the next
// server frame, 12 units under the bot's feet once it has left the ground,
// and throws it up at 612 (measured in q2ded; jump and fire in one half
// frame: 556, jump a frame before the shot: 456, the shot alone: 394).  The
// launcher fires from the right hand, so the blast also pushes the bot to
// the left: it faces 90 degrees right of the goal.
//
// Parameter:				-
// Returns:					-
// Changes Globals:			-
//===========================================================================
extern int Q2_BotRocketJumpReady(int client);

bot_moveresult_t BotTravel_RocketJump(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t hordir, jumpdir;
	float dist, speed;
	bot_moveresult_t_cleared( result );

	//botimport.Print(PRT_MESSAGE, "BotTravel_RocketJump: bah\n");
	//
	hordir[0] = reach->start[0] - ms->origin[0];
	hordir[1] = reach->start[1] - ms->origin[1];
	hordir[2] = 0;
	//
	dist = VectorNormalize(hordir);
	//the direction of the jump
	jumpdir[0] = reach->end[0] - reach->start[0];
	jumpdir[1] = reach->end[1] - reach->start[1];
	jumpdir[2] = 0;
	VectorNormalize(jumpdir);
	//look straight down, with the goal on the left
	Vector2Angles(jumpdir, result.ideal_viewangles);
	result.ideal_viewangles[YAW] = AngleMod(result.ideal_viewangles[YAW] - 90);
	result.ideal_viewangles[PITCH] = 90;
	//
	if (dist < 5 && (ms->moveflags & MFL_ONGROUND) &&
			fabs(AngleDiff(result.ideal_viewangles[0], ms->viewangles[0])) < 5 &&
			fabs(AngleDiff(result.ideal_viewangles[1], ms->viewangles[1])) < 5)
	{
		//botimport.Print(PRT_MESSAGE, "between jump start and run start point\n");
		if (Q2_BotRocketJumpReady(ms->client))
		{
			//fire now, jump in the second half of the frame
			EA_Attack(ms->client);
			EA_DelayedJump(ms->client);
			EA_Move(ms->client, jumpdir, 400);
			//
			ms->jumpreach = ms->lastreachnum;
		} //end if
		//else stand still until the launcher is ready
		VectorCopy(jumpdir, hordir);
	} //end if
	else
	{
		if (dist > 80) dist = 80;
		speed = 400 - (400 - 5 * dist);
		EA_Move(ms->client, hordir, speed);
	} //end else
	//set the view angles directly
	EA_View(ms->client, result.ideal_viewangles);
	//view is important for the movement
	result.flags |= MOVERESULT_MOVEMENTVIEWSET;
	//select the rocket launcher
	EA_SelectWeapon(ms->client, (int) weapindex_rocketlauncher->value);
	//weapon is used for movement
	result.weapon = (int) weapindex_rocketlauncher->value;
	result.flags |= MOVERESULT_MOVEMENTWEAPON;
	//
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotTravel_RocketJump
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotTravel_BFGJump(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t hordir;
	float dist, speed;
	bot_moveresult_t_cleared( result );

	//botimport.Print(PRT_MESSAGE, "BotTravel_BFGJump: bah\n");
	//
	hordir[0] = reach->start[0] - ms->origin[0];
	hordir[1] = reach->start[1] - ms->origin[1];
	hordir[2] = 0;
	//
	dist = VectorNormalize(hordir);
	//
	if (dist < 5 &&
			fabs(AngleDiff(result.ideal_viewangles[0], ms->viewangles[0])) < 5 &&
			fabs(AngleDiff(result.ideal_viewangles[1], ms->viewangles[1])) < 5)
	{
		//botimport.Print(PRT_MESSAGE, "between jump start and run start point\n");
		hordir[0] = reach->end[0] - ms->origin[0];
		hordir[1] = reach->end[1] - ms->origin[1];
		hordir[2] = 0;
		VectorNormalize(hordir);
		//elemantary action jump
		EA_Jump(ms->client);
		EA_Attack(ms->client);
		EA_Move(ms->client, hordir, 800);
		//
		ms->jumpreach = ms->lastreachnum;
	} //end if
	else
	{
		if (dist > 80) dist = 80;
		speed = 400 - (400 - 5 * dist);
		EA_Move(ms->client, hordir, speed);
	} //end else
	//look in the movement direction
	Vector2Angles(hordir, result.ideal_viewangles);
	//look straight down
	result.ideal_viewangles[PITCH] = 90;
	//set the view angles directly
	EA_View(ms->client, result.ideal_viewangles);
	//view is important for the movement
	result.flags |= MOVERESULT_MOVEMENTVIEWSET;
	//select the rocket launcher
	EA_SelectWeapon(ms->client, (int) weapindex_bfg10k->value);
	//weapon is used for movement
	result.weapon = (int) weapindex_bfg10k->value;
	result.flags |= MOVERESULT_MOVEMENTWEAPON;
	//
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotTravel_BFGJump
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotFinishTravel_WeaponJump(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t hordir, dir;
	float speed;
	bot_moveresult_t_cleared( result );

	//if not jumped yet
	if (!ms->jumpreach) return result;
	/*
	//go straight to the reachability end
	hordir[0] = reach->end[0] - ms->origin[0];
	hordir[1] = reach->end[1] - ms->origin[1];
	hordir[2] = 0;
	VectorNormalize(hordir);
	//always use max speed when traveling through the air
	EA_Move(ms->client, hordir, 800);
	VectorCopy(hordir, result.movedir);
	*/
	//
	if (!BotAirControl(ms->origin, ms->velocity, reach->end, hordir, &speed))
	{
		//go straight to the reachability end
		VectorSubtract(reach->end, ms->origin, hordir);
		hordir[2] = 0;
		VectorNormalize(hordir);
		speed = 400;
	} //end if
	//
	EA_Move(ms->client, hordir, speed);
	VectorCopy(hordir, result.movedir);
	//Q2: up from looking down at the rocket, at where the flight goes
	VectorSubtract(reach->end, ms->origin, dir);
	Vector2Angles(dir, result.ideal_viewangles);
	result.flags |= MOVERESULT_MOVEMENTVIEW;
	//
	return result;
} //end of the function BotFinishTravel_WeaponJump
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotTravel_JumpPad(bot_movestate_t *ms, aas_reachability_t *reach)
{
	vec3_t hordir;
	bot_moveresult_t_cleared( result );

	IG_NotePadApproach(ms->client, reach->start, reach->end);	/* IG: face the landing before the launch (IG-40) */
	//first walk straight to the reachability start
	hordir[0] = reach->start[0] - ms->origin[0];
	hordir[1] = reach->start[1] - ms->origin[1];
	hordir[2] = 0;
	VectorNormalize(hordir);
	//
	BotCheckBlocked(ms, hordir, true, &result);
	//elemantary action move in direction
	EA_Move(ms->client, hordir, 400);
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotTravel_JumpPad
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotFinishTravel_JumpPad(bot_movestate_t *ms, aas_reachability_t *reach)
{
	float speed;
	vec3_t hordir;
	bot_moveresult_t_cleared( result );

	IG_NotePadFlight(ms->client, reach->end); /* IG: the pad hook (IG-13) */
	if (!BotAirControl(ms->origin, ms->velocity, reach->end, hordir, &speed))
	{
		hordir[0] = reach->end[0] - ms->origin[0];
		hordir[1] = reach->end[1] - ms->origin[1];
		hordir[2] = 0;
		VectorNormalize(hordir);
		speed = 400;
	} //end if
	BotCheckBlocked(ms, hordir, true, &result);
	//elemantary action move in direction
	EA_Move(ms->client, hordir, speed);
	VectorCopy(hordir, result.movedir);
	//
	return result;
} //end of the function BotFinishTravel_JumpPad
//===========================================================================
// time before the reachability times out
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
int BotReachabilityTime(aas_reachability_t *reach)
{
	switch(reach->traveltype & TRAVELTYPE_MASK)
	{
		case TRAVEL_WALK: return 5;
		case TRAVEL_CROUCH: return 5;
		case TRAVEL_BARRIERJUMP: return 5;
		case TRAVEL_LADDER: return 6;
		case TRAVEL_WALKOFFLEDGE: return 5;
		case TRAVEL_JUMP: return 5;
		case TRAVEL_STRAFEJUMP: return 5;	// IG: IG-47
		case TRAVEL_SWIM: return 5;
		case TRAVEL_WATERJUMP: return 5;
		case TRAVEL_TELEPORT: return 5;
		case TRAVEL_ELEVATOR: return 10;
		case TRAVEL_GRAPPLEHOOK: return 8;
		case TRAVEL_ROCKETJUMP: return 6;
		case TRAVEL_BFGJUMP: return 6;
		case TRAVEL_JUMPPAD: return 10;
		case TRAVEL_FUNCBOB: return 10;
		//Q2: the wait for a train and the ride
		case TRAVEL_FUNCTRAIN: return reach->traveltime / 100 + 10;
		default:
		{
			botimport.Print(PRT_ERROR, "travel type %d not implemented yet\n", reach->traveltype);
			return 8;
		} //end case
	} //end switch
} //end of the function BotReachabilityTime
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
bot_moveresult_t BotMoveInGoalArea(bot_movestate_t *ms, bot_goal_t *goal)
{
	bot_moveresult_t_cleared( result );
	vec3_t dir;
	float dist, speed;

#ifdef DEBUG
	//botimport.Print(PRT_MESSAGE, "%s: moving straight to goal\n", ClientName(ms->entitynum-1));
	//AAS_ClearShownDebugLines();
	//AAS_DebugLine(ms->origin, goal->origin, LINECOLOR_RED);
#endif //DEBUG
	//walk straight to the goal origin
	dir[0] = goal->origin[0] - ms->origin[0];
	dir[1] = goal->origin[1] - ms->origin[1];
	if (ms->moveflags & MFL_SWIMMING)
	{
		dir[2] = goal->origin[2] - ms->origin[2];
		result.traveltype = TRAVEL_SWIM;
	} //end if
	else
	{
		dir[2] = 0;
		result.traveltype = TRAVEL_WALK;
	} //endif
	//
	dist = VectorNormalize(dir);
	if (dist > 100) dist = 100;
	speed = 400 - (400 - 4 * dist);
	if (speed < 10) speed = 0;
	//
	BotCheckBlocked(ms, dir, true, &result);
	//elemantary action move in direction
	EA_Move(ms->client, dir, speed);
	VectorCopy(dir, result.movedir);
	//
	if (ms->moveflags & MFL_SWIMMING)
	{
		Vector2Angles(dir, result.ideal_viewangles);
		result.flags |= MOVERESULT_SWIMVIEW;
	} //end if
	//if (!debugline) debugline = botimport.DebugLineCreate();
	//botimport.DebugLineShow(debugline, ms->origin, goal->origin, LINECOLOR_BLUE);
	//
	ms->lastreachnum = 0;
	ms->lastareanum = 0;
	ms->lastgoalareanum = goal->areanum;
	VectorCopy(ms->origin, ms->lastorigin);
	//
	return result;
} //end of the function BotMoveInGoalArea
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================

/* IG-36: after a climb lets go, until it lands (IG_ClimbLand): 1 when it
 * moved the bot this think */
static int IG_ClimbLandMove(bot_movestate_t *ms, bot_moveresult_t *result)
{
	vec3_t movedir, view;
	int fire, release;

	if (!IG_ClimbLand(ms->client, ms->origin, ms->velocity, ms->viewangles, ms->viewoffset,
					  (ms->moveflags & (MFL_ONGROUND|MFL_SWIMMING|MFL_AGAINSTLADDER)) != 0,
					  (ms->moveflags & MFL_ACTIVEGRAPPLE) != 0, movedir, view, &fire, &release))
		return 0;
	if (fire) EA_Command(ms->client, cmd_grappleon->string);
	if (release) EA_Command(ms->client, cmd_grappleoff->string);
	if (VectorLength(movedir) > 0.5f)
	{
		EA_Move(ms->client, movedir, 400);
		VectorCopy(movedir, result->movedir);
	}
	VectorCopy(view, result->ideal_viewangles);
	result->flags |= MOVERESULT_MOVEMENTVIEW;
	return 1;
}

/* IG-37: the climb drill (libvar ig_drill, default 0). One bot -- the first
 * that moves while it is on -- is put at a hook-climb route's start (the game
 * places it, "igdrillpos"), climbs it, lands, and the outcome is logged
 * ("igdrill" lines); then the next try. ig_drill 1: every climb route of the
 * map, ig_drilltries tries each; 2: only the route starting nearest
 * ig_drillx/y/z (to watch one climb over and over). ig_drillaim: 0 bspc's
 * anchor, 1 IG-36's (with its steering), 2 alternate try by try (the A/B).
 * Nothing else hooks for the drilling bot meanwhile (IG_DrillSetActive). */
enum { IG_DR_PICK, IG_DR_PLACED, IG_DR_CLIMB, IG_DR_LAND, IG_DR_PAUSE, IG_DR_DONE };
static struct
{
	int client, phase, idx, tryn, reach, aim, fired, mode;
	float t0, tfire, trel;
	int *list, count, built;
} igdr = { -1 };

static void IG_DrillBuild(void)
{
	int i, best = -1, mode = (int) LibVarValue("ig_drill", "0");
	float d, bestd = 400;
	vec3_t p, v;

	free(igdr.list);
	igdr.list = calloc(aasworld.reachabilitysize + 1, sizeof(int));
	igdr.count = 0;
	igdr.built = aasworld.reachabilitysize;
	igdr.mode = mode;
	if (!igdr.list) return;
	VectorSet(p, LibVarValue("ig_drillx", "0"), LibVarValue("ig_drilly", "0"), LibVarValue("ig_drillz", "0"));
	for (i = 1; i < aasworld.reachabilitysize; i++)
	{
		if ((aasworld.reachability[i].traveltype & TRAVELTYPE_MASK) != TRAVEL_GRAPPLEHOOK) continue;
		if (mode == 2)
		{
			VectorSubtract(aasworld.reachability[i].start, p, v);
			d = VectorLength(v);
			if (d < bestd) { bestd = d; best = i; }
			continue;
		}
		/* ig_drillpart k of ig_drillparts n: every n-th route from the k-th, so a
		 * map's drill splits into runs under OSP's hour without a human */
		{
			int parts = (int) LibVarValue("ig_drillparts", "1"), part = (int) LibVarValue("ig_drillpart", "0");
			if (parts > 1 && (i % parts) != part) continue;
		}
		igdr.list[igdr.count++] = i;
	}
	if (mode == 2 && LibVarValue("ig_drillreach", "0") > 0)
		best = (int) LibVarValue("ig_drillreach", "0");   /* "r<n>": that route */
	if (mode == 2 && best > 0) igdr.list[igdr.count++] = best;
	botimport.Print(PRT_MESSAGE, "igdrill: %d climb route(s), %d tries each, map %s reachsize %d\n", igdr.count,
					(int) LibVarValue("ig_drilltries", "10"), aasworld.mapname, aasworld.reachabilitysize);
}

static void IG_DrillOutcome(bot_movestate_t *ms, const char *what)
{
	vec3_t spot, d;
	float oz, dist = -1;
	aas_reachability_t *r = &aasworld.reachability[igdr.reach];
	const char *res = what;

	if (!res)
	{
		if (!IG_ClimbAimSpot(igdr.reach, spot, &oz))
		{
			oz = aasworld.areas[r->areanum].mins[2];
			VectorCopy(aasworld.areas[r->areanum].center, spot);
		}
		VectorSubtract(spot, ms->origin, d);
		d[2] = 0;
		dist = VectorLength(d);
		res = ms->origin[2] >= oz - 8 ? "up" : "fell";
	}
	botimport.Print(PRT_MESSAGE, "igdrill reach %d try %d aim %d result %s dist %.0f fire %.2f land %.2f at %.0f %.0f %.0f start %.0f %.0f %.0f pick %d\n",
					igdr.reach, igdr.tryn, igdr.aim, res, dist,
					igdr.fired ? igdr.tfire - igdr.t0 : -1, igdr.fired ? AAS_Time() - igdr.tfire : -1,
					ms->origin[0], ms->origin[1], ms->origin[2], r->start[0], r->start[1], r->start[2],
					IG_ClimbAimPick(ms->client, igdr.reach));
	igdr.phase = IG_DR_PAUSE;
	igdr.t0 = AAS_Time();
}

/* 1: the drill moved the bot this think (BotMoveToGoal returns) */
static int IG_Drill(bot_movestate_t *ms, bot_moveresult_t *result)
{
	int mode = (int) LibVarValue("ig_drill", "0"), tries;
	aas_reachability_t *r;
	char cmd[128];
	vec3_t dir, ang;
	float now = AAS_Time();

	if (!mode)
	{
		if (igdr.client >= 0) IG_DrillSetActive(igdr.client, 0);
		igdr.client = -1;
		igdr.built = 0;
		return 0;
	}
	if (igdr.client < 0) { igdr.client = ms->client; igdr.phase = IG_DR_PICK; igdr.idx = 0; igdr.tryn = 0; igdr.built = 0; }
	if (ms->client != igdr.client) return 0;
	if (igdr.built != aasworld.reachabilitysize || igdr.mode != mode || now < igdr.t0 - 1)
	{   /* a new map, or the mode changed */
		IG_DrillBuild();
		igdr.phase = IG_DR_PICK; igdr.idx = 0; igdr.tryn = 0;
	}
	IG_DrillSetActive(ms->client, igdr.phase != IG_DR_DONE);
	tries = (int) LibVarValue("ig_drilltries", "10");
	if (tries < 1) tries = 1;
	switch (igdr.phase)
	{
	case IG_DR_DONE:
		return 0;
	case IG_DR_PICK:
		if (igdr.idx >= igdr.count)
		{
			if (mode == 2) { igdr.idx = 0; igdr.tryn = 0; }   /* one route: over and over */
			else { botimport.Print(PRT_MESSAGE, "igdrill done\n"); igdr.phase = IG_DR_DONE; return 0; }
			if (!igdr.count) { igdr.phase = IG_DR_DONE; return 0; }
		}
		igdr.reach = igdr.list[igdr.idx];
		r = &aasworld.reachability[igdr.reach];
		if ((r->traveltype & TRAVELTYPE_MASK) != TRAVEL_GRAPPLEHOOK)
		{   /* taken out meanwhile */
			igdr.idx++; igdr.tryn = 0;
			return 1;
		}
		{   /* ig_drillaim: the aims to take in turn, e.g. "0 1 2" (0 bspc, 1 frame, 2 bspc + landing) */
			int aims[8], n = 0;
			char *s = LibVarGetString("ig_drillaim");
			while (s && *s && n < 8)
			{
				while (*s == ' ') s++;
				if (*s >= '0' && *s <= '9') aims[n++] = *s - '0';
				while (*s && *s != ' ') s++;
			}
			igdr.aim = n ? aims[igdr.tryn % n] : 0;
		}
		/* aim 3: no forcing -- the bot's own choice (ig_climbaim and the map's climb table) */
		IG_ClimbAimForce(ms->client, igdr.aim == 3 ? -1 : igdr.aim);
		IG_ClimbAimClear(ms->client);
		VectorSubtract(r->end, r->start, dir);
		vectoangles(dir, ang);
		/* one argument: the command reaches the game with its first argument only */
		Com_sprintf(cmd, sizeof(cmd), "igdrillpos %d_%d_%d_%d", (int) r->start[0], (int) r->start[1], (int) r->start[2] + 2, (int) ang[YAW]);
		EA_Command(ms->client, cmd);
		if (ms->moveflags & MFL_ACTIVEGRAPPLE) EA_Command(ms->client, cmd_grappleoff->string);
		ms->moveflags &= ~(MFL_ACTIVEGRAPPLE | MFL_GRAPPLERESET);
		igdr.phase = IG_DR_PLACED;
		igdr.t0 = now;
		igdr.fired = 0;
		return 1;
	case IG_DR_PLACED:
		r = &aasworld.reachability[igdr.reach];
		VectorSubtract(r->start, ms->origin, dir);
		if (VectorLength(dir) > 32 && now - igdr.t0 < 0.5f) return 1;
		igdr.phase = IG_DR_CLIMB;
		igdr.t0 = now;
		/* fall through */
	case IG_DR_CLIMB:
		r = &aasworld.reachability[igdr.reach];
		ms->lastreachnum = igdr.reach;
		ms->reachareanum = r->areanum;
		ms->reachability_time = now + 5;
		*result = BotTravel_Grapple(ms, r);
		result->failure = false;
		if (ms->moveflags & MFL_ACTIVEGRAPPLE)
		{
			if (!igdr.fired) { igdr.fired = 1; igdr.tfire = now; }
			if (now - igdr.tfire > 5)
			{
				EA_Command(ms->client, cmd_grappleoff->string);
				ms->moveflags &= ~MFL_ACTIVEGRAPPLE;
				IG_DrillOutcome(ms, "hung");
			}
		}
		else if (igdr.fired)
		{
			igdr.phase = IG_DR_LAND;
			igdr.trel = now;
			ms->moveflags &= ~MFL_GRAPPLERESET;
		}
		else if (now - igdr.t0 > 3)
			IG_DrillOutcome(ms, "nofire");
		return 1;
	case IG_DR_LAND:
		/* the higher AI sets MFL_ONGROUND from the player state (BotSetupForMovement) */
		if (now - igdr.trel > 0.15f && (ms->moveflags & MFL_ONGROUND))
		{
			IG_ClimbLandMove(ms, result);   /* lets go of a ground hook */
			IG_DrillOutcome(ms, NULL);
			return 1;
		}
		if (now - igdr.trel > 3) { IG_DrillOutcome(ms, NULL); return 1; }
		/* in the air: IG-36's landing when that aim is on, else nothing */
		IG_ClimbLandMove(ms, result);
		return 1;
	case IG_DR_PAUSE:
		/* keep facing the way it landed (Billy: it turned to look at him) */
		VectorCopy(ms->viewangles, result->ideal_viewangles);
		result->ideal_viewangles[PITCH] = 0;
		result->flags |= MOVERESULT_MOVEMENTVIEW;
		if (now - igdr.t0 < LibVarValue("ig_drillpause", "0.3")) return 1;
		if (++igdr.tryn >= tries) { igdr.idx++; igdr.tryn = 0; }
		igdr.phase = IG_DR_PICK;
		return 1;
	}
	return 0;
}

/* IG-42 ig_padbounce (default 0): an airborne bot with no reachability to
 * finish gives no input (stock), which is right for a fall it already planned.
 * Dropped onto a pad that throws it straight up (q2rdm11, -880 973) it lands
 * back on the pad every time and bounces forever, never on the ground long
 * enough to pick a route. After 1 s in the air with under 50 u/s across,
 * steer along the route from where it is, so the next launch carries it off. */
static float ig_airsince[MAX_CLIENTS], ig_airlast[MAX_CLIENTS];
static void IG_AirNoRoute(bot_movestate_t *ms, bot_goal_t *goal, int travelflags, bot_moveresult_t *result)
{
	int c = ms->client, area, reachnum;
	aas_reachability_t reach;
	vec3_t dir;
	float now = AAS_Time();

	if (c < 0 || c >= MAX_CLIENTS || !LibVarValue("ig_padbounce", "0")) return;
	if (ig_airlast[c] < now - 0.3f || ig_airlast[c] > now) ig_airsince[c] = now;
	ig_airlast[c] = now;
	if (now - ig_airsince[c] < 1.0f || ms->velocity[0] * ms->velocity[0] + ms->velocity[1] * ms->velocity[1] > 50 * 50)
		return;
	area = AAS_PointAreaNum(ms->origin);
	if (!area) area = ms->areanum;
	reachnum = area ? BotGetReachabilityToGoal(ms->origin, area, ms->lastgoalareanum, ms->lastareanum,
				ms->avoidreach, ms->avoidreachtimes, ms->avoidreachtries, goal, travelflags,
				ms->avoidspots, ms->numavoidspots, NULL) : 0;
	if (reachnum) {
		AAS_ReachabilityFromNum(reachnum, &reach);
		VectorSubtract(reach.start, ms->origin, dir);
		dir[2] = 0;
		if (VectorLength(dir) < 16) { VectorSubtract(reach.end, ms->origin, dir); dir[2] = 0; }
	} else {
		VectorSubtract(goal->origin, ms->origin, dir);
		dir[2] = 0;
	}
	if (VectorNormalize(dir) < 0.1f) return;
	EA_Move(c, dir, 400);
	VectorCopy(dir, result->movedir);
	if (now - ig_airsince[c] < 1.06f)
		botimport.Print(PRT_MESSAGE, "ig: padbounce %d area %d reach %d at %.0f %.0f %.0f\n", c, area, reachnum,
				ms->origin[0], ms->origin[1], ms->origin[2]);
}

/* IG-43 pad drill (libvar ig_paddrill 1, a testing aid like IG-37's): the
* first bot, over and over, is put 48 units short of one of the pad routes
 * IG_PadReachAtLoad added (in turn), with that route's landing floor as its
 * goal; "ok" when it stands on that floor's level within 6 s. The planner's
 * pad top takes the same goal (IG_PadDrillGoal). */
static struct { int client, idx, phase, reach; float t0; int padtop, padin, launched, landed, forcereach, via; } igpd = { -1 };
static bot_goal_t igpd_goal;

bot_goal_t *IG_PadDrillGoal(int client)
{
	return (igpd.client == client && igpd.phase == 2) ? &igpd_goal : NULL;
}

void IG_PadDrillNoteTop(int client)
{
	if (igpd.client == client) igpd.padtop = 1;
}

/* the forced route's pad, while it is still ahead (for IG_PadAhead) */
int IG_PadDrillPad(int client, vec3_t pad)
{
	if (igpd.client != client || igpd.phase != 2 || igpd.forcereach <= 0 || igpd.launched) return 0;
	VectorCopy(aasworld.reachability[igpd.forcereach].start, pad);
	return 1;
}

void IG_PadDrillNoteIn(int client)
{
	if (igpd.client == client) igpd.padin = 1;
}

int IG_FastJumpTfl(int client, const vec3_t vel);	// IG: be_ig_jump.c, IG-47
/* IG-47: a momentum jump (TRAVEL_STRAFEJUMP). The stock running jump backs a
 * bot up for a run-up; this keeps its speed: run along the jump's line (to its
 * start first when well off it) and hop where the floor ahead ends. */
static bot_moveresult_t IG_TravelFastJump(bot_movestate_t *ms, aas_reachability_t *reach, int inair)
{
	bot_moveresult_t result;
	vec3_t dir, tostart, ahead, down, mv;
	float spd, along;
	aas_trace_t tr;

	BotClearMoveResult(&result);
	VectorSubtract(reach->end, reach->start, dir); dir[2] = 0;
	if (VectorNormalize(dir) < 1) VectorSet(dir, 1, 0, 0);
	spd = sqrt(ms->velocity[0] * ms->velocity[0] + ms->velocity[1] * ms->velocity[1]);
	{	/* the log: each momentum jump a bot starts (ig_fastjumplog) */
		static int lastreach[MAX_CLIENTS]; static float lasttime[MAX_CLIENTS];
		int rn = ms->lastreachnum;
		if (ms->client >= 0 && ms->client < MAX_CLIENTS && inair && LibVarValue("ig_fastjumplog", "0") &&
			(rn != lastreach[ms->client] || AAS_Time() - lasttime[ms->client] > 3)) {
			lastreach[ms->client] = rn; lasttime[ms->client] = AAS_Time();
			botimport.Print(PRT_MESSAGE, "ig: fastjump %d reach %d to area %d speed %.0f at %.0f %.0f %.0f from %.0f %.0f %.0f to %.0f %.0f %.0f\n", ms->client, rn, reach->areanum, spd, ms->origin[0], ms->origin[1], ms->origin[2],
				reach->start[0], reach->start[1], reach->start[2], reach->end[0], reach->end[1], reach->end[2]);
		}
	}
	if (inair) {
		VectorSubtract(reach->end, ms->origin, mv); mv[2] = 0;
		if (VectorNormalize(mv) < 1) VectorCopy(dir, mv);
		EA_Move(ms->client, mv, 400);
		VectorCopy(mv, result.movedir);
		return result;
	}
	VectorSubtract(reach->start, ms->origin, tostart); tostart[2] = 0;
	along = DotProduct(tostart, dir);
	VectorMA(tostart, -along, dir, mv);			/* off the line */
	if (VectorLength(mv) > 48 && along > 0) { VectorCopy(tostart, mv); VectorNormalize(mv); }
	else VectorCopy(dir, mv);
	EA_Move(ms->client, mv, 400);
	/* the floor a frame and a half ahead: none there, jump now */
	VectorMA(ms->origin, spd * 0.15f + 16, mv, ahead);
	VectorCopy(ahead, down); down[2] -= 48;
	tr = AAS_TraceClientBBox(ahead, down, PRESENCE_NORMAL, ms->entitynum);
	if (tr.fraction >= 1 && !tr.startsolid) EA_Jump(ms->client);
	VectorCopy(mv, result.movedir);
	return result;
}
static int IG_PadDrill(bot_movestate_t *ms, bot_moveresult_t *result)
{
	int list[64], n;
	float now = AAS_Time();
	aas_reachability_t *r;
	vec3_t dir, ang, at;
	char cmd[128];

	if (!LibVarValue("ig_paddrill", "0")) { igpd.client = -1; return 0; }
	if (igpd.client < 0) { igpd.client = ms->client; igpd.idx = 0; igpd.phase = 0; }
	if (igpd.client != ms->client) return 0;
	n = IG_PadReachList(list, 64);
	{	/* ig_paddrillmin: only the routes landing this far across (the hook's) */
		float min = LibVarValue("ig_paddrillmin", "0");
		int i, m = 0;

		for (i = 0; i < n; i++) {
			aas_reachability_t *q = &aasworld.reachability[list[i]];
			float dx = q->end[0] - q->start[0], dy = q->end[1] - q->start[1];

			if (dx * dx + dy * dy >= min * min) list[m++] = list[i];
		}
		n = m;
	}
	if (!n && !LibVarGetString("ig_paddrillstart")[0]) return 0;
	/* ig_paddrillstart "x_y_z_yaw" + ig_paddrillgoal "x_y_z": one route, start to
	 * goal, as a player would run it (Billy's q2rdm11 pad route) */
	{
		char *st = LibVarGetString("ig_paddrillstart"), *gs = LibVarGetString("ig_paddrillgoal");
		float sx, sy, sz, syaw, gx, gy, gz;

		if (st && gs && sscanf(st, "%f_%f_%f_%f", &sx, &sy, &sz, &syaw) == 4 && sscanf(gs, "%f_%f_%f", &gx, &gy, &gz) == 3) {
			vec3_t g;

			switch (igpd.phase) {
			case 0:
				Com_sprintf(cmd, sizeof(cmd), "igdrillpos %d_%d_%d_%d", (int) sx, (int) sy, (int) sz, (int) syaw);
				EA_Command(ms->client, cmd);
				Com_Memset(&igpd_goal, 0, sizeof(igpd_goal));
				VectorSet(g, gx, gy, gz);
				VectorCopy(g, igpd_goal.origin);
				{	/* a point on the floor can sit on an area's edge: look a little up */
					int k;

					for (k = 0; k < 6 && !(igpd_goal.areanum = AAS_PointAreaNum(g)); k++) g[2] += 8;
					if (!igpd_goal.areanum) botimport.Print(PRT_MESSAGE, "igpaddrill: no area at the goal\n");
				}
				VectorSet(igpd_goal.mins, -8, -8, -8);
				VectorSet(igpd_goal.maxs, 8, 8, 8);
				igpd.phase = 1; igpd.t0 = now; igpd.padtop = 0; igpd.padin = 0; igpd.launched = 0; igpd.landed = 0; igpd.via = 0;
				{	/* the routing's own estimate, direct and through ig_paddrillreach (1/100 s) */
					vec3_t sp;
					int sa, fr = (int) LibVarValue("ig_paddrillreach", "0"), td, t1 = -1, t2 = -1;

					VectorSet(sp, sx, sy, sz + 8);
					sa = AAS_PointAreaNum(sp);
					td = sa ? AAS_AreaTravelTimeToGoalArea(sa, sp, igpd_goal.areanum, TFL_DEFAULT | TFL_GRAPPLEHOOK) : -1;
					if (sa && fr > 0 && fr < aasworld.reachabilitysize) {
						aas_reachability_t *rr = &aasworld.reachability[fr];
						t1 = AAS_AreaTravelTimeToGoalArea(sa, sp, rr->areanum, TFL_DEFAULT | TFL_GRAPPLEHOOK);
						t2 = AAS_AreaTravelTimeToGoalArea(rr->edgenum ? AAS_PointAreaNum(rr->end) : AAS_PointAreaNum(rr->end), rr->end, igpd_goal.areanum, TFL_DEFAULT | TFL_GRAPPLEHOOK);
						botimport.Print(PRT_MESSAGE, "igpaddrill predict direct %d to-reach %d reach %d after %d\n", td, t1, rr->traveltime, t2);
						{	/* the route steps, direct and to the pad */
							int pass;
							for (pass = 0; pass < 3; pass++) {
								int a = pass < 2 ? sa : AAS_PointAreaNum(rr->end), goal = pass == 1 ? rr->areanum : igpd_goal.areanum, k, tt, rn;
								vec3_t o;
								VectorCopy(pass < 2 ? sp : rr->end, o);
								for (k = 0; k < 40 && a && a != goal; k++) {
									if (!AAS_AreaRouteToGoalArea(a, o, goal, TFL_DEFAULT | TFL_GRAPPLEHOOK, &tt, &rn) || !rn) break;
									botimport.Print(PRT_MESSAGE, "igroute %s %d area %d reach %d type %d time %d left %d end %.0f %.0f %.0f\n", pass == 0 ? "direct" : pass == 1 ? "topad" : "after", k, a,
										rn, aasworld.reachability[rn].traveltype & TRAVELTYPE_MASK, aasworld.reachability[rn].traveltime, tt,
										aasworld.reachability[rn].end[0], aasworld.reachability[rn].end[1], aasworld.reachability[rn].end[2]);
									VectorCopy(aasworld.reachability[rn].end, o);
									a = aasworld.reachability[rn].areanum;
								}
							}
						}
					}
					else botimport.Print(PRT_MESSAGE, "igpaddrill predict direct %d\n", td);
				}
				return 1;
			case 1:
				if (now - igpd.t0 < 0.5f) return 1;
				igpd.phase = 2; igpd.t0 = now;
				return 2;
			case 2:
				VectorSet(g, gx, gy, gz);
				VectorSubtract(g, ms->origin, dir);
				dir[2] = 0;
				if (ms->velocity[2] > 500) igpd.launched = 1;
				{	/* every waypoint passed first */
					char *vs2 = LibVarGetString("ig_paddrillvia"), *q;
					int nvia = 0;
					if (vs2 && *vs2) for (nvia = 1, q = vs2; (q = strpbrk(q, ",+")); q++) nvia++;
					if (igpd.via < nvia) VectorSet(dir, 9999, 0, 0);
				}
				/* within ig_paddrillradius (150) across and 64 up or down: 24 is touching an item */
				if (VectorLength(dir) < LibVarValue("ig_paddrillradius", "150") && fabs(ms->origin[2] - gz) < 64) {
					botimport.Print(PRT_MESSAGE, "igpaddrill route ok time %.2f padin %d pad %d padtop %d\n", now - igpd.t0, igpd.padin, igpd.launched, igpd.padtop);
					igpd.phase = 3; igpd.t0 = now;
					return 1;
				}
				if (now - igpd.t0 > LibVarValue("ig_paddrilltime", "12")) {	/* a long route (flag to flag): more */
					botimport.Print(PRT_MESSAGE, "igpaddrill route fail padin %d pad %d padtop %d at %.0f %.0f %.0f\n", igpd.padin, igpd.launched, igpd.padtop, ms->origin[0], ms->origin[1], ms->origin[2]);
					igpd.phase = 3; igpd.t0 = now;
					return 1;
				}
				/* ig_paddrillvia "x_y_z[+x_y_z...]" (or ","): through there first, in turn (the
				 * routing alone takes q2rdm11's teleporter, not Billy's walkway: it
				 * prices running; q2ctf1's flag-to-flag water route, 2026-11-29) */
				{
					char *vs = LibVarGetString("ig_paddrillvia"), *vp;
					float vx, vy, vz2;
					int vi;

					for (vp = vs, vi = 0; vp && vi < igpd.via; vi++) { vp = strpbrk(vp, ",+"); if (vp) vp++; }	/* the next one not yet passed */
					if (vp && *vp && sscanf(vp, "%f_%f_%f", &vx, &vy, &vz2) == 3) {
						vec3_t v, dv;
						int k;

						VectorSet(v, vx, vy, vz2);
						VectorSubtract(v, ms->origin, dv);
						dv[2] = 0;
						if (VectorLength(dv) < LibVarValue("ig_paddrillviarange", "200") && fabs(ms->origin[2] - vz2) < 64) {
							igpd.via++;
							botimport.Print(PRT_MESSAGE, "igpaddrill via %d at %.2f\n", igpd.via, now - igpd.t0);
							for (vp = vs, vi = 0; vp && vi < igpd.via; vi++) { vp = strpbrk(vp, ",+"); if (vp) vp++; }
							if (vp && *vp && sscanf(vp, "%f_%f_%f", &vx, &vy, &vz2) == 3) {	/* on to the next */
								VectorSet(v, vx, vy, vz2);
								Com_Memset(&igpd_goal, 0, sizeof(igpd_goal));
								for (k = 0; k < 6 && !(igpd_goal.areanum = AAS_PointAreaNum(v)); k++) v[2] += 8;
								VectorCopy(v, igpd_goal.origin);
								VectorSet(igpd_goal.mins, -8, -8, -8);
								VectorSet(igpd_goal.maxs, 8, 8, 8);
							} else {
								VectorCopy(g, v);	/* all passed: on to the goal */
								Com_Memset(&igpd_goal, 0, sizeof(igpd_goal));
								for (k = 0; k < 6 && !(igpd_goal.areanum = AAS_PointAreaNum(v)); k++) v[2] += 8;
								VectorCopy(v, igpd_goal.origin);
								VectorSet(igpd_goal.mins, -8, -8, -8);
								VectorSet(igpd_goal.maxs, 8, 8, 8);
							}
						} else {
							Com_Memset(&igpd_goal, 0, sizeof(igpd_goal));
							for (k = 0; k < 6 && !(igpd_goal.areanum = AAS_PointAreaNum(v)); k++) v[2] += 8;
							VectorCopy(v, igpd_goal.origin);
							VectorSet(igpd_goal.mins, -8, -8, -8);
							VectorSet(igpd_goal.maxs, 8, 8, 8);
						}
					}
				}
				if (LibVarValue("ig_paddrilldebug", "0")) {	/* every 2 s: the via, the goal, the routing from here */
					static float lastdbg;
					if (now - lastdbg > 2 || now < lastdbg) {
						int ar = AAS_PointAreaNum(ms->origin);
						lastdbg = now;
						botimport.Print(PRT_MESSAGE, "igpddbg via %d vias '%s' goal area %d at area %d tt default %d +grapple %d\n", igpd.via, LibVarGetString("ig_paddrillvia"), igpd_goal.areanum, ar,
							ar ? AAS_AreaTravelTimeToGoalArea(ar, ms->origin, igpd_goal.areanum, TFL_DEFAULT) : -1,
							ar ? AAS_AreaTravelTimeToGoalArea(ar, ms->origin, igpd_goal.areanum, TFL_DEFAULT | TFL_GRAPPLEHOOK) : -1);
					}
				}
				/* ig_paddrillreach: that pad route first (walked, hooked into, flown) */
				igpd.forcereach = (int) LibVarValue("ig_paddrillreach", "0");
				if (igpd.forcereach > 0 && igpd.forcereach < aasworld.reachabilitysize && !igpd.landed) {
					aas_reachability_t *fr = &aasworld.reachability[igpd.forcereach];

					ms->lastreachnum = igpd.forcereach;
					ms->reachareanum = fr->areanum;
					ms->reachability_time = now + 5;
					if (!igpd.launched) {
						*result = BotTravel_JumpPad(ms, fr);
						result->traveltype = TRAVEL_WALK;	/* so the pad hook (IG_PadApproach) may run */
						return 3;
					}
					if (!(ms->moveflags & MFL_ONGROUND)) {
						IG_NotePadFlight(ms->client, fr->end);
						*result = BotFinishTravel_JumpPad(ms, fr);
						return 3;
					}
					igpd.landed = 1;
				}
				return 2;
			default:
				if (now - igpd.t0 < 0.5f) return 1;
				igpd.phase = 0;
				return 1;
			}
		}
	}
	switch (igpd.phase) {
	case 0:		/* place */
		igpd.reach = list[igpd.idx++ % n];
		r = &aasworld.reachability[igpd.reach];
		VectorSubtract(r->end, r->start, dir);
		dir[2] = 0;
		VectorNormalize(dir);
		VectorMA(r->start, -48, dir, at);
		vectoangles(dir, ang);
		Com_sprintf(cmd, sizeof(cmd), "igdrillpos %d_%d_%d_%d", (int) at[0], (int) at[1], (int) r->start[2] + 8, (int) ang[YAW]);
		EA_Command(ms->client, cmd);
		Com_Memset(&igpd_goal, 0, sizeof(igpd_goal));
		VectorCopy(r->end, igpd_goal.origin);
		igpd_goal.areanum = r->areanum;
		VectorSet(igpd_goal.mins, -8, -8, -8);
		VectorSet(igpd_goal.maxs, 8, 8, 8);
		igpd.phase = 1; igpd.t0 = now; igpd.padtop = 0;
		return 1;
	case 1:		/* settle */
		if (now - igpd.t0 < 0.4f) return 1;
		igpd.phase = 2; igpd.t0 = now;
		return 2;
	case 2:		/* go */
		r = &aasworld.reachability[igpd.reach];
		if ((ms->moveflags & MFL_ONGROUND) && ms->origin[2] > r->end[2] - 40 && now - igpd.t0 > 0.5f) {
			VectorSubtract(r->end, ms->origin, dir);
			botimport.Print(PRT_MESSAGE, "igpaddrill reach %d ok time %.2f padtop %d left %.0f\n", igpd.reach, now - igpd.t0, igpd.padtop, VectorLength(dir));
			igpd.phase = 3; igpd.t0 = now;
			return 1;
		}
		/* ig_paddrillforce: the pad route itself, walked onto the pad as the
		 * stock pad travel does, then its flight (BotFinishTravel_JumpPad) */
		if (LibVarValue("ig_paddrillforce", "0") && now - igpd.t0 < 6) {
			ms->lastreachnum = igpd.reach;
			ms->reachareanum = r->areanum;
			ms->reachability_time = now + 5;
			if (ms->moveflags & MFL_ONGROUND) { *result = BotTravel_JumpPad(ms, r); return 1; }
			IG_NotePadFlight(ms->client, r->end);
			*result = BotFinishTravel_JumpPad(ms, r);
			return 3;	/* the planner's pad top may still take over (IG_Slingshot) */
		}
		if (now - igpd.t0 > 6) {
			botimport.Print(PRT_MESSAGE, "igpaddrill reach %d fail padtop %d at %.0f %.0f %.0f\n", igpd.reach, igpd.padtop, ms->origin[0], ms->origin[1], ms->origin[2]);
			igpd.phase = 3; igpd.t0 = now;
			return 1;
		}
		return 2;
	case 3:		/* pause */
		if (now - igpd.t0 < 0.3f) return 1;
		igpd.phase = 0;
		return 1;
	}
	return 0;
}

static int ig_lasttravel[MAX_CLIENTS];	// IG: ig_chasebrain, IG_LastTravel
void BotMoveToGoal(bot_moveresult_t *result, int movestate, bot_goal_t *goal, int travelflags)
{
	int reachnum, lastreachnum, foundjumppad, ent, resultflags, ontrain = false;
	aas_reachability_t reach, lastreach;
	bot_movestate_t *ms;
	//vec3_t mins, maxs, up = {0, 0, 1};
	//bsp_trace_t trace;
	//static int debugline;


	BotClearMoveResult(result);
	//
	ms = BotMoveStateFromHandle(movestate);
	if (!ms) return;
	travelflags |= IG_FastJumpTfl(ms->client, ms->velocity);	// IG: IG-47, momentum jumps when fast
	//reset the grapple before testing if the bot has a valid goal
	//because the bot could lose all its goals when stuck to a wall
	BotResetGrapple(ms);
	if (IG_HookDetect() && IG_Drill(ms, result)) return; /* IG: IG-37, the climb drill */
	if (IG_HookDetect()) { int pd = IG_PadDrill(ms, result); if (pd == 1 || pd == 3) return; if (pd == 2) goal = &igpd_goal; } /* IG: IG-43, the pad drill */
	//
	if (!goal)
	{
#ifdef DEBUG
		botimport.Print(PRT_MESSAGE, "client %d: movetogoal -> no goal\n", ms->client);
#endif //DEBUG
		result->failure = true;
		return;
	} //end if
	//botimport.Print(PRT_MESSAGE, "numavoidreach = %d\n", ms->numavoidreach);
	//remove some of the move flags
	ms->moveflags &= ~(MFL_SWIMMING|MFL_AGAINSTLADDER);
	//set some of the move flags
	//NOTE: the MFL_ONGROUND flag is also set in the higher AI
	if (AAS_OnGround(ms->origin, ms->presencetype, ms->entitynum)) ms->moveflags |= MFL_ONGROUND;
	//
	if (ms->moveflags & MFL_ONGROUND)
	{
		int modeltype, modelnum;

		ent = BotOnTopOfEntity(ms);

		if (ent != -1)
		{
			modelnum = AAS_EntityModelindex(ent);
			if (modelnum >= 0 && modelnum < MAX_MODELS)
			{
				modeltype = modeltypes[modelnum];
				/* IG: ig_funcwall 1 -- a func_wall stood on is the map, like a
				 * func_static. Q2 maps build fixed scenery from func_wall (q2rdm11's
				 * item pads: 66x66 plates 6 units high); Q3 knew no func_wall, called
				 * the bot "on top of an obstacle", and BotAIBlocked walked it about at
				 * random: bots circled every pad they stepped on. */
				if (!modeltype && ig_modelwall[modelnum] && LibVarValue("ig_funcwall", "0"))
					modeltype = MODELTYPE_FUNC_STATIC;

				/* IG (ig_shafthook, with ig_botnav): a plat resting at the bottom of its shaft is the
				 * floor down there, not a ride: the route picks the ride, the hook up the shaft
				 * (be_ig_jump.c) or the walk on -- stock Q3 put the bot on the ride whatever it chose */
				if ((modeltype == MODELTYPE_FUNC_PLAT || modeltype == MODELTYPE_FUNC_PLAT2) && LibVarValue("ig_shafthook", "0"))
				{
					int rn = AAS_NextModelReachability(0, modelnum);
					if (rn)
					{
						AAS_ReachabilityFromNum(rn, &reach);
						/* (resting at the bottom only: one that has started up is ridden -- stepped off,
						 * a bot waited for it to come back down, stepped on again, round and round) */
						if (ms->origin[2] < reach.end[2] - 64 && MoverDown(&reach) && (!ms->lastreachnum ||
							(AAS_ReachabilityFromNum(ms->lastreachnum, &reach), (reach.traveltype & TRAVELTYPE_MASK) != TRAVEL_ELEVATOR)))
							modeltype = MODELTYPE_FUNC_STATIC;
					} //end if
				} //end if
				if (modeltype == MODELTYPE_FUNC_PLAT || modeltype == MODELTYPE_FUNC_PLAT2)
				{
					AAS_ReachabilityFromNum(ms->lastreachnum, &reach);
					//if the bot is Not using the elevator
					if ((reach.traveltype & TRAVELTYPE_MASK) != TRAVEL_ELEVATOR ||
						//NOTE: the face number is the plat model number
						(reach.facenum & 0x0000FFFF) != modelnum)
					{
						reachnum = AAS_NextModelReachability(0, modelnum);
						if (reachnum)
						{
							//botimport.Print(PRT_MESSAGE, "client %d: accidentally ended up on func_plat\n", ms->client);
							AAS_ReachabilityFromNum(reachnum, &reach);
							ms->lastreachnum = reachnum;
							ms->reachability_time = AAS_Time() + BotReachabilityTime(&reach);
						} //end if
						else
						{
							if (botDeveloper)
							{
								botimport.Print(PRT_MESSAGE, "client %d: on func_plat without reachability\n", ms->client);
							} //end if
							result->blocked = true;
							result->blockentity = ent;
							result->flags |= MOVERESULT_ONTOPOFOBSTACLE;
							return;
						} //end else
					} //end if
					result->flags |= MOVERESULT_ONTOPOF_ELEVATOR;
				} //end if
				else if (modeltype == MODELTYPE_FUNC_BOB)
				{
					AAS_ReachabilityFromNum(ms->lastreachnum, &reach);
					//if the bot is Not using the func bobbing
					if ((reach.traveltype & TRAVELTYPE_MASK) != TRAVEL_FUNCBOB ||
						//NOTE: the face number is the func_bobbing model number
						(reach.facenum & 0x0000FFFF) != modelnum)
					{
						reachnum = AAS_NextModelReachability(0, modelnum);
						if (reachnum)
						{
							//botimport.Print(PRT_MESSAGE, "client %d: accidentally ended up on func_bobbing\n", ms->client);
							AAS_ReachabilityFromNum(reachnum, &reach);
							ms->lastreachnum = reachnum;
							ms->reachability_time = AAS_Time() + BotReachabilityTime(&reach);
						} //end if
						else
						{
							if (botDeveloper)
							{
								botimport.Print(PRT_MESSAGE, "client %d: on func_bobbing without reachability\n", ms->client);
							} //end if
							result->blocked = true;
							result->blockentity = ent;
							result->flags |= MOVERESULT_ONTOPOFOBSTACLE;
							return;
						} //end else
					} //end if
					result->flags |= MOVERESULT_ONTOPOF_FUNCBOB;
				} //end if
				else if (modeltype == MODELTYPE_FUNC_TRAIN && BotRidingTrain(ms, modelnum))
				{
					//Q2: on the train of the ride
					ontrain = true;
				} //end else if
				else if (modeltype == MODELTYPE_FUNC_STATIC || modeltype == MODELTYPE_FUNC_DOOR)
				{
					// check if ontop of a door bridge ?
					ms->areanum = BotFuzzyPointReachabilityArea(ms->origin);
					// if not in a reachability area
					if (!AAS_AreaReachability(ms->areanum))
					{
						result->blocked = true;
						result->blockentity = ent;
						result->flags |= MOVERESULT_ONTOPOFOBSTACLE;
						return;
					} //end if
				} //end else if
				else
				{
					result->blocked = true;
					result->blockentity = ent;
					result->flags |= MOVERESULT_ONTOPOFOBSTACLE;
					return;
				} //end else
			} //end if
		} //end if
	} //end if
	//Q2: on the train of a ride also with a ceiling as low as the rider's
	//head, where BotOnTopOfEntity's trace starts in solid
	if (!ontrain)
	{
		ent = BotStandingOn(ms);
		if (ent > 0 && AAS_EntityModelindex(ent) > 0 && AAS_EntityModelindex(ent) < MAX_MODELS &&
			modeltypes[AAS_EntityModelindex(ent)] == MODELTYPE_FUNC_TRAIN &&
			BotRidingTrain(ms, AAS_EntityModelindex(ent))) ontrain = true;
	} //end if
	//if swimming
	if (AAS_Swimming(ms->origin)) ms->moveflags |= MFL_SWIMMING;
	//if against a ladder
	if (AAS_AgainstLadder(ms->origin)) ms->moveflags |= MFL_AGAINSTLADDER;
	//IG: IG-6. Q3's pull keeps a player airborne (PMF_GRAPPLE_PULL); an OSP pull can
	//drag the bot along the ground, and the on-ground arm then re-routes from the
	//new area and drops the hook. While its hook is out, it travels as if in the air.
	if (IG_HookDetect() && (ms->moveflags & MFL_ACTIVEGRAPPLE)) ms->moveflags &= ~MFL_ONGROUND; /* IG: */
	//IG: IG-36, after a climb lets go: to the middle of the landing (air strafe / grapple down)
	if (IG_HookDetect() && IG_ClimbLandMove(ms, result)) return;
	//if the bot is on the ground, swimming or against a ladder
	if (ms->moveflags & (MFL_ONGROUND|MFL_SWIMMING|MFL_AGAINSTLADDER))
	{
		//botimport.Print(PRT_MESSAGE, "%s: onground, swimming or against ladder\n", ClientName(ms->entitynum-1));
		//
		AAS_ReachabilityFromNum(ms->lastreachnum, &lastreach);
		//reachability area the bot is in
		//ms->areanum = BotReachabilityArea(ms->origin, ((lastreach.traveltype & TRAVELTYPE_MASK) != TRAVEL_ELEVATOR));
		ms->areanum = BotFuzzyPointReachabilityArea(ms->origin);
		//
		if ( !ms->areanum )
		{
			result->failure = true;
			result->blocked = true;
			result->blockentity = 0;
			result->type = RESULTTYPE_INSOLIDAREA;
			return;
		} //end if
		//if the bot is in the goal area
		if (ms->areanum == goal->areanum)
		{
			*result = BotMoveInGoalArea(ms, goal);
			return;
		} //end if
		//assume we can use the reachability from the last frame
		reachnum = ms->lastreachnum;
		//if there is a last reachability
		if (reachnum)
		{
			AAS_ReachabilityFromNum(reachnum, &reach);
			//check if the reachability is still valid
			if (!(AAS_TravelFlagForType(reach.traveltype) & travelflags))
			{
				reachnum = 0;
			} //end if
			//special grapple hook case
			else if ((reach.traveltype & TRAVELTYPE_MASK) == TRAVEL_GRAPPLEHOOK)
			{
				if (ms->reachability_time < AAS_Time() ||
					(ms->moveflags & MFL_GRAPPLERESET))
				{
					reachnum = 0;
				} //end if
			} //end if
			//special elevator case
			else if ((reach.traveltype & TRAVELTYPE_MASK) == TRAVEL_ELEVATOR ||
				(reach.traveltype & TRAVELTYPE_MASK) == TRAVEL_FUNCBOB ||
				(reach.traveltype & TRAVELTYPE_MASK) == TRAVEL_FUNCTRAIN)
			{
				if ((result->flags & MOVERESULT_ONTOPOF_ELEVATOR) ||
					(result->flags & MOVERESULT_ONTOPOF_FUNCBOB))
				{
					ms->reachability_time = AAS_Time() + 5;
				} //end if
				//if the bot was going for an elevator and reached the reachability area
				if (ms->areanum == reach.areanum ||
					ms->reachability_time < AAS_Time())
				{
					reachnum = 0;
				} //end if
				//Q2: a ride is off once the bot got off the train, or when it is
				//away from where it gets on and not running onto a train (it
				//fell, or missed the train)
				if ((reach.traveltype & TRAVELTYPE_MASK) == TRAVEL_FUNCTRAIN && !ontrain &&
					(ms->trainreach == reachnum ||
					(ms->jumpreach != reachnum && ms->areanum != ms->reachareanum &&
						Distance(ms->origin, reach.start) > 64)))
				{
					reachnum = 0;
				} //end if
			} //end if
			else
			{
#ifdef DEBUG
				if (botDeveloper)
				{
					if (ms->reachability_time < AAS_Time())
					{
						botimport.Print(PRT_MESSAGE, "client %d: reachability timeout in ", ms->client);
						AAS_PrintTravelType(reach.traveltype & TRAVELTYPE_MASK);
						botimport.Print(PRT_MESSAGE, "\n");
					} //end if
					/*
					if (ms->lastareanum != ms->areanum)
					{
						botimport.Print(PRT_MESSAGE, "changed from area %d to %d\n", ms->lastareanum, ms->areanum);
					} //end if*/
				} //end if
#endif //DEBUG
				//if the goal area changed or the reachability timed out
				//or the area changed
				if (ms->lastgoalareanum != goal->areanum ||
						ms->reachability_time < AAS_Time() ||
						ms->lastareanum != ms->areanum)
				{
					reachnum = 0;
					//botimport.Print(PRT_MESSAGE, "area change or timeout\n");
				} //end else if
			} //end else
		} //end if
		resultflags = 0;
		//if the bot needs a new reachability
		if (!reachnum)
		{
			//if the area has no reachability links
			if (!AAS_AreaReachability(ms->areanum))
			{
#ifdef DEBUG
				if (botDeveloper)
				{
					botimport.Print(PRT_MESSAGE, "area %d no reachability\n", ms->areanum);
				} //end if
#endif //DEBUG
			} //end if
			//get a new reachability leading towards the goal
			reachnum = BotGetReachabilityToGoal(ms->origin, ms->areanum,
								ms->lastgoalareanum, ms->lastareanum,
											ms->avoidreach, ms->avoidreachtimes, ms->avoidreachtries,
														goal, travelflags,
																ms->avoidspots, ms->numavoidspots, &resultflags);
			//the area number the reachability starts in
			ms->reachareanum = ms->areanum;
			//reset some state variables
			ms->jumpreach = 0;						//for TRAVEL_JUMP
			ms->trainreach = 0;						//for TRAVEL_FUNCTRAIN
			ms->moveflags &= ~MFL_GRAPPLERESET;	//for TRAVEL_GRAPPLEHOOK
			//if there is a reachability to the goal
			if (reachnum)
			{
				AAS_ReachabilityFromNum(reachnum, &reach);
				//set a timeout for this reachability
				ms->reachability_time = AAS_Time() + BotReachabilityTime(&reach);
				//
#ifdef AVOIDREACH
				//add the reachability to the reachabilities to avoid for a while
				BotAddToAvoidReach(ms, reachnum, AVOIDREACH_TIME);
#endif //AVOIDREACH
			} //end if
#ifdef DEBUG
			
			else if (botDeveloper)
			{
				botimport.Print(PRT_MESSAGE, "goal not reachable\n");
				Com_Memset(&reach, 0, sizeof(aas_reachability_t)); //make compiler happy
			} //end else
			if (botDeveloper)
			{
				//if still going for the same goal
				if (ms->lastgoalareanum == goal->areanum)
				{
					if (ms->lastareanum == reach.areanum)
					{
						botimport.Print(PRT_MESSAGE, "same goal, going back to previous area\n");
					} //end if
				} //end if
			} //end if
#endif //DEBUG
		} //end else
		//
		ms->lastreachnum = reachnum;
		ms->lastgoalareanum = goal->areanum;
		ms->lastareanum = ms->areanum;
		//if the bot has a reachability
		if (reachnum)
		{
			//get the reachability from the number
			/* IG (ig_shafthook): a hook up a shaft its raised plat closes -- the ride, which calls it down */
			{
				int ride = IG_ShaftHookBlocked(reachnum, ms->origin, ms->client);
				if (ride) { reachnum = ride; ms->lastreachnum = ride; }
			}
			AAS_ReachabilityFromNum(reachnum, &reach);
			result->traveltype = reach.traveltype;
			//
#ifdef DEBUG_AI_MOVE
			AAS_ClearShownDebugLines();
			AAS_PrintTravelType(reach.traveltype & TRAVELTYPE_MASK);
			AAS_ShowReachability(&reach);
#endif //DEBUG_AI_MOVE
			//
#ifdef DEBUG
			//botimport.Print(PRT_MESSAGE, "client %d: ", ms->client);
			//AAS_PrintTravelType(reach.traveltype);
			//botimport.Print(PRT_MESSAGE, "\n");
#endif //DEBUG
			switch(reach.traveltype & TRAVELTYPE_MASK)
			{
				case TRAVEL_WALK: *result = BotTravel_Walk(ms, &reach); break;
				case TRAVEL_CROUCH: *result = BotTravel_Crouch(ms, &reach); break;
				case TRAVEL_BARRIERJUMP: *result = BotTravel_BarrierJump(ms, &reach); break;
				case TRAVEL_LADDER: *result = BotTravel_Ladder(ms, &reach); break;
				case TRAVEL_WALKOFFLEDGE: *result = BotTravel_WalkOffLedge(ms, &reach); break;
				case TRAVEL_JUMP: *result = BotTravel_Jump(ms, &reach); break;
				case TRAVEL_STRAFEJUMP: *result = IG_TravelFastJump(ms, &reach, 0); break;	// IG: IG-47, keep the speed, hop at the edge
				case TRAVEL_SWIM: *result = BotTravel_Swim(ms, &reach); break;
				case TRAVEL_WATERJUMP: *result = BotTravel_WaterJump(ms, &reach); break;
				case TRAVEL_TELEPORT: *result = BotTravel_Teleport(ms, &reach); break;
				case TRAVEL_ELEVATOR: *result = BotTravel_Elevator(ms, &reach); break;
				case TRAVEL_GRAPPLEHOOK: *result = BotTravel_Grapple(ms, &reach); break;
				case TRAVEL_ROCKETJUMP: *result = BotTravel_RocketJump(ms, &reach); break;
				case TRAVEL_BFGJUMP: *result = BotTravel_BFGJump(ms, &reach); break;
				case TRAVEL_JUMPPAD: *result = BotTravel_JumpPad(ms, &reach); break;
				case TRAVEL_FUNCBOB: *result = BotTravel_FuncBobbing(ms, &reach); break;
				case TRAVEL_FUNCTRAIN: *result = BotTravel_FuncTrain(ms, &reach); break;
				default:
				{
					botimport.Print(PRT_FATAL, "travel type %d not implemented yet\n", (reach.traveltype & TRAVELTYPE_MASK));
					break;
				} //end case
			} //end switch
			result->traveltype = reach.traveltype;
			result->flags |= resultflags;
		} //end if
		else
		{
			result->failure = true;
			result->flags |= resultflags;
			Com_Memset(&reach, 0, sizeof(aas_reachability_t));
		} //end else
#ifdef DEBUG
		if (botDeveloper)
		{
			if (result->failure)
			{
				botimport.Print(PRT_MESSAGE, "client %d: movement failure in ", ms->client);
				AAS_PrintTravelType(reach.traveltype & TRAVELTYPE_MASK);
				botimport.Print(PRT_MESSAGE, "\n");
			} //end if
		} //end if
#endif //DEBUG
	} //end if
	else
	{
		int i, numareas, areas[16];
		vec3_t end;

		//special handling of jump pads when the bot uses a jump pad without knowing it
		foundjumppad = false;
		VectorMA(ms->origin, -2 * ms->thinktime, ms->velocity, end);
		numareas = AAS_TraceAreas(ms->origin, end, areas, NULL, 16);
		for (i = numareas-1; i >= 0; i--)
		{
			if (AAS_AreaJumpPad(areas[i]))
			{
				//botimport.Print(PRT_MESSAGE, "client %d used a jumppad without knowing, area %d\n", ms->client, areas[i]);
				foundjumppad = true;
				lastreachnum = BotGetReachabilityToGoal(end, areas[i],
							ms->lastgoalareanum, ms->lastareanum,
							ms->avoidreach, ms->avoidreachtimes, ms->avoidreachtries,
							goal, TFL_JUMPPAD, ms->avoidspots, ms->numavoidspots, NULL);
				if (lastreachnum)
				{
					ms->lastreachnum = lastreachnum;
					ms->lastareanum = areas[i];
					//botimport.Print(PRT_MESSAGE, "found jumppad reachability\n");
					break;
				} //end if
				else
				{
					for (lastreachnum = AAS_NextAreaReachability(areas[i], 0); lastreachnum;
						lastreachnum = AAS_NextAreaReachability(areas[i], lastreachnum))
					{
						//get the reachability from the number
						AAS_ReachabilityFromNum(lastreachnum, &reach);
						if ((reach.traveltype & TRAVELTYPE_MASK) == TRAVEL_JUMPPAD)
						{
							ms->lastreachnum = lastreachnum;
							ms->lastareanum = areas[i];
							//botimport.Print(PRT_MESSAGE, "found jumppad reachability hard!!\n");
						} //end if
					} //end for
					if (lastreachnum) break;
				} //end else
			} //end if
		} //end for
		if (botDeveloper)
		{
			//if a jumppad is found with the trace but no reachability is found
			if (foundjumppad && !ms->lastreachnum)
			{
				botimport.Print(PRT_MESSAGE, "client %d didn't find jumppad reachability\n", ms->client);
			} //end if
		} //end if
		//
		if (ms->lastreachnum)
		{
			//botimport.Print(PRT_MESSAGE, "%s: NOT onground, swimming or against ladder\n", ClientName(ms->entitynum-1));
			AAS_ReachabilityFromNum(ms->lastreachnum, &reach);
			result->traveltype = reach.traveltype;
#ifdef DEBUG
			//botimport.Print(PRT_MESSAGE, "client %d finish: ", ms->client);
			//AAS_PrintTravelType(reach.traveltype & TRAVELTYPE_MASK);
			//botimport.Print(PRT_MESSAGE, "\n");
#endif //DEBUG
			//
			switch(reach.traveltype & TRAVELTYPE_MASK)
			{
				case TRAVEL_WALK: *result = BotTravel_Walk(ms, &reach); break;//BotFinishTravel_Walk(ms, &reach); break;
				case TRAVEL_CROUCH: /*do nothing*/ break;
				case TRAVEL_BARRIERJUMP: *result = BotFinishTravel_BarrierJump(ms, &reach); break;
				case TRAVEL_LADDER: *result = BotTravel_Ladder(ms, &reach); break;
				case TRAVEL_WALKOFFLEDGE: *result = BotFinishTravel_WalkOffLedge(ms, &reach); break;
				case TRAVEL_JUMP: *result = BotFinishTravel_Jump(ms, &reach); break;
				case TRAVEL_STRAFEJUMP: *result = IG_TravelFastJump(ms, &reach, 1); break;	// IG: IG-47, steer to the landing
				case TRAVEL_SWIM: *result = BotTravel_Swim(ms, &reach); break;
				case TRAVEL_WATERJUMP: *result = BotFinishTravel_WaterJump(ms, &reach); break;
				case TRAVEL_TELEPORT: /*do nothing*/ break;
				case TRAVEL_ELEVATOR: *result = BotFinishTravel_Elevator(ms, &reach); break;
				case TRAVEL_GRAPPLEHOOK: *result = BotTravel_Grapple(ms, &reach); break;
				case TRAVEL_ROCKETJUMP:
				case TRAVEL_BFGJUMP: *result = BotFinishTravel_WeaponJump(ms, &reach); break;
				case TRAVEL_JUMPPAD: *result = BotFinishTravel_JumpPad(ms, &reach); break;
				case TRAVEL_FUNCBOB: *result = BotFinishTravel_FuncBobbing(ms, &reach); break;
				case TRAVEL_FUNCTRAIN: *result = BotFinishTravel_FuncTrain(ms, &reach); break;
				default:
				{
					botimport.Print(PRT_FATAL, "(last) travel type %d not implemented yet\n", (reach.traveltype & TRAVELTYPE_MASK));
					break;
				} //end case
			} //end switch
			result->traveltype = reach.traveltype;
#ifdef DEBUG
			if (botDeveloper)
			{
				if (result->failure)
				{
					botimport.Print(PRT_MESSAGE, "client %d: movement failure in finish ", ms->client);
					AAS_PrintTravelType(reach.traveltype & TRAVELTYPE_MASK);
					botimport.Print(PRT_MESSAGE, "\n");
				} //end if
			} //end if
#endif //DEBUG
		} //end if
		else IG_AirNoRoute(ms, goal, travelflags, result); /* IG: IG-42 */
	} //end else
	//FIXME: is it right to do this here?
	if (result->blocked) ms->reachability_time -= 10 * ms->thinktime;
	//copy the last origin
	VectorCopy(ms->origin, ms->lastorigin);
	if (ms->client >= 0 && ms->client < MAX_CLIENTS) ig_lasttravel[ms->client] = result->traveltype & TRAVELTYPE_MASK;	// IG: ig_chasebrain
} //end of the function BotMoveToGoal

/* IG (ig_chasebrain): the travel type of each bot's last route step, for the status a chasing spectator sees */
int IG_LastTravel(int client)
{
	return client >= 0 && client < MAX_CLIENTS ? ig_lasttravel[client] : 0;
}
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
void BotResetAvoidReach(int movestate)
{
	bot_movestate_t *ms;

	ms = BotMoveStateFromHandle(movestate);
	if (!ms) return;
	Com_Memset(ms->avoidreach, 0, MAX_AVOIDREACH * sizeof(int));
	Com_Memset(ms->avoidreachtimes, 0, MAX_AVOIDREACH * sizeof(float));
	Com_Memset(ms->avoidreachtries, 0, MAX_AVOIDREACH * sizeof(int));
} //end of the function BotResetAvoidReach
//===========================================================================
//
// Parameter:				-
// Returns:					-
// Changes Globals:		-
//===========================================================================
void BotResetLastAvoidReach(int movestate)
{
	int i, latest;
	float latesttime;
	bot_movestate_t *ms;

	ms = BotMoveStateFromHandle(movestate);
	if (!ms) return;
	latesttime = 0;
	latest = 0;
	for (i = 0; i < MAX_AVOIDREACH; i++)
	{
		if (ms->avoidreachtimes[i] > latesttime)
		{
			latesttime = ms->avoidreachtimes[i];
			latest = i;
		} //end if
	} //end for
	if (latesttime)
	{
		ms->avoidreachtimes[latest] = 0;
		if (ms->avoidreachtries[latest] > 0) ms->avoidreachtries[latest]--;
	} //end if
} //end of the function BotResetLastAvoidReach
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
void BotResetMoveState(int movestate)
{
	bot_movestate_t *ms;

	ms = BotMoveStateFromHandle(movestate);
	if (!ms) return;
	Com_Memset(ms, 0, sizeof(bot_movestate_t));
} //end of the function BotResetMoveState
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
int BotSetupMoveAI(void)
{
	BotSetBrushModelTypes();
	sv_maxstep = LibVar("sv_step", "18");
	sv_maxbarrier = LibVar("sv_maxbarrier", "32");
	sv_gravity = LibVar("sv_gravity", "800");
	weapindex_rocketlauncher = LibVar("weapindex_rocketlauncher", "5");
	weapindex_bfg10k = LibVar("weapindex_bfg10k", "9");
	weapindex_grapple = LibVar("weapindex_grapple", "10");
	entitytypemissile = LibVar("entitytypemissile", "3");
	offhandgrapple = LibVar("offhandgrapple", "0");
	cmd_grappleon = LibVar("cmd_grappleon", "grappleon");
	cmd_grappleoff = LibVar("cmd_grappleoff", "grappleoff");
	return BLERR_NOERROR;
} //end of the function BotSetupMoveAI
//===========================================================================
//
// Parameter:			-
// Returns:				-
// Changes Globals:		-
//===========================================================================
void BotShutdownMoveAI(void)
{
	int i;

	for (i = 1; i <= MAX_CLIENTS; i++)
	{
		if (botmovestates[i])
		{
			FreeMemory(botmovestates[i]);
			botmovestates[i] = NULL;
		} //end if
	} //end for
} //end of the function BotShutdownMoveAI


