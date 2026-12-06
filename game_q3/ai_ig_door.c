/*
This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/
/* game_q3/ai_ig_door.c -- around a rotating door's slab (libvar ig_doorround, off).
 *
 * The navigation file has no doors in it: a route runs straight through a doorway. A func_door_rotating swings its
 * slab across the bot's side of the doorway (q2ctf1's quad room: hinged at (36 710), 66 long, open it lies along x 36
 * from y 652 to 718, walling off a bot coming from the west), and the stock blocked handling steps sideways, into the
 * slab again: bots jittered there for the whole of a quad run (291 door blocks in 3 matches, 213 with the door open).
 *
 * Blocked by a rotating door about the up axis that is not shut (shut, touching it opens it), the bot walks for the
 * point ig_doorroundpast (40) units past the slab's free end -- the way round it; past the end and still clipping it, it
 * steps across the slab's line the way its route goes; then it picks its route up again. 3 matches with quad runs: door
 * blocks 291 -> 142. ig_doorroundlog 1 logs each use (igdoor). */

#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_ig.h"

void AAS_BSPModelMinsMaxsOrigin(int modelnum, vec3_t angles, vec3_t mins, vec3_t maxs, vec3_t origin);
float AngleDifference(float ang1, float ang2);	/* ai_main.c */

/* whether the map entity with this brush model is a rotating door; its shut yaw */
static int IGD_IsRotDoor(int modelindex, float *shutyaw)
{
	static int cachedmodel = -1, cachedis, cachedareas = -1;
	static float cachedyaw;
	char model[128], tmp[128], cls[128];
	vec3_t a;
	int ent;

	if (cachedmodel == modelindex && cachedareas == IG_AASNumAreas()) { *shutyaw = cachedyaw; return cachedis; }
	cachedmodel = modelindex;
	cachedareas = IG_AASNumAreas();
	cachedis = 0;
	Com_sprintf(model, sizeof(model), "*%d", modelindex);
	for (ent = trap_AAS_NextBSPEntity(0); ent; ent = trap_AAS_NextBSPEntity(ent)) {
		if (!trap_AAS_ValueForBSPEpairKey(ent, "model", tmp, sizeof(tmp)) || strcmp(model, tmp)) continue;
		if (trap_AAS_ValueForBSPEpairKey(ent, "classname", cls, sizeof(cls)))
			cachedis = !strcmp(cls, "func_door_rotating");
		cachedyaw = 0;
		if (trap_AAS_VectorForBSPEpairKey(ent, "angles", a)) cachedyaw = a[YAW];
		else if (trap_AAS_FloatForBSPEpairKey(ent, "angle", &cachedyaw)) ;
		break;
	}
	*shutyaw = cachedyaw;
	return cachedis;
}

/* BotAIBlocked: 1 when it moved the bot round a rotating door's slab */
int IG_DoorRound(bot_state_t *bs, aas_entityinfo_t *e, vec3_t movedir)
{
	vec3_t mins, maxs, zero = {0, 0, 0}, far, hinge, along, toward, w, dir, side;
	float yaw, s, c, lx, ly, len, past, shut;

	if (!LibVarValue("ig_doorround", "0")) return 0;
	if (e->type != ET_MOVER || e->modelindex <= 0 || !IGD_IsRotDoor(e->modelindex, &shut)) return 0;
	if (fabs(AngleDifference(e->angles[YAW], shut)) < 5) return 0;	/* shut: touching it opens it */
	if (fabs(e->angles[PITCH]) > 1 || fabs(e->angles[ROLL]) > 1) return 0;	/* swings about a level axis: not this case */
	AAS_BSPModelMinsMaxsOrigin(e->modelindex, zero, mins, maxs, NULL);
	/* the slab's long axis in its own frame, and its far end from the hinge (the model's origin) */
	if (maxs[0] - mins[0] >= maxs[1] - mins[1]) {
		lx = fabs(maxs[0]) >= fabs(mins[0]) ? maxs[0] : mins[0];
		ly = (mins[1] + maxs[1]) * 0.5f;
	}
	else {
		ly = fabs(maxs[1]) >= fabs(mins[1]) ? maxs[1] : mins[1];
		lx = (mins[0] + maxs[0]) * 0.5f;
	}
	yaw = DEG2RAD(e->angles[YAW]);
	s = sin(yaw); c = cos(yaw);
	VectorCopy(e->origin, hinge);
	VectorSet(far, hinge[0] + lx * c - ly * s, hinge[1] + lx * s + ly * c, bs->origin[2]);
	hinge[2] = bs->origin[2];
	VectorSubtract(far, hinge, along);
	len = VectorNormalize(along);
	if (len < 16) return 0;
	VectorSubtract(bs->origin, hinge, toward);
	toward[2] = 0;
	if (DotProduct(toward, along) > len + 8) {
		/* past the free end and still clipping it: across the slab's line, the way the route goes, and away from the end */
		if (DotProduct(toward, along) > len + 64) return 0;	/* well past: the stock handling */
		VectorSet(side, -along[1], along[0], 0);
		if (DotProduct(movedir, side) < 0) VectorNegate(side, side);
		VectorScale(side, 1.0f, dir);
		VectorMA(dir, 0.5f, along, dir);
		VectorNormalize(dir);
		if (!trap_BotMoveInDirection(bs->ms, dir, 400, MOVE_WALK)) return 0;
		if (LibVarValue("ig_doorroundlog", "0"))
			BotAI_Print(PRT_MESSAGE, "igdoor %d %.1f at %.0f %.0f door %d yaw %.0f across\n", bs->client, FloatTime(), bs->origin[0], bs->origin[1], e->modelindex, e->angles[YAW]);
		return 1;
	}
	past = LibVarValue("ig_doorroundpast", "40");
	VectorMA(far, past, along, w);
	VectorSubtract(w, bs->origin, dir);
	dir[2] = 0;
	if (VectorNormalize(dir) < 8) return 0;
	if (!trap_BotMoveInDirection(bs->ms, dir, 400, MOVE_WALK)) return 0;
	if (LibVarValue("ig_doorroundlog", "0"))
		BotAI_Print(PRT_MESSAGE, "igdoor %d %.1f at %.0f %.0f door %d yaw %.0f to %.0f %.0f\n", bs->client, FloatTime(),
			bs->origin[0], bs->origin[1], e->modelindex, e->angles[YAW], w[0], w[1]);
	return 1;
}
