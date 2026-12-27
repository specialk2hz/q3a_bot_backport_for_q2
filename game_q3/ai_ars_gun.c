/*
 * ai_ars_gun.c -- the weapons mod (Colosseum's src/arsenal): what the gun in a bot's hand really fires.
 *
 * The brain knows each gun by weapons.c, the stock guns' numbers. Under the mod a bot holds another gun in the stock
 * gun's place (the game tells the brain the stock gun of its key), and one gun, the Rocket Launcher, fires one of three
 * rockets of different speeds and blast reaches. The game passes the speed and the reach of what the gun in hand
 * fires in two inventory slots that no item uses (0 = the stock gun's own); this puts them into the weapon info the
 * aim (BotAimAtEnemy's lead), the attack check and the own-blast guard (ai_ars_fire.c) read.
 *
 *   ars_guninfo 0   off: exact upstream. Pushed by the game (ars_bot.c ARS_BotLibVars): 1 only with the mod on and
 *                   arsenal_bots 2. Without them the two slots are zero as well.
 *
 * Bench server (Colosseum's work/arsbench), 48 matches, bots drawing one of the three rockets a life: see the
 * commit that added this file.
 */
#include "../botlib/ai_q2_compat.h"
#include "ai_main.h"
#include "ai_dmq3.h"
#include "ai_dmnet.h"
#include "ai_ig.h"

#define ARS_SLOT_SPEED 180
#define ARS_SLOT_REACH 181

/* the reach of the burst of what the gun in hand fires, 0 = the stock gun's (ai_ars_fire.c) */
float ARS_GunReach(bot_state_t *bs, int weapon)
{
	if (!LibVarValue("ars_guninfo", "0") || weapon != bs->cur_ps.weapon) return 0;
	return bs->inventory[ARS_SLOT_REACH] > 0 ? bs->inventory[ARS_SLOT_REACH] : 0;
}

/* the speed of what the gun in hand fires, 0 = the stock gun's, or a mod gun that lands at once */
float ARS_GunSpeed(bot_state_t *bs, int weapon)
{
	if (!LibVarValue("ars_guninfo", "0") || weapon != bs->cur_ps.weapon) return 0;
	return bs->inventory[ARS_SLOT_SPEED] > 0 ? bs->inventory[ARS_SLOT_SPEED] : 0;
}

/* ai_dmq3.c BotAttackMove: how far from its enemy the bot stands with the gun in hand. The stock brain has one
 * distance for every gun, 140 give or take 40, which is inside the blast of the mod's lob guns (200 and more).
 * The game gives a row's distance in a spare inventory slot (0 = the brain's own). */
#define ARS_SLOT_RANGE 199
void ARS_AttackDist(bot_state_t *bs, float *dist, float *range)
{
	if (!LibVarValue("ars_guninfo", "0") || bs->inventory[ARS_SLOT_RANGE] <= 0) return;
	*dist = bs->inventory[ARS_SLOT_RANGE];
	*range = *dist * 0.2f;
}

/* ai_dmq3.c, after the weapon's info is read for the aim and for the attack check */
void ARS_GunInfo(bot_state_t *bs, weaponinfo_t *wi)
{
	if (!LibVarValue("ars_guninfo", "0") || wi->number != bs->cur_ps.weapon) return;
	if (bs->inventory[ARS_SLOT_SPEED] > 0 && wi->speed > 0) wi->speed = bs->inventory[ARS_SLOT_SPEED];
	if (bs->inventory[ARS_SLOT_REACH] > 0 && wi->proj.radius > 0) wi->proj.radius = bs->inventory[ARS_SLOT_REACH];
}
