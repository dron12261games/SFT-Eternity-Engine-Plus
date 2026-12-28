//
// The Eternity Engine
// Copyright (C) 2025 James Haley et al.
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see http://www.gnu.org/licenses/
//
// Additional terms and conditions compatible with the GPLv3 apply. See the
// file COPYING-EE for details.
//
//------------------------------------------------------------------------------
//
// Purpose: ID24 SBARDEF support
// Authors: Dron12261
//

#include "z_zone.h"
#include "id24_sbardef.h"

#include <cstdio>

#include "d_main.h"
#include "doomstat.h"
#include "e_inventory.h"
#include "e_weapons.h"
#include "id24_json.h"
#include "id24_misc.h"
#include "p_skin.h"
#include "r_draw.h"
#include "r_patch.h"
#include "st_stuff.h"
#include "v_patchfmt.h"
#include "v_video.h"
#include "w_wad.h"
#include "d_gi.h"
#include "v_misc.h"

namespace id24
{

static constexpr int SBARDEF_VIRTUAL_WIDTH  = 320;
static constexpr int SBARDEF_VIRTUAL_HEIGHT = 200;

static bool g_hasSBARDEF = false;
static int  g_barIndex   = 0;

static int g_lastScreenBlocks = -1;

static int g_statusbarCount = 0;

static int g_numberFontCount     = 0;
static int g_totalElementCount   = 0;
static int g_totalConditionCount = 0;

static unsigned int g_runtimeTics = 0;

static bool g_drawActiveAnnounced = false;
static int  g_lastLoggedBarIndex  = -1;

// Cached counts for currently active statusbar (barindex).
static int  g_activeElementCount   = 0;
static int  g_activeConditionCount = 0;
static bool g_activeCacheValid     = false;

static int  g_runtimeCandidateElementCount = 0;
static int  g_runtimeEligibleElementCount  = 0;
static bool g_runtimeBarEligible           = false;

static bool g_warnedTranmapNameIgnored = false;

static bool g_lastDrawBarEligible     = false;
static bool g_lastDrawBarEligibleInit = false;

static bool g_warnedActiveBarInvalid = false;

// Keep validated SBARDEF data for runtime queries/next phases.
static nlohmann::json g_sbardefData;

// Warning function for JSON parsing: forwards to usermsg with SBARDEF context
static void warningFunc(bool error, const char *msg)
{
    usermsg("SBARDEF %s: %s", error ? "ERROR" : "WARN", msg ? msg : "(null)");
}

// Returns pointer to active statusbar object or nullptr if unavailable
static const nlohmann::json *ID24_GetActiveStatusBarDef()
{
    if(!g_hasSBARDEF || !g_sbardefData.is_object())
        return nullptr;

    if(!g_sbardefData.contains("statusbars") || !g_sbardefData["statusbars"].is_array())
        return nullptr;

    const auto &statusbars = g_sbardefData["statusbars"];
    if(g_barIndex < 0 || g_barIndex >= static_cast<int>(statusbars.size()))
        return nullptr;

    const auto &bar = statusbars[g_barIndex];
    if(!bar.is_object())
        return nullptr;

    return &bar;
}

// ===========================================================================
// Condition evaluation
// ===========================================================================

// Comparison operator string constants (ID24 spec)
static constexpr const char *CMP_EQUAL        = "equal";
static constexpr const char *CMP_NOTEQUAL     = "notequal";
static constexpr const char *CMP_LESS         = "less";
static constexpr const char *CMP_GREATER      = "greater";
static constexpr const char *CMP_LESSEQUAL    = "lessequal";
static constexpr const char *CMP_GREATEREQUAL = "greaterequal";

// Condition type string constants (ID24 spec)
static constexpr const char *CTYPE_GAMETYPE               = "gametype";
static constexpr const char *CTYPE_GAMETYPENOTEQUAL       = "gametypenotequal";
static constexpr const char *CTYPE_WEAPONOWNED            = "weaponowned";
static constexpr const char *CTYPE_SELECTEDWEAPON         = "selectedweapon";
static constexpr const char *CTYPE_WEAPONNOTSELECTED      = "weaponnotselected";
static constexpr const char *CTYPE_PLAYERCOUNT            = "playercount";
static constexpr const char *CTYPE_HEALTH                 = "health";
static constexpr const char *CTYPE_ARMOR                  = "armor";
static constexpr const char *CTYPE_WEAPONSLOTOWNED        = "weaponslotowned";
static constexpr const char *CTYPE_WEAPONSLOTNOTOWNED     = "weaponslotnotowned";
static constexpr const char *CTYPE_WEAPONSLOTSELECTED     = "weaponslotselected";
static constexpr const char *CTYPE_WEAPONSLOTNOTSELECTED  = "weaponslotnotselected";
static constexpr const char *CTYPE_WEAPONHASAMMO          = "weaponhasammo";
static constexpr const char *CTYPE_SELECTEDWEAPONHASAMMO  = "selectedweaponhasammo";
static constexpr const char *CTYPE_SELECTEDWEAPONAMMOTYPE = "selectedweaponammotype";
static constexpr const char *CTYPE_ITEMOWNED              = "itemowned";
static constexpr const char *CTYPE_ITEMNOTOWNED           = "itemnotowned";
static constexpr const char *CTYPE_GAMEVERSIONGE          = "gameversionge";
static constexpr const char *CTYPE_GAMEVERSIONLT          = "gameversionlt";
static constexpr const char *CTYPE_GAMEMODE               = "gamemode";
static constexpr const char *CTYPE_GAMEMODENOTEQUAL       = "gamemodenotequal";
static constexpr const char *CTYPE_HUDMODE                = "hudmode";

// Apply an integer comparison operator; returns false for unknown operators
static bool ID24_ApplyComparison(const int lhs, const std::string &op, const int rhs)
{
    if(op == CMP_EQUAL)
        return lhs == rhs;
    if(op == CMP_NOTEQUAL)
        return lhs != rhs;
    if(op == CMP_LESS)
        return lhs < rhs;
    if(op == CMP_GREATER)
        return lhs > rhs;
    if(op == CMP_LESSEQUAL)
        return lhs <= rhs;
    if(op == CMP_GREATEREQUAL)
        return lhs >= rhs;
    return false;
}

static int ID24_GetCurrentFeatureLevel()
{
    return ID24_IsEnabled() ? 2024 : 0;
}

// SBARDEF: hud mode values
// 0 = standard layout, 1 = compact layout.
// Compact mode is active when target aspect ratio is less than 4:3.
static bool ID24_IsCompactHudMode()
{
    if(vbscreenfullres.width <= 0 || vbscreenfullres.height <= 0)
        return false;

    // width / height < 4 / 3  <=>  3*width < 4*height
    return (3 * vbscreenfullres.width) < (4 * vbscreenfullres.height);
}

// Maps SBARDEF ammo param (0..3) to classic ammo artifact effect.
// Returns nullptr for unsupported values.
static const itemeffect_t *ID24_AmmoEffectForParam(int param)
{
    switch(param)
    {
    case 0:  return E_ItemEffectForName("AmmoClip");
    case 1:  return E_ItemEffectForName("AmmoShell");
    case 2:  return E_ItemEffectForName("AmmoCell");
    case 3:  return E_ItemEffectForName("AmmoMissile");
    default: return nullptr;
    }
}

// Spec note (SBARDEF.md): these pickup item types must always resolve to false
// for item-owned style conditions.
static bool ID24_IsAlwaysFalsePickupItemType(int itemType)
{
    switch(itemType)
    {
    case -1: // no item
    case 0:  // message only
    case 8:  // health bonus
    case 9:  // stimpack
    case 10: // medikit
    case 11: // soulsphere
    case 12: // megasphere
    case 13: // armor bonus
        return true;
    default: return false;
    }
}

// Returns true if display player data is safely accessible
static bool ID24_IsPlayerAvailable()
{
    return usergame && displayplayer >= 0 && displayplayer < MAXPLAYERS && playeringame[displayplayer];
}

// Evaluates a single condition object against current game state.
// Returns true if the condition is satisfied.
// Unknown or malformed conditions return false (safe default).
static bool ID24_EvaluateCondition(const nlohmann::json &cond)
{
    if(!cond.is_object())
        return false;

    if(!cond.contains("conditiontype") || !cond["conditiontype"].is_string())
        return false;

    const std::string type = cond["conditiontype"].get<std::string>();

    if(type == CTYPE_GAMEVERSIONGE || type == CTYPE_GAMEVERSIONLT)
    {
        if(!cond.contains("featurelevel") || !cond["featurelevel"].is_number_integer())
            return false;

        const int required = cond["featurelevel"].get<int>();
        if(required < 0)
            return false;

        const int currentLevel = ID24_GetCurrentFeatureLevel();
        return (type == CTYPE_GAMEVERSIONGE) ? (currentLevel >= required) : (currentLevel < required);
    }

    if(type == CTYPE_GAMEMODE || type == CTYPE_GAMEMODENOTEQUAL)
    {
        if(!cond.contains("gamemode") || !cond["gamemode"].is_number_integer())
            return false;
        if(!GameModeInfo)
            return false;

        const int expected = cond["gamemode"].get<int>();
        if(expected < 0)
            return false;

        const int  current = GameModeInfo->type;
        const bool isMatch = (current == expected);
        return (type == CTYPE_GAMEMODE) ? isMatch : !isMatch;
    }

    if(type == CTYPE_HUDMODE)
    {
        if(!cond.contains("hudmode") || !cond["hudmode"].is_number_integer())
            return false;

        const int  mode      = cond["hudmode"].get<int>();
        const bool isCompact = ID24_IsCompactHudMode();

        if(mode == 0)
            return !isCompact; // standard
        if(mode == 1)
            return isCompact; // compact

        return false;
    }

    // gametype: does not require live player data
    if(type == CTYPE_GAMETYPE || type == CTYPE_GAMETYPENOTEQUAL)
    {
        if(!cond.contains("gametype") || !cond["gametype"].is_string())
            return false;

        const std::string gt = cond["gametype"].get<std::string>();

        bool isMatch = false;
        if(gt == "singleplayer")
            isMatch = !netgame && !deathmatch;
        else if(gt == "cooperative")
            isMatch = netgame && !deathmatch;
        else if(gt == "deathmatch")
            isMatch = deathmatch;
        else
            return false;

        return (type == CTYPE_GAMETYPE) ? isMatch : !isMatch;
    }

    // playercount: counts active players, does not require local player data
    if(type == CTYPE_PLAYERCOUNT)
    {
        if(!cond.contains("comparison") || !cond["comparison"].is_string())
            return false;
        if(!cond.contains("value") || !cond["value"].is_number_integer())
            return false;

        int count = 0;
        for(int i = 0; i < MAXPLAYERS; ++i)
        {
            if(playeringame[i])
                ++count;
        }

        return ID24_ApplyComparison(count, cond["comparison"].get<std::string>(), cond["value"].get<int>());
    }

    if(type == CTYPE_WEAPONHASAMMO)
    {
        if(!cond.contains("weaponnumber") || !cond["weaponnumber"].is_number_integer())
            return false;

        const weaponinfo_t *weapon = E_WeaponForDEHNum(cond["weaponnumber"].get<int>());
        return weapon && weapon->ammo != nullptr;
    }

    // Remaining condition types require live display player data
    if(!ID24_IsPlayerAvailable())
        return false;

    const player_t &player = players[displayplayer];

    if(type == CTYPE_SELECTEDWEAPONHASAMMO)
    {
        return player.readyweapon && player.readyweapon->ammo != nullptr;
    }

    if(type == CTYPE_SELECTEDWEAPONAMMOTYPE)
    {
        if(!cond.contains("ammotype") || !cond["ammotype"].is_number_integer())
            return false;

        if(!player.readyweapon || !player.readyweapon->ammo)
            return false;

        const itemeffect_t *expectedAmmo = ID24_AmmoEffectForParam(cond["ammotype"].get<int>());
        return expectedAmmo && player.readyweapon->ammo == expectedAmmo;
    }

    if(type == CTYPE_WEAPONOWNED)
    {
        if(!cond.contains("weaponnumber") || !cond["weaponnumber"].is_number_integer())
            return false;
        return E_PlayerOwnsWeaponForDEHNum(player, cond["weaponnumber"].get<int>());
    }

    if(type == CTYPE_WEAPONNOTSELECTED)
    {
        if(!cond.contains("weaponnumber") || !cond["weaponnumber"].is_number_integer())
            return false;
        return !E_WeaponIsCurrentDEHNum(&player, cond["weaponnumber"].get<int>());
    }

    if(type == CTYPE_SELECTEDWEAPON)
    {
        if(!cond.contains("weaponnumber") || !cond["weaponnumber"].is_number_integer())
            return false;
        return E_WeaponIsCurrentDEHNum(&player, cond["weaponnumber"].get<int>());
    }

    if(type == CTYPE_HEALTH)
    {
        if(!cond.contains("comparison") || !cond["comparison"].is_string())
            return false;
        if(!cond.contains("value") || !cond["value"].is_number_integer())
            return false;
        return ID24_ApplyComparison(player.health, cond["comparison"].get<std::string>(), cond["value"].get<int>());
    }

    if(type == CTYPE_ARMOR)
    {
        if(!cond.contains("comparison") || !cond["comparison"].is_string())
            return false;
        if(!cond.contains("value") || !cond["value"].is_number_integer())
            return false;
        return ID24_ApplyComparison(player.armorpoints, cond["comparison"].get<std::string>(),
                                    cond["value"].get<int>());
    }

    if(type == CTYPE_WEAPONSLOTOWNED)
    {
        if(!cond.contains("slot") || !cond["slot"].is_number_integer())
            return false;
        return E_PlayerOwnsWeaponInSlot(player, cond["slot"].get<int>());
    }

    if(type == CTYPE_WEAPONSLOTNOTOWNED)
    {
        if(!cond.contains("slot") || !cond["slot"].is_number_integer())
            return false;
        return !E_PlayerOwnsWeaponInSlot(player, cond["slot"].get<int>());
    }

    if(type == CTYPE_WEAPONSLOTSELECTED)
    {
        if(!cond.contains("slot") || !cond["slot"].is_number_integer())
            return false;
        if(!player.readyweapon)
            return false;
        return player.readyweapon->defaultslotindex == cond["slot"].get<int>();
    }

    if(type == CTYPE_WEAPONSLOTNOTSELECTED)
    {
        if(!cond.contains("slot") || !cond["slot"].is_number_integer())
            return false;
        if(!player.readyweapon)
            return true;
        return player.readyweapon->defaultslotindex != cond["slot"].get<int>();
    }

    if(type == CTYPE_ITEMOWNED || type == CTYPE_ITEMNOTOWNED)
    {
        if(!cond.contains("itemtype") || !cond["itemtype"].is_number_integer())
            return false;

        const int itemType = cond["itemtype"].get<int>();

        // Per spec these item types always resolve to false.
        if(ID24_IsAlwaysFalsePickupItemType(itemType))
            return (type == CTYPE_ITEMOWNED) ? false : true;

        const itemeffect_t *effect = E_EffectForInventoryItemID(itemType);
        if(!effect)
            return false;

        const bool isOwned = E_GetItemOwnedAmount(player, effect) > 0;
        return (type == CTYPE_ITEMOWNED) ? isOwned : !isOwned;
    }

    // Unknown condition type: treat as failed
    return false;
}

// Evaluates all conditions in a node (AND logic).
// Returns true if: no "conditions" key present, array is empty, or all conditions pass.
static bool ID24_EvaluateConditions(const nlohmann::json &node)
{
    if(!node.is_object())
        return false;

    if(!node.contains("conditions"))
        return true;

    const auto &conditions = node["conditions"];
    if(!conditions.is_array() || conditions.empty())
        return true;

    for(const auto &cond : conditions)
    {
        if(!ID24_EvaluateCondition(cond))
            return false;
    }

    return true;
}

// ===========================================================================
// Element types and alignment
// ===========================================================================

// Element type string constants (ID24 spec)
static constexpr const char *ETYPE_GRAPHIC        = "graphic";
static constexpr const char *ETYPE_ANIMATION      = "animation";
static constexpr const char *ETYPE_FACE           = "face";
static constexpr const char *ETYPE_FACEBACKGROUND = "facebackground";
static constexpr const char *ETYPE_NUMBER         = "number";
static constexpr const char *ETYPE_PERCENT        = "percent";
static constexpr const char *ETYPE_CANVAS         = "canvas";

// Horizontal alignment string constants (ID24 spec)
static constexpr const char *HALIGN_LEFT   = "left";
static constexpr const char *HALIGN_CENTER = "center";
static constexpr const char *HALIGN_RIGHT  = "right";

// Vertical alignment string constants (ID24 spec)
static constexpr const char *VALIGN_TOP    = "top";
static constexpr const char *VALIGN_MIDDLE = "middle";
static constexpr const char *VALIGN_BOTTOM = "bottom";

// Counts all element nodes in a subtree (node + descendants).
static int ID24_CountElementTreeNodes(const nlohmann::json &node)
{
    if(!node.is_object())
        return 0;

    int count = 1;

    if(node.contains("children") && node["children"].is_array())
    {
        for(const auto &child : node["children"])
            count += ID24_CountElementTreeNodes(child);
    }

    return count;
}

// Counts all condition entries in a subtree (conditions of node + descendants).
static int ID24_CountElementTreeConditions(const nlohmann::json &node)
{
    if(!node.is_object())
        return 0;

    int count = 0;

    if(node.contains("conditions") && node["conditions"].is_array())
        count += static_cast<int>(node["conditions"].size());

    if(node.contains("children") && node["children"].is_array())
    {
        for(const auto &child : node["children"])
            count += ID24_CountElementTreeConditions(child);
    }

    return count;
}

// Counts runtime-eligible nodes in a subtree using parent-gates-children rule.
static int ID24_CountEligibleElementTreeNodes(const nlohmann::json &node, int parentX, int parentY)
{
    if(!node.is_object())
        return 0;

    auto nodeInt = [](const nlohmann::json &n, const char *key) -> int {
        return (n.contains(key) && n[key].is_number_integer()) ? n[key].get<int>() : 0;
    };

    const int absX = parentX + nodeInt(node, "x");
    const int absY = parentY + nodeInt(node, "y");

    nlohmann::json resolved = node;
    resolved["x"]           = absX;
    resolved["y"]           = absY;

    if(!ID24_EvaluateConditions(resolved))
        return 0;

    int count = 1;

    if(resolved.contains("children") && resolved["children"].is_array())
    {
        for(const auto &child : resolved["children"])
            count += ID24_CountEligibleElementTreeNodes(child, absX, absY);
    }

    return count;
}

// Rebuild runtime candidate set for current tick.
// candidate: every element of active bar
// eligible: bar passes all conditions AND element passes all conditions
static void ID24_RebuildRuntimeCandidateCache()
{
    g_runtimeCandidateElementCount = 0;
    g_runtimeEligibleElementCount  = 0;
    g_runtimeBarEligible           = false;

    if(!ID24_HasActiveStatusBar())
        return;

    const nlohmann::json *bar = ID24_GetActiveStatusBarDef();
    if(!bar || !bar->contains("elements") || !(*bar)["elements"].is_array())
        return;

    const auto &elements = (*bar)["elements"];

    // Candidate: all nodes in all trees of active bar
    for(const auto &element : elements)
        g_runtimeCandidateElementCount += ID24_CountElementTreeNodes(element);

    // Bar conditions gate all elements
    g_runtimeBarEligible = ID24_EvaluateConditions(*bar);
    if(!g_runtimeBarEligible)
        return;

    // Eligible: nodes passing conditions with parent gating and inherited transform
    for(const auto &element : elements)
        g_runtimeEligibleElementCount += ID24_CountEligibleElementTreeNodes(element, 0, 0);
}

// Rebuild cached counters for currently active statusbar.
static void ID24_RebuildActiveBarCache()
{
    g_activeElementCount   = 0;
    g_activeConditionCount = 0;

    const nlohmann::json *bar = ID24_GetActiveStatusBarDef();
    if(!bar)
    {
        g_activeCacheValid = true;
        return;
    }

    if(bar->contains("conditions") && (*bar)["conditions"].is_array())
        g_activeConditionCount += static_cast<int>((*bar)["conditions"].size());

    if(bar->contains("elements") && (*bar)["elements"].is_array())
    {
        for(const auto &element : (*bar)["elements"])
        {
            g_activeElementCount   += ID24_CountElementTreeNodes(element);
            g_activeConditionCount += ID24_CountElementTreeConditions(element);
        }
    }

    g_activeCacheValid = true;
}

static bool ID24_IsBlankString(const std::string &s)
{
    for(char c : s)
    {
        if(c != ' ' && c != '\t' && c != '\r' && c != '\n')
            return false;
    }
    return true;
}

static bool ID24_ValidateObjectKeysStrict(const nlohmann::json &obj, const std::string &path,
                                          const char *const *allowedKeys, size_t allowedCount, jsonWarning_t warning)
{
    if(!obj.is_object())
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s must be an object", path.c_str());
        warning(true, msg);
        return false;
    }

    for(auto it = obj.begin(); it != obj.end(); ++it)
    {
        const std::string key = it.key();
        bool              ok  = false;

        for(size_t i = 0; i < allowedCount; ++i)
        {
            if(key == allowedKeys[i])
            {
                ok = true;
                break;
            }
        }

        if(!ok)
        {
            char msg[320];
            std::snprintf(msg, sizeof(msg), "%s: unknown field '%s'", path.c_str(), key.c_str());
            warning(true, msg);
            return false;
        }
    }

    return true;
}

static bool ID24_ValidateAlignmentObject(const nlohmann::json &align, const std::string &alignPath,
                                         jsonWarning_t warning)
{
    static const char *const alignKeys[] = { "horizontal", "vertical" };
    if(!ID24_ValidateObjectKeysStrict(align, alignPath, alignKeys, earrlen(alignKeys), warning))
        return false;

    if(align.contains("horizontal"))
    {
        if(!align["horizontal"].is_string())
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.horizontal must be a string if present", alignPath.c_str());
            warning(true, msg);
            return false;
        }

        const std::string h = align["horizontal"].get<std::string>();
        if(h != HALIGN_LEFT && h != HALIGN_CENTER && h != HALIGN_RIGHT)
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.horizontal '%s' is unknown", alignPath.c_str(), h.c_str());
            warning(true, msg);
            return false;
        }
    }

    if(align.contains("vertical"))
    {
        if(!align["vertical"].is_string())
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.vertical must be a string if present", alignPath.c_str());
            warning(true, msg);
            return false;
        }

        const std::string v = align["vertical"].get<std::string>();
        if(v != VALIGN_TOP && v != VALIGN_MIDDLE && v != VALIGN_BOTTOM)
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.vertical '%s' is unknown", alignPath.c_str(), v.c_str());
            warning(true, msg);
            return false;
        }
    }

    return true;
}

static bool ID24_ValidateConvertedConditionPayload(const nlohmann::json &cond, const std::string &path,
                                                   jsonWarning_t warning)
{
    if(!cond.is_object() || !cond.contains("conditiontype") || !cond["conditiontype"].is_string())
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s: invalid condition object", path.c_str());
        warning(true, msg);
        return false;
    }

    const std::string t = cond["conditiontype"].get<std::string>();

    auto check = [&](const char *const *keys, size_t count) -> bool {
        return ID24_ValidateObjectKeysStrict(cond, path, keys, count, warning);
    };

    static const char *const kSelectedWeaponHasAmmo[] = { "conditiontype" };
    static const char *const kHudMode[]               = { "conditiontype", "hudmode" };
    static const char *const kGameMode[]              = { "conditiontype", "gamemode" };
    static const char *const kGameVersion[]           = { "conditiontype", "featurelevel" };
    static const char *const kGameType[]              = { "conditiontype", "gametype" };
    static const char *const kWeaponNum[]             = { "conditiontype", "weaponnumber" };
    static const char *const kAmmoType[]              = { "conditiontype", "ammotype" };
    static const char *const kSlot[]                  = { "conditiontype", "slot" };
    static const char *const kItemType[]              = { "conditiontype", "itemtype" };
    static const char *const kCmpValue[]              = { "conditiontype", "comparison", "value" };

    if(t == CTYPE_SELECTEDWEAPONHASAMMO)
        return check(kSelectedWeaponHasAmmo, earrlen(kSelectedWeaponHasAmmo));
    if(t == CTYPE_HUDMODE)
        return check(kHudMode, earrlen(kHudMode));
    if(t == CTYPE_GAMEMODE || t == CTYPE_GAMEMODENOTEQUAL)
        return check(kGameMode, earrlen(kGameMode));
    if(t == CTYPE_GAMEVERSIONGE || t == CTYPE_GAMEVERSIONLT)
        return check(kGameVersion, earrlen(kGameVersion));
    if(t == CTYPE_GAMETYPE || t == CTYPE_GAMETYPENOTEQUAL)
        return check(kGameType, earrlen(kGameType));
    if(t == CTYPE_WEAPONOWNED || t == CTYPE_SELECTEDWEAPON || t == CTYPE_WEAPONNOTSELECTED || t == CTYPE_WEAPONHASAMMO)
        return check(kWeaponNum, earrlen(kWeaponNum));
    if(t == CTYPE_SELECTEDWEAPONAMMOTYPE)
        return check(kAmmoType, earrlen(kAmmoType));
    if(t == CTYPE_WEAPONSLOTOWNED || t == CTYPE_WEAPONSLOTNOTOWNED || t == CTYPE_WEAPONSLOTSELECTED ||
       t == CTYPE_WEAPONSLOTNOTSELECTED)
        return check(kSlot, earrlen(kSlot));
    if(t == CTYPE_ITEMOWNED || t == CTYPE_ITEMNOTOWNED)
        return check(kItemType, earrlen(kItemType));
    if(t == CTYPE_PLAYERCOUNT || t == CTYPE_HEALTH || t == CTYPE_ARMOR)
        return check(kCmpValue, earrlen(kCmpValue));

    char msg[256];
    std::snprintf(msg, sizeof(msg), "%s: unsupported conditiontype '%s'", path.c_str(), t.c_str());
    warning(true, msg);
    return false;
}

static bool ID24_ValidateElementCoordsRecursive(const nlohmann::json &elem, const std::string &path, const int maxY,
                                                jsonWarning_t warning, const int parentX = 0, const int parentY = 0)
{
    if(!elem.is_object())
        return false;

    if(!elem.contains("x") || !elem["x"].is_number_integer())
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s.x must be an integer", path.c_str());
        warning(true, msg);
        return false;
    }

    if(!elem.contains("y") || !elem["y"].is_number_integer())
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s.y must be an integer", path.c_str());
        warning(true, msg);
        return false;
    }

    const int x = elem["x"].get<int>();
    const int y = elem["y"].get<int>();

    const int absX = parentX + x;
    const int absY = parentY + y;

    if(absX < 0 || absX >= SBARDEF_VIRTUAL_WIDTH)
    {
        char msg[320];
        std::snprintf(msg, sizeof(msg), "%s.x (%d) with parent offset (%d) gives absolute x=%d, must be in [0, %d]",
                      path.c_str(), x, parentX, absX, SBARDEF_VIRTUAL_WIDTH - 1);
        warning(true, msg);
        return false;
    }

    if(absY < 0 || absY >= maxY)
    {
        char msg[320];
        std::snprintf(msg, sizeof(msg), "%s.y (%d) with parent offset (%d) gives absolute y=%d, must be in [0, %d]",
                      path.c_str(), y, parentY, absY, maxY - 1);
        warning(true, msg);
        return false;
    }

    if(elem.contains("children") && elem["children"].is_array())
    {
        for(size_t i = 0; i < elem["children"].size(); ++i)
        {
            char childPath[320];
            std::snprintf(childPath, sizeof(childPath), "%s.children[%zu]", path.c_str(), i);
            if(!ID24_ValidateElementCoordsRecursive(elem["children"][i], childPath, maxY, warning, absX, absY))
                return false;
        }
    }

    return true;
}

// Best-effort parse-time warnings for unresolved named resources used by element effects.
// Never fails parsing; diagnostics only.
static void ID24_WarnUnresolvedElementResourcesRecursive(const nlohmann::json &elem, const std::string &path,
                                                         const nlohmann::json &numberfonts, jsonWarning_t warning)
{
    if(!elem.is_object())
        return;

    if(elem.contains("translation") && elem["translation"].is_string())
    {
        const std::string name = elem["translation"].get<std::string>();

        if(W_CheckNumForNameNS(name.c_str(), lumpinfo_t::ns_translations) == -1)
        {
            char msg[320];
            std::snprintf(msg, sizeof(msg),
                          "%s.translation '%s' was not found in translations namespace "
                          "(element will draw without translation)",
                          path.c_str(), name.c_str());
            warning(false, msg);
        }
    }

    if(elem.contains("tranmap") && elem["tranmap"].is_string())
    {
        const std::string name = elem["tranmap"].get<std::string>();

        if(W_CheckNumForNameNS(name.c_str(), lumpinfo_t::ns_colormaps) == -1)
        {
            char msg[320];
            std::snprintf(msg, sizeof(msg),
                          "%s.tranmap '%s' was not found in colormaps namespace "
                          "(named tranmap is unsupported at draw-time; default translucency will be used)",
                          path.c_str(), name.c_str());
            warning(false, msg);
        }
    }

    if(elem.contains("type") && elem["type"].is_string())
    {
        const std::string type = elem["type"].get<std::string>();

        if((type == ETYPE_NUMBER || type == ETYPE_PERCENT) && elem.contains("font") && elem["font"].is_string())
        {
            const std::string fontName = elem["font"].get<std::string>();
            if(!numberfonts.is_object() || !numberfonts.contains(fontName))
            {
                char msg[320];
                std::snprintf(msg, sizeof(msg),
                              "%s.font '%s' was not found in numberfonts "
                              "(element will be skipped at runtime)",
                              path.c_str(), fontName.c_str());
                warning(false, msg);
            }
        }

        if(type == ETYPE_GRAPHIC && elem.contains("patch") && elem["patch"].is_string())
        {
            const std::string patchName = elem["patch"].get<std::string>();

            if(W_CheckNumForName(patchName.c_str()) == -1)
            {
                char msg[320];
                std::snprintf(msg, sizeof(msg),
                              "%s.patch '%s' was not found "
                              "(element will be skipped at runtime)",
                              path.c_str(), patchName.c_str());
                warning(false, msg);
            }
        }
        else if(type == ETYPE_ANIMATION && elem.contains("frames") && elem["frames"].is_array())
        {
            const auto &frames = elem["frames"];
            for(size_t fi = 0; fi < frames.size(); ++fi)
            {
                if(!frames[fi].is_object() || !frames[fi].contains("patch") || !frames[fi]["patch"].is_string())
                    continue;

                const std::string patchName = frames[fi]["patch"].get<std::string>();

                if(W_CheckNumForName(patchName.c_str()) == -1)
                {
                    char msg[352];
                    std::snprintf(msg, sizeof(msg),
                                  "%s.frames[%zu].patch '%s' was not found "
                                  "(that frame will be skipped at runtime)",
                                  path.c_str(), fi, patchName.c_str());
                    warning(false, msg);
                }
            }
        }
    }

    if(elem.contains("children") && elem["children"].is_array())
    {
        for(size_t i = 0; i < elem["children"].size(); ++i)
        {
            char childPath[320];
            std::snprintf(childPath, sizeof(childPath), "%s.children[%zu]", path.c_str(), i);
            ID24_WarnUnresolvedElementResourcesRecursive(elem["children"][i], childPath, numberfonts, warning);
        }
    }
}

// Validates a single element node recursively (including children).
static bool ID24_ValidateElementNodeRecursive(const nlohmann::json &elem, const std::string &path,
                                              jsonWarning_t warning)
{
    if(!elem.is_object())
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s must be an object", path.c_str());
        warning(true, msg);
        return false;
    }

    if(!elem.contains("type") || !elem["type"].is_string())
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s.type must be a string", path.c_str());
        warning(true, msg);
        return false;
    }

    const std::string type = elem["type"].get<std::string>();

    if(type == ETYPE_GRAPHIC)
    {
        if(!elem.contains("patch") || !elem["patch"].is_string())
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.patch must be a string (required for type 'graphic')", path.c_str());
            warning(true, msg);
            return false;
        }

        const std::string patchName = elem["patch"].get<std::string>();
        if(patchName.empty() || ID24_IsBlankString(patchName))
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.patch must not be empty", path.c_str());
            warning(true, msg);
            return false;
        }
    }
    else if(type == ETYPE_NUMBER || type == ETYPE_PERCENT)
    {
        if(!elem.contains("font") || !elem["font"].is_string())
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.font must be a string (required for type '%s')", path.c_str(),
                          type.c_str());
            warning(true, msg);
            return false;
        }

        const std::string fontName = elem["font"].get<std::string>();
        if(fontName.empty() || ID24_IsBlankString(fontName))
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.font must not be empty", path.c_str());
            warning(true, msg);
            return false;
        }

        if(!elem.contains("valuetype") || !elem["valuetype"].is_string())
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.valuetype must be a string (required for type '%s')", path.c_str(),
                          type.c_str());
            warning(true, msg);
            return false;
        }

        if(elem.contains("maxlength"))
        {
            if(!elem["maxlength"].is_number_integer())
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.maxlength must be an integer if present", path.c_str());
                warning(true, msg);
                return false;
            }

            const int maxLength = elem["maxlength"].get<int>();
            if(maxLength < 0)
            {
                char msg[320];
                std::snprintf(msg, sizeof(msg), "%s.maxlength (%d) is negative; runtime will treat it as unlimited",
                              path.c_str(), maxLength);
                warning(false, msg);
            }
        }

        const std::string valueType = elem["valuetype"].get<std::string>();

        bool knownValueType =
            (valueType == "health" || valueType == "armor" || valueType == "totalfrags" || valueType == "readyammo" ||
             valueType == "totalreadyammo" || valueType == "weaponammo" || valueType == "weaponmaxammo");

        if(!knownValueType)
        {
            for(int i = 0; i < 4 && !knownValueType; ++i)
            {
                char vtname[16];

                std::snprintf(vtname, sizeof(vtname), "ammocount%d", i);
                if(valueType == vtname)
                    knownValueType = true;

                std::snprintf(vtname, sizeof(vtname), "maxammocount%d", i);
                if(valueType == vtname)
                    knownValueType = true;
            }
        }

        if(!knownValueType)
        {
            char msg[320];
            std::snprintf(msg, sizeof(msg), "%s.valuetype '%s' is unknown", path.c_str(), valueType.c_str());
            warning(true, msg);
            return false;
        }

        if(valueType == "weaponammo" || valueType == "weaponmaxammo")
        {
            if(!elem.contains("weaponnumber") || !elem["weaponnumber"].is_number_integer())
            {
                char msg[320];
                std::snprintf(msg, sizeof(msg), "%s.valuetype '%s' requires weaponnumber:integer", path.c_str(),
                              valueType.c_str());
                warning(true, msg);
                return false;
            }

            if(elem["weaponnumber"].get<int>() < 0)
            {
                char msg[320];
                std::snprintf(msg, sizeof(msg), "%s.weaponnumber (%d) must be >= 0 for valuetype '%s'", path.c_str(),
                              elem["weaponnumber"].get<int>(), valueType.c_str());
                warning(true, msg);
                return false;
            }
        }
    }
    else if(type == ETYPE_ANIMATION)
    {
        if(!elem.contains("frames") || !elem["frames"].is_array())
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.frames must be an array (required for type 'animation')", path.c_str());
            warning(true, msg);
            return false;
        }

        const auto &frames = elem["frames"];
        if(frames.empty())
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.frames must not be an empty array", path.c_str());
            warning(true, msg);
            return false;
        }

        for(size_t fi = 0; fi < frames.size(); ++fi)
        {
            const auto &frame = frames[fi];

            if(!frame.is_object())
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.frames[%zu] must be an object", path.c_str(), fi);
                warning(true, msg);
                return false;
            }

            static const char *const frameKeys[] = { "patch", "duration" };
            char                     fpath[320];
            std::snprintf(fpath, sizeof(fpath), "%s.frames[%zu]", path.c_str(), fi);
            if(!ID24_ValidateObjectKeysStrict(frame, fpath, frameKeys, earrlen(frameKeys), warning))
                return false;

            if(!frame.contains("patch") || !frame["patch"].is_string())
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.frames[%zu].patch must be a string", path.c_str(), fi);
                warning(true, msg);
                return false;
            }

            if(frame.contains("duration"))
            {
                if(!frame["duration"].is_number_integer() || frame["duration"].get<int>() < 0)
                {
                    char msg[256];
                    std::snprintf(msg, sizeof(msg), "%s.frames[%zu].duration must be a non-negative integer if present",
                                  path.c_str(), fi);
                    warning(true, msg);
                    return false;
                }
            }
        }
    }
    else if(type == ETYPE_CANVAS)
    {
        // Spec: canvas is an empty container for children; no type-specific fields required.
    }
    else if(type != ETYPE_FACE && type != ETYPE_FACEBACKGROUND)
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s: unknown element type '%s'", path.c_str(), type.c_str());
        warning(true, msg);
        return false;
    }

    if(elem.contains("conditions"))
    {
        if(elem["conditions"].is_null())
        {
            // Spec: null means "zero conditions" (allowed)
        }
        else
        {
            if(!elem["conditions"].is_array())
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.conditions must be an array or null", path.c_str());
                warning(true, msg);
                return false;
            }

            if(elem["conditions"].empty())
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.conditions must not be an empty array", path.c_str());
                warning(true, msg);
                return false;
            }

            const auto &conds = elem["conditions"];
            for(size_t k = 0; k < conds.size(); ++k)
            {
                if(!conds[k].is_object())
                {
                    char msg[256];
                    std::snprintf(msg, sizeof(msg), "%s.conditions[%zu] must be an object", path.c_str(), k);
                    warning(true, msg);
                    return false;
                }

                if(!conds[k].contains("conditiontype") || !conds[k]["conditiontype"].is_string())
                {
                    char msg[256];
                    std::snprintf(msg, sizeof(msg), "%s.conditions[%zu].conditiontype must be a string", path.c_str(),
                                  k);
                    warning(true, msg);
                    return false;
                }

                char cpath[320];
                std::snprintf(cpath, sizeof(cpath), "%s.conditions[%zu]", path.c_str(), k);
                if(!ID24_ValidateConvertedConditionPayload(conds[k], cpath, warning))
                    return false;
            }
        }
    }

    if(elem.contains("tranmap"))
    {
        if(!elem["tranmap"].is_null() && !elem["tranmap"].is_string())
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.tranmap must be a string or null", path.c_str());
            warning(true, msg);
            return false;
        }

        if(elem["tranmap"].is_string())
        {
            const std::string v = elem["tranmap"].get<std::string>();
            if(v.empty() || ID24_IsBlankString(v))
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.tranmap must not be empty", path.c_str());
                warning(true, msg);
                return false;
            }
        }
    }

    if(elem.contains("translation"))
    {
        if(!elem["translation"].is_null() && !elem["translation"].is_string())
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.translation must be a string or null", path.c_str());
            warning(true, msg);
            return false;
        }

        if(elem["translation"].is_string())
        {
            const std::string v = elem["translation"].get<std::string>();
            if(v.empty() || ID24_IsBlankString(v))
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.translation must not be empty", path.c_str());
                warning(true, msg);
                return false;
            }
        }
    }

    if(elem.contains("clipping"))
    {
        if(!elem["clipping"].is_object())
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.clipping must be an object", path.c_str());
            warning(true, msg);
            return false;
        }

        const auto &clip = elem["clipping"];

        static const char *const clipKeys[] = { "x", "y", "width", "height" };
        const std::string        clipPath   = path + ".clipping";
        if(!ID24_ValidateObjectKeysStrict(clip, clipPath, clipKeys, earrlen(clipKeys), warning))
            return false;

        const char *const clipFields[] = { "x", "y", "width", "height" };
        for(const char *field : clipFields)
        {
            if(clip.contains(field) && !clip[field].is_number_integer())
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.clipping.%s must be an integer if present", path.c_str(), field);
                warning(true, msg);
                return false;
            }
        }

        // Best-effort diagnostics: runtime will clamp clipping to virtual 320x200.
        const int cx = (clip.contains("x") && clip["x"].is_number_integer()) ? clip["x"].get<int>() : 0;
        const int cy = (clip.contains("y") && clip["y"].is_number_integer()) ? clip["y"].get<int>() : 0;
        const int cw = (clip.contains("width") && clip["width"].is_number_integer()) ? clip["width"].get<int>() :
                                                                                       SBARDEF_VIRTUAL_WIDTH;
        const int ch = (clip.contains("height") && clip["height"].is_number_integer()) ? clip["height"].get<int>() :
                                                                                         SBARDEF_VIRTUAL_HEIGHT;

        if(cw <= 0 || ch <= 0)
        {
            char msg[320];
            std::snprintf(msg, sizeof(msg), "%s.clipping has non-positive size (%d x %d)", path.c_str(), cw, ch);
            warning(true, msg);
            return false;
        }

        if(cx < 0 || cy < 0 || cx >= SBARDEF_VIRTUAL_WIDTH || cy >= SBARDEF_VIRTUAL_HEIGHT)
        {
            char msg[320];
            std::snprintf(msg, sizeof(msg), "%s.clipping origin (%d,%d) is outside virtual bounds [0..%d]x[0..%d]",
                          path.c_str(), cx, cy, SBARDEF_VIRTUAL_WIDTH - 1, SBARDEF_VIRTUAL_HEIGHT - 1);
            warning(true, msg);
            return false;
        }

        const long long rx2 = static_cast<long long>(cx) + static_cast<long long>(cw);
        const long long ry2 = static_cast<long long>(cy) + static_cast<long long>(ch);

        if(rx2 > SBARDEF_VIRTUAL_WIDTH || ry2 > SBARDEF_VIRTUAL_HEIGHT)
        {
            char msg[352];
            std::snprintf(msg, sizeof(msg), "%s.clipping rect (%d,%d,%d,%d) must be fully inside virtual 320x200",
                          path.c_str(), cx, cy, cw, ch);
            warning(true, msg);
            return false;
        }
    }

    if(elem.contains("alignment"))
    {
        if(elem["alignment"].is_null())
        {
            // Spec: null means "no alignment" (allowed)
        }
        else if(!elem["alignment"].is_object())
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.alignment must be an object or null", path.c_str());
            warning(true, msg);
            return false;
        }
        else
        {
            if(!ID24_ValidateAlignmentObject(elem["alignment"], path + ".alignment", warning))
                return false;
        }
    }

    if(elem.contains("children"))
    {
        if(elem["children"].is_null())
        {
            // Spec: null means "no children" (allowed)
        }
        else
        {
            if(!elem["children"].is_array())
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.children must be an array or null", path.c_str());
                warning(true, msg);
                return false;
            }

            if(elem["children"].empty())
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.children must not be an empty array", path.c_str());
                warning(true, msg);
                return false;
            }

            for(size_t k = 0; k < elem["children"].size(); ++k)
            {
                char childPath[320];
                std::snprintf(childPath, sizeof(childPath), "%s.children[%zu]", path.c_str(), k);
                if(!ID24_ValidateElementNodeRecursive(elem["children"][k], childPath, warning))
                    return false;
            }
        }
    }

    return true;
}

static bool ID24_ConvertConditionSpec(const nlohmann::json &inCond, nlohmann::json &outCond, const std::string &path,
                                      jsonWarning_t warning)
{
    if(!inCond.is_object())
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s must be an object", path.c_str());
        warning(true, msg);
        return false;
    }

    // Strict schema: only condition + param.
    static const char *const condKeys[] = { "condition", "param" };
    if(!ID24_ValidateObjectKeysStrict(inCond, path, condKeys, earrlen(condKeys), warning))
        return false;

    if(!inCond.contains("condition") || !inCond["condition"].is_number_integer())
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s.condition must be an integer", path.c_str());
        warning(true, msg);
        return false;
    }

    if(!inCond.contains("param") || !inCond["param"].is_number_integer())
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s.param must be an integer", path.c_str());
        warning(true, msg);
        return false;
    }

    const int condType = inCond["condition"].get<int>();
    const int param    = inCond["param"].get<int>();

    outCond = nlohmann::json::object();

    if(condType == 0)
    {
        outCond["conditiontype"] = "weaponowned";
        outCond["weaponnumber"]  = param;
    }
    else if(condType == 1)
    {
        outCond["conditiontype"] = "selectedweapon";
        outCond["weaponnumber"]  = param;
    }
    else if(condType == 2)
    {
        outCond["conditiontype"] = "weaponnotselected";
        outCond["weaponnumber"]  = param;
    }
    else if(condType == 3)
    {
        outCond["conditiontype"] = "weaponhasammo";
        outCond["weaponnumber"]  = param;
    }
    else if(condType == 4)
    {
        outCond["conditiontype"] = "selectedweaponhasammo";
    }
    else if(condType == 5)
    {
        if(param < 0 || param > 3)
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg),
                          "%s.param (%d) must be in [0, 3] for condition 5 (selected weapon ammo type)", path.c_str(),
                          param);
            warning(true, msg);
            return false;
        }

        outCond["conditiontype"] = "selectedweaponammotype";
        outCond["ammotype"]      = param;
    }
    else if(condType == 6)
    {
        outCond["conditiontype"] = "weaponslotowned";
        outCond["slot"]          = param;
    }
    else if(condType == 7)
    {
        outCond["conditiontype"] = "weaponslotnotowned";
        outCond["slot"]          = param;
    }
    else if(condType == 8)
    {
        outCond["conditiontype"] = "weaponslotselected";
        outCond["slot"]          = param;
    }
    else if(condType == 9)
    {
        outCond["conditiontype"] = "weaponslotnotselected";
        outCond["slot"]          = param;
    }
    else if(condType == 10)
    {
        outCond["conditiontype"] = "itemowned";
        outCond["itemtype"]      = param;
    }
    else if(condType == 11)
    {
        outCond["conditiontype"] = "itemnotowned";
        outCond["itemtype"]      = param;
    }
    else if(condType == 12)
    {
        if(param < 0)
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg),
                          "%s.param (%d) must be >= 0 for condition 12 (game version >= feature level)", path.c_str(),
                          param);
            warning(true, msg);
            return false;
        }

        outCond["conditiontype"] = "gameversionge";
        outCond["featurelevel"]  = param;
    }
    else if(condType == 13)
    {
        if(param < 0)
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg),
                          "%s.param (%d) must be >= 0 for condition 13 (game version < feature level)", path.c_str(),
                          param);
            warning(true, msg);
            return false;
        }

        outCond["conditiontype"] = "gameversionlt";
        outCond["featurelevel"]  = param;
    }
    else if(condType == 14)
    {
        if(param < 0 || param > 2)
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.param (%d) must be in [0, 2] for condition 14 (session type)",
                          path.c_str(), param);
            warning(true, msg);
            return false;
        }

        outCond["conditiontype"] = "gametype";
        if(param == 0)
            outCond["gametype"] = "singleplayer";
        else if(param == 1)
            outCond["gametype"] = "cooperative";
        else if(param == 2)
            outCond["gametype"] = "deathmatch";
        else
            outCond["gametype"] = "__invalid__";
    }
    else if(condType == 15)
    {
        if(param < 0 || param > 2)
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.param (%d) must be in [0, 2] for condition 15 (session type)",
                          path.c_str(), param);
            warning(true, msg);
            return false;
        }

        outCond["conditiontype"] = "gametypenotequal";
        if(param == 0)
            outCond["gametype"] = "singleplayer";
        else if(param == 1)
            outCond["gametype"] = "cooperative";
        else if(param == 2)
            outCond["gametype"] = "deathmatch";
        else
            outCond["gametype"] = "__invalid__";
    }
    else if(condType == 16)
    {
        if(param < 0)
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.param (%d) must be >= 0 for condition 16 (game mode equal)",
                          path.c_str(), param);
            warning(true, msg);
            return false;
        }

        outCond["conditiontype"] = "gamemode";
        outCond["gamemode"]      = param;
    }
    else if(condType == 17)
    {
        if(param < 0)
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.param (%d) must be >= 0 for condition 17 (game mode not equal)",
                          path.c_str(), param);
            warning(true, msg);
            return false;
        }

        outCond["conditiontype"] = "gamemodenotequal";
        outCond["gamemode"]      = param;
    }
    else if(condType == 18)
    {
        if(param < 0 || param > 1)
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.param (%d) must be in [0, 1] for condition 18 (hud mode)", path.c_str(),
                          param);
            warning(true, msg);
            return false;
        }

        outCond["conditiontype"] = "hudmode";
        outCond["hudmode"]       = param;
    }
    else
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s.condition (%d) is unsupported", path.c_str(), condType);
        warning(true, msg);
        return false;
    }

    if(!ID24_ValidateConvertedConditionPayload(outCond, path, warning))
        return false;

    return true;
}

static bool ID24_ValidateElementPayloadKeys(const nlohmann::json &payload, const std::string &path,
                                            const char *const *allowedKeys, size_t allowedCount, jsonWarning_t warning)
{
    return ID24_ValidateObjectKeysStrict(payload, path, allowedKeys, allowedCount, warning);
}

static bool ID24_ConvertElementSpec(const nlohmann::json &inElem, nlohmann::json &outElem, const std::string &path,
                                    jsonWarning_t warning);

static bool ID24_ConvertChildrenSpec(const nlohmann::json &children, nlohmann::json &outChildren,
                                     const std::string &path, jsonWarning_t warning)
{
    if(children.is_null())
    {
        outChildren = nullptr;
        return true;
    }

    if(!children.is_array())
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s must be an array or null", path.c_str());
        warning(true, msg);
        return false;
    }

    if(children.empty())
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s must not be an empty array", path.c_str());
        warning(true, msg);
        return false;
    }

    outChildren = nlohmann::json::array();
    for(size_t i = 0; i < children.size(); ++i)
    {
        nlohmann::json childOut;
        char           childPath[320];
        std::snprintf(childPath, sizeof(childPath), "%s[%zu]", path.c_str(), i);

        if(!ID24_ConvertElementSpec(children[i], childOut, childPath, warning))
            return false;

        outChildren.push_back(childOut);
    }
    return true;
}

static bool ID24_ConvertElementSpec(const nlohmann::json &inElem, nlohmann::json &outElem, const std::string &path,
                                    jsonWarning_t warning)
{
    if(!inElem.is_object())
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s must be an object", path.c_str());
        warning(true, msg);
        return false;
    }

    static const char *const types[] = {
        "canvas", "graphic", "animation", "face", "facebackground", "number", "percent"
    };

    // Strict schema: element object may contain only known type keys.
    if(!ID24_ValidateObjectKeysStrict(inElem, path, types, earrlen(types), warning))
        return false;

    const char    *pickedType = nullptr;
    nlohmann::json payload;
    int            foundTypeCount = 0;

    for(const char *t : types)
    {
        if(inElem.contains(t))
        {
            ++foundTypeCount;
            if(!pickedType)
            {
                pickedType = t;
                payload    = inElem[t];
            }
        }
    }

    if(!pickedType || !payload.is_object())
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "%s must contain one valid element type object", path.c_str());
        warning(true, msg);
        return false;
    }

    // Spec: only the first defined element type is considered; the rest are ignored.
    if(foundTypeCount > 1)
    {
        char msg[352];
        std::snprintf(msg, sizeof(msg),
                      "%s defines multiple element types (%d); only the first ('%s') will be used, others ignored",
                      path.c_str(), foundTypeCount, pickedType);
        warning(false, msg);
    }

    const bool hasSpecNumberType = payload.contains("type") && payload["type"].is_number_integer();
    const int  specNumberType    = hasSpecNumberType ? payload["type"].get<int>() : -1;
    const int  specParam =
        (payload.contains("param") && payload["param"].is_number_integer()) ? payload["param"].get<int>() : 0;

    outElem = payload;

    const std::string pickedTypeStr  = pickedType;
    const std::string pickedTypePath = path + "." + pickedTypeStr;

    static const char *const commonKeys[] = {
        "x", "y", "alignment", "tranmap", "translation", "conditions", "children"
    };

    if(pickedTypeStr == "canvas" || pickedTypeStr == "face" || pickedTypeStr == "facebackground")
    {
        if(!ID24_ValidateElementPayloadKeys(outElem, pickedTypePath, commonKeys, earrlen(commonKeys), warning))
            return false;
    }
    else if(pickedTypeStr == "graphic")
    {
        static const char *const keys[] = { "x",           "y",          "alignment", "tranmap",
                                            "translation", "conditions", "children",  "patch" };
        if(!ID24_ValidateElementPayloadKeys(outElem, pickedTypePath, keys, earrlen(keys), warning))
            return false;
    }
    else if(pickedTypeStr == "animation")
    {
        static const char *const keys[] = { "x",           "y",          "alignment", "tranmap",
                                            "translation", "conditions", "children",  "frames" };
        if(!ID24_ValidateElementPayloadKeys(outElem, pickedTypePath, keys, earrlen(keys), warning))
            return false;
    }
    else if(pickedTypeStr == "number" || pickedTypeStr == "percent")
    {
        static const char *const keys[] = { "x",        "y",    "alignment", "tranmap", "translation", "conditions",
                                            "children", "font", "type",      "param",   "maxlength" };
        if(!ID24_ValidateElementPayloadKeys(outElem, pickedTypePath, keys, earrlen(keys), warning))
            return false;
    }

    // alignment: spec bitfield -> internal object { horizontal, vertical }.
    if(outElem.contains("alignment"))
    {
        if(outElem["alignment"].is_number_integer())
        {
            const int a = outElem["alignment"].get<int>();

            // Best-effort mapping:
            // bits 0..1: horizontal (0=left, 1=center, 2=right)
            // bits 2..3: vertical   (0=top,  1=middle, 2=bottom)
            const int h = (a & 0x3);
            const int v = ((a >> 2) & 0x3);

            nlohmann::json alignObj = nlohmann::json::object();

            if(h == 0)
                alignObj["horizontal"] = HALIGN_LEFT;
            else if(h == 1)
                alignObj["horizontal"] = HALIGN_CENTER;
            else if(h == 2)
                alignObj["horizontal"] = HALIGN_RIGHT;
            else
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg),
                              "%s.alignment horizontal bits (%d) are unsupported; horizontal alignment ignored",
                              path.c_str(), h);
                warning(false, msg);
            }

            if(v == 0)
                alignObj["vertical"] = VALIGN_TOP;
            else if(v == 1)
                alignObj["vertical"] = VALIGN_MIDDLE;
            else if(v == 2)
                alignObj["vertical"] = VALIGN_BOTTOM;
            else
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg),
                              "%s.alignment vertical bits (%d) are unsupported; vertical alignment ignored",
                              path.c_str(), v);
                warning(false, msg);
            }

            if((a & ~0xF) != 0)
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.alignment has unsupported high bits (0x%X); they will be ignored",
                              path.c_str(), (a & ~0xF));
                warning(false, msg);
            }

            outElem["alignment"] = alignObj;
        }
        else if(outElem["alignment"].is_null())
        {
            // explicit no-alignment
        }
        else if(outElem["alignment"].is_object())
        {
            if(!ID24_ValidateAlignmentObject(outElem["alignment"], path + ".alignment", warning))
                return false;
        }
        else
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.alignment must be an integer bitfield, object, or null", path.c_str());
            warning(true, msg);
            return false;
        }
    }

    // animation.frames[].lump -> frames[].patch ; duration sec -> tics
    if(pickedTypeStr == "animation")
    {
        if(!outElem.contains("frames") || !outElem["frames"].is_array() || outElem["frames"].empty())
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.frames must be a non-empty array", pickedTypePath.c_str());
            warning(true, msg);
            return false;
        }

        nlohmann::json framesOut = nlohmann::json::array();
        for(size_t fi = 0; fi < outElem["frames"].size(); ++fi)
        {
            const auto &f = outElem["frames"][fi];

            if(!f.is_object())
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.frames[%zu] must be an object", pickedTypePath.c_str(), fi);
                warning(true, msg);
                return false;
            }

            static const char *const frameKeys[] = { "lump", "duration" };
            char                     p[320];
            std::snprintf(p, sizeof(p), "%s.frames[%zu]", pickedTypePath.c_str(), fi);
            if(!ID24_ValidateObjectKeysStrict(f, p, frameKeys, earrlen(frameKeys), warning))
                return false;

            if(!f.contains("lump") || !f["lump"].is_string())
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.frames[%zu].lump must be a string", pickedTypePath.c_str(), fi);
                warning(true, msg);
                return false;
            }

            if(!f.contains("duration") || !f["duration"].is_number())
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.frames[%zu].duration must be a number", pickedTypePath.c_str(), fi);
                warning(true, msg);
                return false;
            }

            const double sec = f["duration"].get<double>();
            if(sec < 0.0)
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.frames[%zu].duration must be >= 0", pickedTypePath.c_str(), fi);
                warning(true, msg);
                return false;
            }

            int tics = static_cast<int>(sec * 35.0 + 0.5);
            if(tics < 1)
                tics = 1;

            nlohmann::json fo;
            fo["patch"]    = f["lump"];
            fo["duration"] = tics;
            framesOut.push_back(fo);
        }
        outElem["frames"] = framesOut;
    }

    // number/percent: spec type(enum) -> internal valuetype(string)
    if(pickedTypeStr == "number" || pickedTypeStr == "percent")
    {
        if(!hasSpecNumberType)
        {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "%s.%s.type must be integer", path.c_str(), pickedTypeStr.c_str());
            warning(true, msg);
            return false;
        }

        std::string vt = "__unsupported__";
        if(specNumberType == 0)
            vt = "health";
        else if(specNumberType == 1)
            vt = "armor";
        else if(specNumberType == 2)
            vt = "totalfrags";
        else if(specNumberType == 3)
            vt = (specParam >= 0 && specParam <= 3) ? ("ammocount" + std::to_string(specParam)) : "__unsupported__";
        else if(specNumberType == 4)
            vt = "readyammo";
        else if(specNumberType == 5)
            vt = (specParam >= 0 && specParam <= 3) ? ("maxammocount" + std::to_string(specParam)) : "__unsupported__";
        else if(specNumberType == 6)
        {
            if(specParam >= 0)
            {
                vt                      = "weaponammo";
                outElem["weaponnumber"] = specParam;
            }
        }
        else if(specNumberType == 7)
        {
            if(specParam >= 0)
            {
                vt                      = "weaponmaxammo";
                outElem["weaponnumber"] = specParam;
            }
        }

        if(vt == "__unsupported__")
        {
            char msg[320];
            std::snprintf(msg, sizeof(msg), "%s.%s type/param combination is unsupported (type=%d, param=%d)",
                          path.c_str(), pickedTypeStr.c_str(), specNumberType, specParam);
            warning(true, msg);
            return false;
        }

        outElem["valuetype"] = vt;
    }

    // conditions
    if(outElem.contains("conditions"))
    {
        if(outElem["conditions"].is_null())
        {
            // ok
        }
        else
        {
            if(!outElem["conditions"].is_array() || outElem["conditions"].empty())
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "%s.conditions must be non-empty array or null", path.c_str());
                warning(true, msg);
                return false;
            }

            nlohmann::json condOut = nlohmann::json::array();
            for(size_t ci = 0; ci < outElem["conditions"].size(); ++ci)
            {
                nlohmann::json c;
                char           cpath[320];
                std::snprintf(cpath, sizeof(cpath), "%s.conditions[%zu]", path.c_str(), ci);
                if(!ID24_ConvertConditionSpec(outElem["conditions"][ci], c, cpath, warning))
                    return false;
                condOut.push_back(c);
            }
            outElem["conditions"] = condOut;
        }
    }

    // children
    if(outElem.contains("children"))
    {
        nlohmann::json ch;
        std::string    chPath = path + ".children";
        if(!ID24_ConvertChildrenSpec(outElem["children"], ch, chPath, warning))
            return false;
        outElem["children"] = ch;
    }

    outElem["type"] = pickedTypeStr;

    return true;
}

// JSON lump parsing function for SBARDEF: validates structure and content of the JSON data
static jsonLumpResult_e parseFunc(const nlohmann::json &data, void *, jsonWarning_t warning)
{
    if(!data.is_object())
    {
        warning(true, "data must be an object");
        return JLR_INVALID;
    }

    static const char *const rootKeys[] = { "numberfonts", "statusbars" };
    if(!ID24_ValidateObjectKeysStrict(data, "root", rootKeys, earrlen(rootKeys), warning))
        return JLR_INVALID;

    if(!data.contains("numberfonts") || !data["numberfonts"].is_array() || data["numberfonts"].empty())
    {
        warning(true, "numberfonts must be a non-empty array");
        return JLR_INVALID;
    }

    if(!data.contains("statusbars") || !data["statusbars"].is_array() || data["statusbars"].empty())
    {
        warning(true, "statusbars must be a non-empty array");
        return JLR_INVALID;
    }

    nlohmann::json normalized;
    normalized["numberfonts"] = nlohmann::json::object();
    normalized["statusbars"]  = nlohmann::json::array();

    int totalElements   = 0;
    int totalConditions = 0;

    // numberfonts: spec array -> internal object map + generated patches[10]
    for(size_t i = 0; i < data["numberfonts"].size(); ++i)
    {
        const auto &f = data["numberfonts"][i];

        if(!f.is_object())
        {
            char msg[192];
            std::snprintf(msg, sizeof(msg), "numberfonts[%zu] must be an object", i);
            warning(true, msg);
            return JLR_INVALID;
        }

        static const char *const nfKeys[] = { "name", "type", "stem" };
        char                     p[64];
        std::snprintf(p, sizeof(p), "numberfonts[%zu]", i);
        if(!ID24_ValidateObjectKeysStrict(f, p, nfKeys, earrlen(nfKeys), warning))
            return JLR_INVALID;

        if(!f.is_object() || !f.contains("name") || !f["name"].is_string() || !f.contains("type") ||
           !f["type"].is_number_integer() || !f.contains("stem") || !f["stem"].is_string())
        {
            char msg[192];
            std::snprintf(msg, sizeof(msg), "numberfonts[%zu] invalid (requires name:string,type:int,stem:string)", i);
            warning(true, msg);
            return JLR_INVALID;
        }

        const std::string name = f["name"].get<std::string>();
        const int         t    = f["type"].get<int>();
        const std::string stem = f["stem"].get<std::string>();

        if(name.empty() || ID24_IsBlankString(name))
        {
            char msg[192];
            std::snprintf(msg, sizeof(msg), "numberfonts[%zu].name must not be empty", i);
            warning(true, msg);
            return JLR_INVALID;
        }

        if(stem.empty() || ID24_IsBlankString(stem))
        {
            char msg[192];
            std::snprintf(msg, sizeof(msg), "numberfonts[%zu].stem must not be empty", i);
            warning(true, msg);
            return JLR_INVALID;
        }

        // Spec note: stems longer than 3 are allowed, but optional MINUS/PRCNT glyphs
        // may become impractical to resolve as classic suffixes.
        if(stem.size() > 3)
        {
            char msg[352];
            std::snprintf(msg, sizeof(msg),
                          "numberfonts[%zu] '%s': stem '%s' is longer than 3 characters; "
                          "this is allowed, but optional MINUS/PRCNT glyph resolution may fail",
                          i, name.c_str(), stem.c_str());
            warning(false, msg);
        }

        if(t < 0 || t > 2)
        {
            char msg[160];
            std::snprintf(msg, sizeof(msg), "numberfonts[%zu].type must be 0..2", i);
            warning(true, msg);
            return JLR_INVALID;
        }

        nlohmann::json outFont;
        if(t == 2)
            outFont["type"] = "proportional";
        else if(t == 1)
            outFont["type"] = "mono_widest";
        else
            outFont["type"] = "mono_zero";
        outFont["patches"] = nlohmann::json::array();
        for(int d = 0; d < 10; ++d)
            outFont["patches"].push_back(stem + std::to_string(d));

        // Best-effort diagnostics for missing required digit glyphs (0..9).
        // Parsing remains non-fatal; runtime loader will skip font rendering if needed.
        for(int d = 0; d < 10; ++d)
        {
            const std::string digitPatch = stem + std::to_string(d);
            if(W_CheckNumForName(digitPatch.c_str()) == -1)
            {
                char msg[320];
                std::snprintf(msg, sizeof(msg),
                              "numberfonts[%zu] '%s': required digit patch '%s' was not found "
                              "(number rendering with this font may be skipped at runtime)",
                              i, name.c_str(), digitPatch.c_str());
                warning(false, msg);
            }
        }

        // best-effort optional glyphs
        outFont["minus"]   = stem + "MINUS";
        outFont["percent"] = stem + "PRCNT";

        // Optional glyph diagnostics: non-fatal, rendering just omits missing symbol.
        if(W_CheckNumForName(outFont["minus"].get<std::string>().c_str()) == -1)
        {
            char msg[320];
            std::snprintf(msg, sizeof(msg),
                          "numberfonts[%zu] '%s': optional minus glyph '%s' was not found "
                          "(negative values will render without minus sign)",
                          i, name.c_str(), outFont["minus"].get<std::string>().c_str());
            warning(false, msg);
        }

        if(W_CheckNumForName(outFont["percent"].get<std::string>().c_str()) == -1)
        {
            char msg[320];
            std::snprintf(msg, sizeof(msg),
                          "numberfonts[%zu] '%s': optional percent glyph '%s' was not found "
                          "(percent elements will render without percent sign)",
                          i, name.c_str(), outFont["percent"].get<std::string>().c_str());
            warning(false, msg);
        }

        if(normalized["numberfonts"].contains(name))
        {
            char msg[320];
            std::snprintf(msg, sizeof(msg), "numberfonts[%zu] '%s' duplicates an earlier font name", i, name.c_str());
            warning(true, msg);
            return JLR_INVALID;
        }

        normalized["numberfonts"][name] = outFont;
    }

    // statusbars
    for(size_t bi = 0; bi < data["statusbars"].size(); ++bi)
    {
        const auto &sb = data["statusbars"][bi];

        if(!sb.is_object())
        {
            char msg[128];
            std::snprintf(msg, sizeof(msg), "statusbars[%zu] must be object", bi);
            warning(true, msg);
            return JLR_INVALID;
        }

        static const char *const sbKeys[] = { "height", "fullscreenrender", "fillflat", "children", "conditions" };
        char                     p[64];
        std::snprintf(p, sizeof(p), "statusbars[%zu]", bi);
        if(!ID24_ValidateObjectKeysStrict(sb, p, sbKeys, earrlen(sbKeys), warning))
            return JLR_INVALID;

        // strict spec checks
        if(!sb.contains("height") || !sb["height"].is_number_integer() || sb["height"].get<int>() <= 0)
        {
            char msg[160];
            std::snprintf(msg, sizeof(msg), "statusbars[%zu].height must be a positive integer", bi);
            warning(true, msg);
            return JLR_INVALID;
        }

        if(!sb.contains("fullscreenrender") || !sb["fullscreenrender"].is_boolean())
        {
            char msg[160];
            std::snprintf(msg, sizeof(msg), "statusbars[%zu].fullscreenrender must be a boolean", bi);
            warning(true, msg);
            return JLR_INVALID;
        }

        if(sb.contains("fillflat") && !sb["fillflat"].is_string())
        {
            char msg[160];
            std::snprintf(msg, sizeof(msg), "statusbars[%zu].fillflat must be a string if present", bi);
            warning(true, msg);
            return JLR_INVALID;
        }

        if(sb.contains("fillflat"))
        {
            const std::string flatName = sb["fillflat"].get<std::string>();

            if(flatName.empty() || ID24_IsBlankString(flatName))
            {
                char msg[192];
                std::snprintf(msg, sizeof(msg), "statusbars[%zu].fillflat must not be empty", bi);
                warning(true, msg);
                return JLR_INVALID;
            }

            if(W_CheckNumForNameNS(flatName.c_str(), lumpinfo_t::ns_flats) == -1)
            {
                char msg[320];
                std::snprintf(msg, sizeof(msg),
                              "statusbars[%zu].fillflat '%s' was not found in flats namespace "
                              "(engine default side fill may be used at runtime)",
                              bi, flatName.c_str());
                warning(false, msg);
            }
        }

        if(!sb.contains("children") || !sb["children"].is_array() || sb["children"].empty())
        {
            char msg[192];
            std::snprintf(msg, sizeof(msg), "statusbars[%zu].children must be a non-empty array", bi);
            warning(true, msg);
            return JLR_INVALID;
        }

        nlohmann::json outBar;
        outBar["conditions"]       = nullptr;
        outBar["elements"]         = nlohmann::json::array();
        outBar["height"]           = sb["height"];
        outBar["fullscreenrender"] = sb["fullscreenrender"];
        if(sb.contains("fillflat"))
            outBar["fillflat"] = sb["fillflat"];

        // Optional bar-level conditions (same format as element conditions).
        if(sb.contains("conditions"))
        {
            if(sb["conditions"].is_null())
            {
                outBar["conditions"] = nullptr;
            }
            else if(!sb["conditions"].is_array() || sb["conditions"].empty())
            {
                char msg[256];
                std::snprintf(msg, sizeof(msg), "statusbars[%zu].conditions must be a non-empty array or null", bi);
                warning(true, msg);
                return JLR_INVALID;
            }
            else
            {
                nlohmann::json barCondOut = nlohmann::json::array();
                for(size_t ci = 0; ci < sb["conditions"].size(); ++ci)
                {
                    nlohmann::json c;
                    char           cpath[320];
                    std::snprintf(cpath, sizeof(cpath), "statusbars[%zu].conditions[%zu]", bi, ci);

                    if(!ID24_ConvertConditionSpec(sb["conditions"][ci], c, cpath, warning))
                        return JLR_INVALID;

                    barCondOut.push_back(c);
                }
                outBar["conditions"]  = barCondOut;
                totalConditions      += static_cast<int>(barCondOut.size());
            }
        }

        nlohmann::json convertedChildren;
        {
            std::string p = "statusbars[" + std::to_string(bi) + "].children";
            if(!ID24_ConvertChildrenSpec(sb["children"], convertedChildren, p, warning))
                return JLR_INVALID;
        }

        const int  barHeight        = sb["height"].get<int>();
        const bool fullscreenRender = sb["fullscreenrender"].get<bool>();
        const int  maxY             = fullscreenRender ? SBARDEF_VIRTUAL_HEIGHT : barHeight;

        if(convertedChildren.is_array())
        {
            for(size_t ei = 0; ei < convertedChildren.size(); ++ei)
            {
                char elemPath[320];
                std::snprintf(elemPath, sizeof(elemPath), "statusbars[%zu].children[%zu]", bi, ei);

                // Full recursive schema validation (types/fields/conditions/clipping/children shape)
                if(!ID24_ValidateElementNodeRecursive(convertedChildren[ei], elemPath, warning))
                    return JLR_INVALID;

                // Coordinate-range validation in current bar virtual space
                if(!ID24_ValidateElementCoordsRecursive(convertedChildren[ei], elemPath, maxY, warning))
                    return JLR_INVALID;

                // Best-effort diagnostics for unresolved named resources.
                ID24_WarnUnresolvedElementResourcesRecursive(convertedChildren[ei], elemPath, normalized["numberfonts"],
                                                             warning);

                outBar["elements"].push_back(convertedChildren[ei]);
                totalElements   += ID24_CountElementTreeNodes(convertedChildren[ei]);
                totalConditions += ID24_CountElementTreeConditions(convertedChildren[ei]);
            }
        }

        normalized["statusbars"].push_back(outBar);
    }

    // Reference note: demo loops usually expect the last statusbar to be fullscreen.
    if(normalized["statusbars"].is_array() && !normalized["statusbars"].empty())
    {
        const auto &lastBar = normalized["statusbars"].back();

        if(!lastBar.contains("fullscreenrender") || !lastBar["fullscreenrender"].is_boolean() ||
           !lastBar["fullscreenrender"].get<bool>())
        {
            warning(false, "reference note: last statusbar is not fullscreen; demo playback setups usually expect a "
                           "fullscreen tail entry");
        }
    }

    g_statusbarCount      = static_cast<int>(normalized["statusbars"].size());
    g_numberFontCount     = static_cast<int>(normalized["numberfonts"].size());
    g_totalElementCount   = totalElements;
    g_totalConditionCount = totalConditions;
    g_sbardefData         = normalized;

    return JLR_OK;
}

// Resets SBARDEF state to legacy defaults (no SBARDEF loaded)
void ID24_ResetSBARDEF()
{
    g_hasSBARDEF                   = false;
    g_barIndex                     = 0;
    g_lastScreenBlocks             = -1;
    g_statusbarCount               = 0;
    g_numberFontCount              = 0;
    g_totalElementCount            = 0;
    g_totalConditionCount          = 0;
    g_runtimeTics                  = 0;
    g_drawActiveAnnounced          = false;
    g_lastLoggedBarIndex           = -1;
    g_warnedTranmapNameIgnored     = false;
    g_activeElementCount           = 0;
    g_activeConditionCount         = 0;
    g_activeCacheValid             = false;
    g_runtimeCandidateElementCount = 0;
    g_runtimeEligibleElementCount  = 0;
    g_runtimeBarEligible           = false;
    g_lastDrawBarEligible          = false;
    g_lastDrawBarEligibleInit      = false;
    g_warnedActiveBarInvalid       = false;
    g_sbardefData                  = nlohmann::json();
}

// 35 tics runtime update hook for SBARDEF logic
void ID24_Ticker()
{
    if(!g_hasSBARDEF)
        return;

    ++g_runtimeTics;

    // 35 tics runtime pass: rebuild candidate/eligible counters
    ID24_RebuildRuntimeCandidateCache();
}

// Returns whether a valid SBARDEF was loaded, indicating that
// the custom status bar should be used instead of the legacy one
bool ID24_HasSBARDEF()
{
    return g_hasSBARDEF;
}

// Returns true if SBARDEF is loaded and there is at least one selectable statusbar definition
bool ID24_HasActiveStatusBar()
{
    return g_hasSBARDEF && g_statusbarCount > 0;
}

// Returns number of parsed statusbars from active SBARDEF (0 if none)
int ID24_GetSBARDEFStatusBarCount()
{
    return g_statusbarCount;
}

// Returns parsed numberfonts count from active SBARDEF (0 if none)
int ID24_GetSBARDEFNumberFontCount()
{
    return g_numberFontCount;
}

// Returns total parsed elements count from active SBARDEF (0 if none)
int ID24_GetSBARDEFTotalElementCount()
{
    return g_totalElementCount;
}

// Returns total parsed conditions count from active SBARDEF (0 if none)
int ID24_GetSBARDEFTotalConditionCount()
{
    return g_totalConditionCount;
}

// Returns number of elements in currently active statusbar definition
// (0 if no active bar or invalid data)
int ID24_GetSBARDEFActiveElementCount()
{
    return g_activeElementCount;
}

// Returns number of conditions in currently active statusbar definition
// (0 if no active bar or invalid data)
int ID24_GetSBARDEFActiveConditionCount()
{
    return g_activeConditionCount;
}

// Returns number of runtime candidate elements in currently active statusbar
// definition (0 if no active bar or invalid data)
int ID24_GetSBARDEFRuntimeCandidateElementCount()
{
    return g_runtimeCandidateElementCount;
}

// Returns number of runtime eligible elements in currently active statusbar definition
int ID24_GetSBARDEFRuntimeEligibleElementCount()
{
    return g_runtimeEligibleElementCount;
}

// Returns true if currently active statusbar definition is eligible for runtime drawing
bool ID24_IsActiveStatusBarRuntimeEligible()
{
    return g_runtimeBarEligible;
}

// Returns current SBARDEF runtime tics (35Hz), 0 if inactive
unsigned int ID24_GetSBARDEFRuntimeTics()
{
    return g_runtimeTics;
}

// Returns the virtual width of the SBARDEF coordinate space (constant)
int ID24_GetSBARDEFVirtualWidth()
{
    return SBARDEF_VIRTUAL_WIDTH;
}

// Returns the virtual height of the SBARDEF coordinate space (constant)
int ID24_GetSBARDEFVirtualHeight()
{
    return SBARDEF_VIRTUAL_HEIGHT;
}

// Spec rule: barindex = max(screenblocks - 10, 0)
void ID24_UpdateSBARDEFBarIndex(int screenblocks)
{
    g_lastScreenBlocks = screenblocks;

    if(!ID24_HasActiveStatusBar())
    {
        if(g_barIndex != 0 || !g_activeCacheValid)
        {
            g_barIndex = 0;
            ID24_RebuildActiveBarCache();
        }

        ID24_RebuildRuntimeCandidateCache();
        return;
    }

    int barindex = (screenblocks > 10) ? (screenblocks - 10) : 0;

    if(barindex >= g_statusbarCount)
        barindex = g_statusbarCount - 1;

    if(g_barIndex != barindex || !g_activeCacheValid)
    {
        g_barIndex = barindex;
        ID24_RebuildActiveBarCache();
    }

    ID24_RebuildRuntimeCandidateCache();
}

// Returns the current SBARDEF bar index, which determines which
// status bar definition to use based on screenblocks
int ID24_GetSBARDEFBarIndex()
{
    return g_barIndex;
}

// ===========================================================================
// Element rendering
// ===========================================================================

// Helper: read integer field "x" or "y" from element JSON, default 0
static int ID24_ElemInt(const nlohmann::json &elem, const char *key)
{
    return (elem.contains(key) && elem[key].is_number_integer()) ? elem[key].get<int>() : 0;
}

// Computes the draw X coordinate for V_DrawPatch given a virtual X and halign.
// V_DrawPatch places the patch origin (leftoffset, topoffset) at (x, y), so
// to anchor a specific edge/center we adjust by offsetting against leftoffset.
static int ID24_ComputeAlignedX(int x, const std::string &halign, const patch_t *patch)
{
    if(halign == HALIGN_LEFT)
        return x + patch->leftoffset;
    if(halign == HALIGN_CENTER)
        return x + patch->leftoffset - patch->width / 2;
    if(halign == HALIGN_RIGHT)
        return x + patch->leftoffset - patch->width;
    // Unknown alignment: pass through (vanilla origin-based behaviour)
    return x;
}

// Computes the draw Y coordinate for V_DrawPatch given a virtual Y and valign.
static int ID24_ComputeAlignedY(int y, const std::string &valign, const patch_t *patch)
{
    if(valign == VALIGN_TOP)
        return y + patch->topoffset;
    if(valign == VALIGN_MIDDLE)
        return y + patch->topoffset - patch->height / 2;
    if(valign == VALIGN_BOTTOM)
        return y + patch->topoffset - patch->height;
    // Unknown alignment: pass through
    return y;
}

// Resolves optional SBARDEF "translation" field to an engine translation table.
// Returns nullptr when translation is absent/invalid/unresolved.
static byte *ID24_ResolveElementTranslation(const nlohmann::json &elem)
{
    if(!elem.contains("translation") || elem["translation"].is_null())
        return nullptr;

    if(!elem["translation"].is_string())
        return nullptr;

    const std::string name = elem["translation"].get<std::string>();
    const int         tr   = R_TranslationNumForName(name.c_str());

    if(tr <= 0)
        return nullptr;

    return translationtables[tr - 1];
}

// Default translucency for SBARDEF tranmap-based drawing.
// V_DrawPatchTL uses alpha level, not a named TRANMAP lump.
static constexpr int ID24_TRANMAP_DEFAULT_ALPHA = (FRACUNIT * 2) / 3;

// Returns true when element requests tranmap rendering.
static bool ID24_HasElementTranmap(const nlohmann::json &elem)
{
    return elem.contains("tranmap") && elem["tranmap"].is_string();
}

static void ID24_WarnTranmapNameIgnored(const nlohmann::json &elem)
{
    if(g_warnedTranmapNameIgnored)
        return;

    if(!elem.contains("tranmap") || !elem["tranmap"].is_string())
        return;

    const std::string name = elem["tranmap"].get<std::string>();

    usermsg("SBARDEF WARN: tranmap '%s' requested, but named tranmap selection is not supported; "
            "using default translucency",
            name.c_str());

    g_warnedTranmapNameIgnored = true;
}

// Per-draw context: target buffer and virtual-coordinate origin.
// When an element has a "clipping" object, buf points to a temporary scaled
// sub-buffer of subscreen43 covering only the clip rectangle.
// The caller must call V_UnsetScaling(ctx.buf) when ctx.buf != &subscreen43.
struct ID24_DrawCtx
{
    VBuffer *buf; // target buffer
    int      ox;  // virtual clip origin X (subtract from element x to get buffer-local x)
    int      oy;  // virtual clip origin Y (subtract from element y to get buffer-local y)
};

// Draws a patch with optional translation/tranmap effects from element fields.
static void ID24_DrawPatchWithElementFx(const nlohmann::json &elem, const ID24_DrawCtx &ctx, patch_t *patch, int drawX,
                                        int drawY)
{
    byte *translation = ID24_ResolveElementTranslation(elem);

    if(ID24_HasElementTranmap(elem))
    {
        ID24_WarnTranmapNameIgnored(elem);

        // Current renderer API does not select a named tranmap per draw call,
        // so "tranmap" acts as an enable flag for translucent drawing.
        V_DrawPatchTL(drawX, drawY, ctx.buf, patch, translation, ID24_TRANMAP_DEFAULT_ALPHA);
        return;
    }

    if(translation)
        V_DrawPatchTranslated(drawX, drawY, ctx.buf, patch, translation, false);
    else
        V_DrawPatch(drawX, drawY, ctx.buf, patch);
}

// Applies the optional "alignment" object from an element JSON node to (x, y) in-place.
// No-op if the "alignment" key is absent or malformed.
static void ID24_ApplyElementAlignment(const nlohmann::json &elem, const patch_t *patch, int &x, int &y)
{
    if(!elem.contains("alignment") || !elem["alignment"].is_object())
        return;

    const auto &align = elem["alignment"];

    if(align.contains("horizontal") && align["horizontal"].is_string())
        x = ID24_ComputeAlignedX(x, align["horizontal"].get<std::string>(), patch);

    if(align.contains("vertical") && align["vertical"].is_string())
        y = ID24_ComputeAlignedY(y, align["vertical"].get<std::string>(), patch);
}

// ===========================================================================
// Draw context (clipping support)
// ===========================================================================

static int ID24_GetActiveBarVirtualHeight();
static int ID24_GetActiveBarOriginY();

// Builds a draw context for an element, optionally setting up a clip sub-buffer.
// clipBuf is initialised in-place if clipping is active; it must outlive the returned ctx.
static ID24_DrawCtx ID24_MakeDrawCtx(const nlohmann::json &elem, VBuffer &clipBuf)
{
    if(!subscreen43.scaled || !elem.contains("clipping") || !elem["clipping"].is_object())
        return { &subscreen43, 0, 0 };

    const auto &clip = elem["clipping"];

    const int barOriginY     = ID24_GetActiveBarOriginY();
    const int virtualHeight  = ID24_GetActiveBarVirtualHeight();
    const int safeVirtHeight = (virtualHeight > 0) ? virtualHeight : SBARDEF_VIRTUAL_HEIGHT;

    int cx = (clip.contains("x") && clip["x"].is_number_integer()) ? clip["x"].get<int>() : 0;
    int cy = (clip.contains("y") && clip["y"].is_number_integer()) ? clip["y"].get<int>() : 0;
    int cw = (clip.contains("width") && clip["width"].is_number_integer()) ? clip["width"].get<int>() :
                                                                             SBARDEF_VIRTUAL_WIDTH;
    int ch =
        (clip.contains("height") && clip["height"].is_number_integer()) ? clip["height"].get<int>() : safeVirtHeight;

    // Clamp to active bar virtual bounds (320 x activeHeight)
    if(cx < 0)
        cx = 0;
    if(cy < 0)
        cy = 0;
    if(cx >= SBARDEF_VIRTUAL_WIDTH)
        cx = SBARDEF_VIRTUAL_WIDTH - 1;
    if(cy >= safeVirtHeight)
        cy = safeVirtHeight - 1;
    if(cw < 1)
        cw = 1;
    if(ch < 1)
        ch = 1;
    if(cw > SBARDEF_VIRTUAL_WIDTH - cx)
        cw = SBARDEF_VIRTUAL_WIDTH - cx;
    if(ch > safeVirtHeight - cy)
        ch = safeVirtHeight - cy;

    // Convert bar-local virtual clip rect to absolute 320x200 virtual space.
    const int absCy = barOriginY + cy;

    // Convert virtual clip rect to physical pixel bounds within subscreen43
    const int px1 = subscreen43.x1lookup[cx];
    const int py1 = subscreen43.y1lookup[absCy];
    const int px2 = subscreen43.x2lookup[cx + cw - 1];
    const int py2 = subscreen43.y2lookup[absCy + ch - 1];
    const int pw  = px2 - px1 + 1;
    const int ph  = py2 - py1 + 1;

    if(pw <= 0 || ph <= 0)
        return { &subscreen43, 0, 0 };

    V_InitSubVBuffer(&clipBuf, &subscreen43, px1, py1, pw, ph);
    V_SetScaling(&clipBuf, cw, ch);

    return { &clipBuf, cx, absCy };
}

static void ID24_DrawElementCanvas(const nlohmann::json &, const ID24_DrawCtx &)
{
    // Canvas is a transform/container node only; rendered output is empty.
}

static void ID24_DrawElementGraphic(const nlohmann::json &elem, const ID24_DrawCtx &ctx)
{
    const std::string patchName = elem["patch"].get<std::string>();

    patch_t *patch = PatchLoader::CacheName(wGlobalDir, patchName.c_str(), PU_CACHE);
    if(!patch)
        return;

    int x = ID24_ElemInt(elem, "x");
    int y = ID24_ElemInt(elem, "y");

    ID24_ApplyElementAlignment(elem, patch, x, y);

    const int drawX = x - ctx.ox;
    const int drawY = y - ctx.oy;

    ID24_DrawPatchWithElementFx(elem, ctx, patch, drawX, drawY);
}

// Draws a single "animation" element: selects the current frame by runtime tics
// and draws it like a graphic element.  Frame duration of 0 is treated as 1.
static void ID24_DrawElementAnimation(const nlohmann::json &elem, const ID24_DrawCtx &ctx)
{
    const auto &frames = elem["frames"];
    if(frames.empty())
        return;

    unsigned int totalDuration = 0;
    for(const auto &frame : frames)
    {
        if(!frame.is_object())
            continue;
        if(frame.contains("duration") && frame["duration"].is_number_integer())
        {
            const int d    = frame["duration"].get<int>();
            totalDuration += static_cast<unsigned int>(d > 0 ? d : 1);
        }
        else
        {
            totalDuration += 1u;
        }
    }

    if(totalDuration == 0)
        return;

    unsigned int          tick         = g_runtimeTics % totalDuration;
    unsigned int          elapsed      = 0;
    const nlohmann::json *currentFrame = nullptr;

    for(const auto &frame : frames)
    {
        if(!frame.is_object())
            continue;

        unsigned int dur = 1u;
        if(frame.contains("duration") && frame["duration"].is_number_integer())
        {
            const int d = frame["duration"].get<int>();
            dur         = static_cast<unsigned int>(d > 0 ? d : 1);
        }

        elapsed += dur;
        if(tick < elapsed)
        {
            currentFrame = &frame;
            break;
        }
    }

    if(!currentFrame)
        currentFrame = &frames[0];

    if(!currentFrame->contains("patch") || !(*currentFrame)["patch"].is_string())
        return;

    const std::string patchName = (*currentFrame)["patch"].get<std::string>();

    patch_t *patch = PatchLoader::CacheName(wGlobalDir, patchName.c_str(), PU_CACHE);
    if(!patch)
        return;

    int x = ID24_ElemInt(elem, "x");
    int y = ID24_ElemInt(elem, "y");

    ID24_ApplyElementAlignment(elem, patch, x, y);

    const int drawX = x - ctx.ox;
    const int drawY = y - ctx.oy;

    ID24_DrawPatchWithElementFx(elem, ctx, patch, drawX, drawY);
}

// Draws a "face" element: renders the current player face sprite at (x, y).
// The face index is maintained by ST_updateFaceWidget() in the status bar ticker.
static void ID24_DrawElementFace(const nlohmann::json &elem, const ID24_DrawCtx &ctx)
{
    if(!ID24_IsPlayerAvailable())
        return;

    const player_t &player    = players[displayplayer];
    const int       faceIndex = ST_GetFaceIndex();

    if(!player.skin || !player.skin->faces)
        return;
    if(faceIndex < 0 || faceIndex >= ST_NUMFACES)
        return;

    patch_t *patch = player.skin->faces[faceIndex];
    if(!patch)
        return;

    int x = ID24_ElemInt(elem, "x");
    int y = ID24_ElemInt(elem, "y");

    ID24_ApplyElementAlignment(elem, patch, x, y);

    ID24_DrawPatchWithElementFx(elem, ctx, patch, x - ctx.ox, y - ctx.oy);
}

// Draws a "facebackground" element: renders the face background patch at (x, y)
// with the display player's color translation applied (for multiplayer color packs).
// In singleplayer the patch is drawn without translation.
static void ID24_DrawElementFaceBackground(const nlohmann::json &elem, const ID24_DrawCtx &ctx)
{
    patch_t *patch = ST_GetFaceBackPatch();
    if(!patch)
        return;

    int x = ID24_ElemInt(elem, "x");
    int y = ID24_ElemInt(elem, "y");

    ID24_ApplyElementAlignment(elem, patch, x, y);

    const int drawX = x - ctx.ox;
    const int drawY = y - ctx.oy;

    byte *playerTranslation = nullptr;
    if(ID24_IsPlayerAvailable())
    {
        const player_t &player = players[displayplayer];
        playerTranslation      = player.colormap ? translationtables[player.colormap - 1] : nullptr;
    }

    // Element translation has priority; fallback to player translation.
    byte *translation = ID24_ResolveElementTranslation(elem);
    if(!translation)
        translation = playerTranslation;

    if(ID24_HasElementTranmap(elem))
    {
        ID24_WarnTranmapNameIgnored(elem);
        V_DrawPatchTL(drawX, drawY, ctx.buf, patch, translation, ID24_TRANMAP_DEFAULT_ALPHA);
        return;
    }

    if(translation)
        V_DrawPatchTranslated(drawX, drawY, ctx.buf, patch, translation, false);
    else
        V_DrawPatch(drawX, drawY, ctx.buf, patch);
}

// ===========================================================================
// Number font rendering
// ===========================================================================

// Value type string constants (ID24 spec)
static constexpr const char *VTYPE_HEALTH         = "health";
static constexpr const char *VTYPE_ARMOR          = "armor";
static constexpr const char *VTYPE_READYAMMO      = "readyammo";
static constexpr const char *VTYPE_TOTALREADYAMMO = "totalreadyammo";
static constexpr const char *VTYPE_TOTALFRAGS     = "totalfrags";

// Classic DOOM ammo effect names for slots 0-3 (matches st_AmmoForNum in st_stuff.cpp)
static const char *const s_ID24AmmoForSlot[4] = { "AmmoClip", "AmmoShell", "AmmoCell", "AmmoMissile" };

// Resolves a number/percent element valuetype to an integer from current game state.
// Returns INT_MIN if the value is not applicable (e.g., unarmed ready weapon).
static int ID24_ResolveNumberValue(const nlohmann::json &elem)
{
    if(!elem.contains("valuetype") || !elem["valuetype"].is_string())
        return INT_MIN;

    const std::string valuetype = elem["valuetype"].get<std::string>();

    if(valuetype == VTYPE_HEALTH)
        return ID24_IsPlayerAvailable() ? players[displayplayer].health : 0;

    if(valuetype == VTYPE_ARMOR)
        return ID24_IsPlayerAvailable() ? players[displayplayer].armorpoints : 0;

    if(valuetype == VTYPE_TOTALFRAGS)
        return ID24_IsPlayerAvailable() ? players[displayplayer].totalfrags : 0;

    if(!ID24_IsPlayerAvailable())
        return INT_MIN;

    const player_t &player = players[displayplayer];

    if(valuetype == VTYPE_READYAMMO)
    {
        const itemeffect_t *ammo = player.readyweapon ? player.readyweapon->ammo : nullptr;
        return ammo ? E_GetItemOwnedAmount(player, ammo) : INT_MIN;
    }

    if(valuetype == VTYPE_TOTALREADYAMMO)
    {
        const itemeffect_t *ammo = player.readyweapon ? player.readyweapon->ammo : nullptr;
        return ammo ? E_GetMaxAmountForArtifact(player, ammo) : INT_MIN;
    }

    // NEW: ammo/maxammo for weapon DEH num from element.weaponnumber
    if(valuetype == "weaponammo" || valuetype == "weaponmaxammo")
    {
        if(!elem.contains("weaponnumber") || !elem["weaponnumber"].is_number_integer())
            return INT_MIN;

        const int           weaponDeh = elem["weaponnumber"].get<int>();
        const weaponinfo_t *weapon    = E_WeaponForDEHNum(weaponDeh);
        if(!weapon || !weapon->ammo)
            return INT_MIN;

        const itemeffect_t *ammo = weapon->ammo;
        return (valuetype == "weaponammo") ? E_GetItemOwnedAmount(player, ammo) :
                                             E_GetMaxAmountForArtifact(player, ammo);
    }

    for(int i = 0; i < 4; ++i)
    {
        char vtname[16];
        std::snprintf(vtname, sizeof(vtname), "ammocount%d", i);
        if(valuetype == vtname)
        {
            const itemeffect_t *ammo = E_ItemEffectForName(s_ID24AmmoForSlot[i]);
            return ammo ? E_GetItemOwnedAmount(player, ammo) : 0;
        }

        std::snprintf(vtname, sizeof(vtname), "maxammocount%d", i);
        if(valuetype == vtname)
        {
            const itemeffect_t *ammo = E_ItemEffectForName(s_ID24AmmoForSlot[i]);
            return ammo ? E_GetMaxAmountForArtifact(player, ammo) : 0;
        }
    }

    return INT_MIN;
}

// Loads the 10 digit patches for a font into dp[].
// Returns false if any patch fails to load (font not available in WAD).
static bool ID24_LoadFontDigits(const nlohmann::json &font, patch_t *dp[10])
{
    for(int i = 0; i < 10; ++i)
    {
        dp[i] = PatchLoader::CacheName(wGlobalDir, font["patches"][i].get<std::string>().c_str(), PU_CACHE);
        if(!dp[i])
            return false;
    }
    return true;
}

static int ID24_GetMonoDigitWidth(const nlohmann::json &font, patch_t *dp[10]);

// Pre-calculates the total pixel width that ID24_RenderNumber() would occupy.
// Used to resolve left/center alignment before rendering.
// Returns 0 if any required digit patch is unavailable.
static int ID24_CalcNumberWidth(const nlohmann::json &font, int value, bool drawPercent)
{
    if(value == INT_MIN)
        return 0;

    patch_t *dp[10];
    if(!ID24_LoadFontDigits(font, dp))
        return 0;

    const std::string ftype    = font["type"].get<std::string>();
    const bool        isMono   = (ftype == "mono_zero" || ftype == "mono_widest");
    const int         monoW    = isMono ? ID24_GetMonoDigitWidth(font, dp) : 0;
    const bool        negative = (value < 0);
    const int         absVal   = negative ? -value : value;

    int total = 0;

    // Digit widths
    if(absVal == 0)
    {
        total += isMono ? monoW : dp[0]->width;
    }
    else
    {
        for(int tmp = absVal; tmp > 0; tmp /= 10)
            total += isMono ? monoW : dp[tmp % 10]->width;
    }

    // Optional minus sign
    if(negative && font.contains("minus") && font["minus"].is_string())
    {
        patch_t *minus = PatchLoader::CacheName(wGlobalDir, font["minus"].get<std::string>().c_str(), PU_CACHE);
        if(minus)
            total += minus->width;
    }

    // Optional percent sign (rightmost)
    if(drawPercent && font.contains("percent") && font["percent"].is_string())
    {
        patch_t *pct = PatchLoader::CacheName(wGlobalDir, font["percent"].get<std::string>().c_str(), PU_CACHE);
        if(pct)
            total += pct->width;
    }

    return total;
}

static int ID24_GetMonoDigitWidth(const nlohmann::json &font, patch_t *dp[10])
{
    if(!font.contains("type") || !font["type"].is_string())
        return dp[0]->width;

    const std::string t = font["type"].get<std::string>();
    if(t == "mono_widest")
    {
        int w = 0;
        for(int i = 0; i < 10; ++i)
            if(dp[i] && dp[i]->width > w)
                w = dp[i]->width;
        return (w > 0) ? w : dp[0]->width;
    }

    // mono_zero (default)
    return dp[0]->width;
}

// Renders a number right-aligned at (rightX, y) into buf using the given font.
// Digits are drawn right-to-left from rightX; percent sign is rightmost.
// drawPercent=true appends the font's "percent" patch (if present) to the right.
// INT_MIN is the sentinel for "do not draw" (unarmed weapon, etc.).
static void ID24_RenderNumber(const nlohmann::json &font, const nlohmann::json &elem, int value, int rightX, int y,
                              bool drawPercent, const ID24_DrawCtx &ctx)
{
    if(value == INT_MIN)
        return;

    patch_t *dp[10];
    if(!ID24_LoadFontDigits(font, dp))
        return;

    const std::string ftype    = font["type"].get<std::string>();
    const bool        isMono   = (ftype == "mono_zero" || ftype == "mono_widest");
    const int         monoW    = isMono ? ID24_GetMonoDigitWidth(font, dp) : 0;
    const bool        negative = (value < 0);
    const int         absVal   = negative ? -value : value;

    patch_t *pctPatch = nullptr;
    if(drawPercent && font.contains("percent") && font["percent"].is_string())
        pctPatch = PatchLoader::CacheName(wGlobalDir, font["percent"].get<std::string>().c_str(), PU_CACHE);

    patch_t *minusPatch = nullptr;
    if(negative && font.contains("minus") && font["minus"].is_string())
        minusPatch = PatchLoader::CacheName(wGlobalDir, font["minus"].get<std::string>().c_str(), PU_CACHE);

    int drawX = rightX;

    if(pctPatch)
    {
        drawX -= pctPatch->width;
        ID24_DrawPatchWithElementFx(elem, ctx, pctPatch, drawX, y);
    }

    if(absVal == 0)
    {
        drawX -= isMono ? monoW : dp[0]->width;
        ID24_DrawPatchWithElementFx(elem, ctx, dp[0], drawX, y);
    }
    else
    {
        for(int tmp = absVal; tmp > 0; tmp /= 10)
        {
            const int d      = tmp % 10;
            const int cellW  = isMono ? monoW : dp[d]->width;
            drawX           -= cellW;
            ID24_DrawPatchWithElementFx(elem, ctx, dp[d], drawX, y);
        }
    }

    if(minusPatch)
    {
        drawX -= minusPatch->width;
        ID24_DrawPatchWithElementFx(elem, ctx, minusPatch, drawX, y);
    }
}

// Returns virtual height of the currently active bar (fullscreen bars use 200).
static int ID24_GetActiveBarVirtualHeight()
{
    const nlohmann::json *bar = ID24_GetActiveStatusBarDef();
    if(!bar || !bar->contains("fullscreenrender") || !(*bar)["fullscreenrender"].is_boolean())
        return SBARDEF_VIRTUAL_HEIGHT;

    const bool fullscreenRender = (*bar)["fullscreenrender"].get<bool>();
    if(fullscreenRender)
        return SBARDEF_VIRTUAL_HEIGHT;

    if(!bar->contains("height") || !(*bar)["height"].is_number_integer())
        return SBARDEF_VIRTUAL_HEIGHT;

    const int h = (*bar)["height"].get<int>();
    return (h > 0) ? h : SBARDEF_VIRTUAL_HEIGHT;
}

// Returns Y-origin in 320x200 virtual space where active bar should be rendered.
// Fullscreen bars start at 0; non-fullscreen bars start at 200 - height.
static int ID24_GetActiveBarOriginY()
{
    const nlohmann::json *bar = ID24_GetActiveStatusBarDef();
    if(!bar || !bar->contains("fullscreenrender") || !(*bar)["fullscreenrender"].is_boolean())
        return 0;

    const bool fullscreenRender = (*bar)["fullscreenrender"].get<bool>();
    if(fullscreenRender)
        return 0;

    const int h = ID24_GetActiveBarVirtualHeight();
    return SBARDEF_VIRTUAL_HEIGHT - h;
}

// Clamps value to fit within maxLength digit positions.
// Positive values are clamped to 10^maxLength - 1.
// Negative values are clamped so their magnitude fits in (maxLength - 1) positions,
// reserving one position for the minus sign.
// Returns INT_MIN if the value cannot be displayed (e.g., negative with maxLength < 2).
// maxLength <= 0 means no limit.
static int ID24_ClampToMaxLength(int value, int maxLength)
{
    if(maxLength <= 0 || value == INT_MIN)
        return value;

    // Compute max positive displayable value: 10^maxLength - 1
    int maxPos = 0;
    for(int i = 0; i < maxLength; ++i)
    {
        if(maxPos > (INT_MAX - 9) / 10)
        {
            maxPos = INT_MAX; // overflow guard: value will never exceed this
            break;
        }
        maxPos = maxPos * 10 + 9;
    }

    if(value >= 0)
        return (value > maxPos) ? maxPos : value;

    // Negative: needs at least 2 positions (digit + minus sign)
    if(maxLength < 2)
        return INT_MIN; // No space for any negative value

    const int maxNeg = maxPos / 10; // 10^(maxLength-1) - 1
    return (-value > maxNeg) ? -maxNeg : value;
}

static void ID24_DrawElementNumberImpl(const nlohmann::json &elem, bool drawPercent, const ID24_DrawCtx &ctx)
{
    const std::string fontName = elem["font"].get<std::string>();

    int value = ID24_ResolveNumberValue(elem);
    if(value == INT_MIN)
        return;

    if(elem.contains("maxlength") && elem["maxlength"].is_number_integer())
    {
        value = ID24_ClampToMaxLength(value, elem["maxlength"].get<int>());
        if(value == INT_MIN)
            return;
    }

    if(!g_sbardefData.contains("numberfonts") || !g_sbardefData["numberfonts"].is_object())
        return;
    const auto &numberfonts = g_sbardefData["numberfonts"];
    if(!numberfonts.contains(fontName))
        return;
    const nlohmann::json &font = numberfonts[fontName];

    int x = ID24_ElemInt(elem, "x");
    int y = ID24_ElemInt(elem, "y");

    if(elem.contains("alignment") && elem["alignment"].is_object())
    {
        const auto &align = elem["alignment"];

        if(align.contains("horizontal") && align["horizontal"].is_string())
        {
            const std::string halign = align["horizontal"].get<std::string>();
            if(halign == HALIGN_LEFT)
                x += ID24_CalcNumberWidth(font, value, drawPercent);
            else if(halign == HALIGN_CENTER)
                x += ID24_CalcNumberWidth(font, value, drawPercent) / 2;
        }

        if(align.contains("vertical") && align["vertical"].is_string())
        {
            patch_t *dp0 = PatchLoader::CacheName(wGlobalDir, font["patches"][0].get<std::string>().c_str(), PU_CACHE);
            if(dp0)
            {
                const std::string valign = align["vertical"].get<std::string>();
                if(valign == VALIGN_TOP)
                    y += dp0->topoffset;
                else if(valign == VALIGN_MIDDLE)
                    y += dp0->topoffset - dp0->height / 2;
                else if(valign == VALIGN_BOTTOM)
                    y += dp0->topoffset - dp0->height;
            }
        }
    }

    ID24_RenderNumber(font, elem, value, x - ctx.ox, y - ctx.oy, drawPercent, ctx);
}

// Draws a "number" element (no percent sign).
static void ID24_DrawElementNumber(const nlohmann::json &elem, const ID24_DrawCtx &ctx)
{
    ID24_DrawElementNumberImpl(elem, false, ctx);
}

// Draws a "percent" element (appends the font's percent patch if available).
static void ID24_DrawElementPercent(const nlohmann::json &elem, const ID24_DrawCtx &ctx)
{
    ID24_DrawElementNumberImpl(elem, true, ctx);
}

// Draws a single resolved element (its x/y already include parent transform).
// Unknown types are silently skipped (already warned at parse time).
static void ID24_DrawElementResolved(const nlohmann::json &elem)
{
    if(!elem.is_object() || !elem.contains("type") || !elem["type"].is_string())
        return;

    // Build draw context; clipBuf is initialised in-place if element has "clipping"
    VBuffer      clipBuf{};
    ID24_DrawCtx ctx = ID24_MakeDrawCtx(elem, clipBuf);

    const std::string type = elem["type"].get<std::string>();

    if(type == ETYPE_CANVAS)
        ID24_DrawElementCanvas(elem, ctx);
    else if(type == ETYPE_GRAPHIC)
        ID24_DrawElementGraphic(elem, ctx);
    else if(type == ETYPE_ANIMATION)
        ID24_DrawElementAnimation(elem, ctx);
    else if(type == ETYPE_FACE)
        ID24_DrawElementFace(elem, ctx);
    else if(type == ETYPE_FACEBACKGROUND)
        ID24_DrawElementFaceBackground(elem, ctx);
    else if(type == ETYPE_NUMBER)
        ID24_DrawElementNumber(elem, ctx);
    else if(type == ETYPE_PERCENT)
        ID24_DrawElementPercent(elem, ctx);

    // Release clip sub-buffer lookup tables if allocated
    if(ctx.buf != &subscreen43)
        V_UnsetScaling(ctx.buf);
}

// Draws an element tree node with inherited transform.
// Child absolute position = parent absolute position + child local (x, y).
// Parent conditions gate both the parent and all descendants.
static void ID24_DrawElementTree(const nlohmann::json &elem, int parentX, int parentY)
{
    if(!elem.is_object())
        return;

    const int absX = parentX + ID24_ElemInt(elem, "x");
    const int absY = parentY + ID24_ElemInt(elem, "y");

    nlohmann::json resolved = elem;
    resolved["x"]           = absX;
    resolved["y"]           = absY;

    if(!ID24_EvaluateConditions(resolved))
        return;

    ID24_DrawElementResolved(resolved);

    if(resolved.contains("children") && resolved["children"].is_array())
    {
        for(const auto &child : resolved["children"])
            ID24_DrawElementTree(child, absX, absY);
    }
}

// Draws non-fullscreen bar background flat in widescreen mode.
// Uses statusbar.fillflat if present, otherwise falls back to game border flat.
static void ID24_DrawBarFillFlatIfNeeded(const nlohmann::json &bar)
{
    if(!bar.is_object())
        return;

    if(!bar.contains("fullscreenrender") || !bar["fullscreenrender"].is_boolean())
        return;
    if(bar["fullscreenrender"].get<bool>())
        return;

    if(vbscreenfullres.width <= 0 || vbscreenfullres.height <= 0)
        return;

    // Per spec: side fill is relevant for aspect ratios wider than 4:3.
    if((3 * vbscreenfullres.width) <= (4 * vbscreenfullres.height))
        return;

    const int barHeight  = ID24_GetActiveBarVirtualHeight();
    const int barOriginY = ID24_GetActiveBarOriginY();
    if(barHeight <= 0)
        return;

    std::string flatNameStorage;
    const char *flatName = nullptr;

    if(bar.contains("fillflat") && bar["fillflat"].is_string())
    {
        flatNameStorage = bar["fillflat"].get<std::string>();
        if(!flatNameStorage.empty())
            flatName = flatNameStorage.c_str();
    }

    if(!flatName && GameModeInfo && GameModeInfo->borderFlat)
        flatName = GameModeInfo->borderFlat;

    if(!flatName || !subscreen43.scaled)
        return;

    const int px1 = subscreen43.x1lookup[0];
    const int py1 = subscreen43.y1lookup[barOriginY];
    const int px2 = subscreen43.x2lookup[SBARDEF_VIRTUAL_WIDTH - 1];
    const int py2 = subscreen43.y2lookup[barOriginY + barHeight - 1];
    const int pw  = px2 - px1 + 1;
    const int ph  = py2 - py1 + 1;

    if(pw <= 0 || ph <= 0)
        return;

    VBuffer barBuf{};
    V_InitSubVBuffer(&barBuf, &subscreen43, px1, py1, pw, ph);
    V_SetScaling(&barBuf, SBARDEF_VIRTUAL_WIDTH, barHeight);

    V_DrawBackground(flatName, &barBuf);

    V_UnsetScaling(&barBuf);
}

// Renders all eligible elements of the active statusbar using subscreen43
// (virtual 320x200).  Returns true if SBARDEF handled the draw call so that
// the legacy status bar renderer is skipped.
bool ID24_DrawSBARDEF(bool fullscreen, bool fshud)
{
    if(!ID24_HasActiveStatusBar())
        return false;

    if(fullscreen && !fshud)
        return false;

    const nlohmann::json *bar = ID24_GetActiveStatusBarDef();
    if(!bar || !bar->contains("elements") || !(*bar)["elements"].is_array())
    {
        if(!g_warnedActiveBarInvalid)
        {
            usermsg("SBARDEF WARN: active statusbar is invalid (barindex=%d); rendering skipped",
                    ID24_GetSBARDEFBarIndex());
            g_warnedActiveBarInvalid = true;
        }
        return true;
    }

    // Active bar recovered and is valid again.
    g_warnedActiveBarInvalid = false;

    if(!g_lastDrawBarEligibleInit || g_lastDrawBarEligible != g_runtimeBarEligible)
    {
        usermsg("SBARDEF: active bar eligibility is now %s (barindex=%d, screenblocks=%d, runtime candidates=%d, "
                "runtime eligible=%d, tics=%u)",
                g_runtimeBarEligible ? "true" : "false", ID24_GetSBARDEFBarIndex(), g_lastScreenBlocks,
                ID24_GetSBARDEFRuntimeCandidateElementCount(), ID24_GetSBARDEFRuntimeEligibleElementCount(),
                ID24_GetSBARDEFRuntimeTics());

        g_lastDrawBarEligible     = g_runtimeBarEligible;
        g_lastDrawBarEligibleInit = true;
    }

    // Bar-level conditions gate SBARDEF output, but should not fall back to legacy HUD.
    if(!g_runtimeBarEligible)
        return true;

    const int curBarIndex = ID24_GetSBARDEFBarIndex();

    // One-shot announcement that SBARDEF rendering is now active
    if(!g_drawActiveAnnounced)
    {
        usermsg("SBARDEF: rendering active (virtual=%dx%d, screenblocks=%d, barindex=%d, statusbars=%d, "
                "active elements=%d, active conditions=%d, runtime candidates=%d, "
                "runtime eligible=%d, numberfonts=%d, elements=%d, conditions=%d, tics=%u)",
                ID24_GetSBARDEFVirtualWidth(), ID24_GetSBARDEFVirtualHeight(), g_lastScreenBlocks, curBarIndex,
                ID24_GetSBARDEFStatusBarCount(), ID24_GetSBARDEFActiveElementCount(),
                ID24_GetSBARDEFActiveConditionCount(), ID24_GetSBARDEFRuntimeCandidateElementCount(),
                ID24_GetSBARDEFRuntimeEligibleElementCount(), ID24_GetSBARDEFNumberFontCount(),
                ID24_GetSBARDEFTotalElementCount(), ID24_GetSBARDEFTotalConditionCount(), ID24_GetSBARDEFRuntimeTics());

        g_drawActiveAnnounced = true;
        g_lastLoggedBarIndex  = curBarIndex;
    }
    else if(curBarIndex != g_lastLoggedBarIndex)
    {
        usermsg("SBARDEF: active barindex changed to %d (screenblocks=%d, active elements=%d, active conditions=%d, "
                "runtime candidates=%d, runtime eligible=%d, tics=%u)",
                curBarIndex, g_lastScreenBlocks, ID24_GetSBARDEFActiveElementCount(),
                ID24_GetSBARDEFActiveConditionCount(), ID24_GetSBARDEFRuntimeCandidateElementCount(),
                ID24_GetSBARDEFRuntimeEligibleElementCount(), ID24_GetSBARDEFRuntimeTics());

        g_lastLoggedBarIndex = curBarIndex;
    }

    ID24_DrawBarFillFlatIfNeeded(*bar);

    const auto &elements   = (*bar)["elements"];
    const int   barOriginY = ID24_GetActiveBarOriginY();
    for(const auto &elem : elements)
        ID24_DrawElementTree(elem, 0, barOriginY);

    return true;
}

// Loads and parses the SBARDEF JSON lump, updating global state accordingly
void ID24_LoadSBARDEF()
{
    ID24_ResetSBARDEF();

    // Non-ID24 path: stay silent and keep legacy status bar.
    if(!ID24_IsEnabled())
        return;

    const jsonLumpResult_e result =
        ParseJSONLumpByName("SBARDEF", "statusbar", { 1, 0, 0 }, parseFunc, nullptr, warningFunc);

    if(result == JLR_NO_LUMP)
    {
        usermsg("SBARDEF: not found (using legacy status bar)");
        return;
    }

    if(result == JLR_OK)
    {
        g_hasSBARDEF = true;

        // Initialize active bar index immediately from current view size.
        ID24_UpdateSBARDEFBarIndex(screenSize); // also rebuilds active cache

        usermsg("SBARDEF: loaded (%d statusbars, %d numberfonts, %d elements, %d conditions, initial barindex=%d, "
                "active elements=%d, active conditions=%d)",
                ID24_GetSBARDEFStatusBarCount(), ID24_GetSBARDEFNumberFontCount(), ID24_GetSBARDEFTotalElementCount(),
                ID24_GetSBARDEFTotalConditionCount(), ID24_GetSBARDEFBarIndex(), ID24_GetSBARDEFActiveElementCount(),
                ID24_GetSBARDEFActiveConditionCount());
        return;
    }

    usermsg("SBARDEF: rejected (using legacy status bar)");
}

} // namespace id24