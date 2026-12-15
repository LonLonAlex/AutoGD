#pragma once
#include <Geode/Geode.hpp>
#include <Geode/binding/EffectGameObject.hpp>
#include <Geode/binding/AdvancedFollowTriggerObject.hpp>
#include <Geode/binding/CameraTriggerGameObject.hpp>
#include <Geode/binding/CountTriggerGameObject.hpp>
#include <Geode/binding/EnhancedGameObject.hpp>
#include <Geode/binding/EnterEffectObject.hpp>
#include <Geode/binding/EventLinkTrigger.hpp>
#include <Geode/binding/ForceBlockGameObject.hpp>
#include <Geode/binding/GameOptionsTrigger.hpp>
#include <Geode/binding/ItemTriggerGameObject.hpp>
#include <Geode/binding/LocalLevelManager.hpp>
#include <Geode/binding/PlayerControlGameObject.hpp>
#include <Geode/binding/RingObject.hpp>
#include <Geode/binding/RotateGameplayGameObject.hpp>
#include <Geode/binding/SpawnTriggerGameObject.hpp>
#include <Geode/binding/TeleportPortalObject.hpp>
#include <Geode/binding/TransformTriggerGameObject.hpp>
#include <Geode/binding/TriggerControlGameObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include "GDsolverRoute.hpp"

namespace autogd {

inline std::string rawLevelStringForSolver(GJGameLevel* level) {
    if (!level) return {};
    std::string s = level->m_levelType == GJLevelType::Main
        ? std::string(LocalLevelManager::sharedState()->getMainLevelString(level->m_levelID.value()))
        : std::string(level->m_levelString);
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    s.erase(0, first);
    if (s.find(';') == std::string::npos) {
        const std::string decoded = cocos2d::ZipUtils::decompressString(s, false, 0);
        if (!decoded.empty()) s = decoded;
    }
    return s;
}

inline int readLevelHeaderIntForSolver(const std::string& raw, const std::string& wanted, int fallback = -1) {
    const auto end = raw.find(';');
    if (end == std::string::npos) return fallback;
    std::istringstream input(raw.substr(0, end));
    std::string key, value;
    while (std::getline(input, key, ',')) {
        if (!std::getline(input, value, ',')) break;
        if (key == wanted) {
            try { return std::stoi(value); }
            catch (...) { return fallback; }
        }
    }
    return fallback;
}

inline float forceOf(GameObject* obj) {
    auto* fb = geode::cast::typeinfo_cast<ForceBlockGameObject*>(obj);
    return fb ? fb->m_force : 0.f;
}

template <class Out>
inline void writeObjRectsTo(Out& rf, GJBaseGameLayer* l) {
    // ---- objrects.txt: GD's own real hitbox dimensions -----------------------
    // Columns: id,type,cx,cy,w,h,groups,uid,radius,rot,sy0,sy1,shz,sdir,sup,w0,h0,
    //     tpy,tpg,tpix,tpiy  (columns are only ever appended at the end: existing
    //     readers only look at the leading columns)
    // - cx,cy,w,h: getObjectRect(). Axis-aligned bounding box, so objects whose
    //   rotation is not a multiple of 90 degrees are much larger than their real
    //   size (using it for activation fires tens of px early)
    // - groups: identifies moving floors/gates (the static dump alone misreads
    //   them as "impassable")
    // - uid: m_uniqueID. Stair snap (checkSnapJumpToObject) processes the solids
    //   in contact in descending uniqueID order and the last one becomes
    //   m_objectSnappedTo. It is assigned in load order and cannot be derived
    //   from the geometry, so emit it
    // - radius: m_objectRadius. Sawblades (88/89/98) are tested as circles, not
    //   rects (0=rect)
    // - rot: getRotation(). Pads/orbs have an orientation (0=upward, 180=downward)
    // - sy0,sy1: surface height of a slope (type 25). A segment from sampling
    //   GD's slopeYPos() twice, at the left and right edges of the rect.
    //   shz=m_slopeIsHazard, sdir=m_slopeDirection, sup=m_slopeUphill (which
    //   side of the line is solid cannot be determined from the line alone)
    // - w0,h0: m_width/m_height = real size before rotation (back-computing
    //   from bounding box + angle is ambiguous and unreliable)
    // - tpy,tpg,tpix,tpiy: teleport portal (type 28, from
    //   GJBaseGameLayer::teleportPlayer). tpy is the absolute target y =
    //   getRealPosition().y + m_teleportYOffset. A closed form that needs no
    //   partner portal; the reference is getRealPosition() (a different point
    //   from the bounding-box centre cx,cy, so it is emitted as an absolute
    //   value, not an offset). tpg=m_gravityMode (1=force normal 2=force flipped
    //   3=toggle 0=unchanged), tpix/tpiy=m_ignoreX/Y. Fires on a plain rect
    //   overlap; vy/x are unchanged.
    //   m_saveOffset (prop 351) is emitted in the columns tpsave, tpxoff, tpry at
    //   the end of the row (see there)
    //   [2026-08-18 correction] The closed form for tpy is for id 747 ONLY.
    //   When m_orangePortal (portal+0x748) is linked, teleportPlayer overwrites
    //   m_teleportYOffset on the spot with "exit.y − entry.y" (0x20fe44), and
    //   only id 747 uses portal.y + yOffset (compared with 0x2eb at 0x20ff5e).
    //   For everything else (2902) the target is the exit object's real position
    //   itself (0x20ff6a). The saved yOffset stays 0 for 2902, so tpy just
    //   mirrors the entry's y — lv22 uid6425 has tpy=705 while GD's real landing
    //   is 1905.000 (the position of the exit half). Hence:
    // - tpex,tpey: m_orangePortal->getRealPosition(). Unlinked is 0,0 (leveldp
    //   falls back to tpy and warns). The orange half does not appear in
    //   m_objects (it is not exported), so it can only be reached via the link
    // - tw: time-warp (id 1935) factor = EffectGameObject::m_timeWarpTimeMod.
    //   This is a factor on "time itself": dx, the integration of y and the vy
    //   increment ALL shrink by the same coefficient (measured at lv22 x=4,535:
    //   dx 1.95019->0.39014, dy 3.375->0.675, dvy 0.215->0.043; each exactly
    //   0.2x). Distinct from speed portals; the dump's `speed` column stays at
    //   1.3 and does not move. There is a partner with factor 1.0 at x=4,615
    //   where it returns. lv1-21 have none; only lv22 has 2
    // - dis: m_isDisabled (initial toggle state at load). Portals under Toggle
    //   (id 1049) control (lv22 group 309) start OFF and do not fire until ON.
    //   The transition is named by the MOD's `togl:` line (hitboxtrace=1)
    rf << "id,type,cx,cy,w,h,groups,uid,radius,rot,sy0,sy1,shz,sdir,sup,w0,h0,"
          "tpy,tpg,tpix,tpiy,tw,zoom,zdur,zease,zrate,mvdir,gnddir,"
          "optp1,optp2,flipx,flipy,nofx,notouch,tpex,tpey,dis,"
    // - force: ForceBlockGameObject::m_force, the push strength the level's
    //   author set on this instance (0 for everything that is not a force
    //   block). It is what the uid table in level_loader.hpp was standing in
    //   for: the strength is a per-object editor property, so no amount of
    //   geometry recovers it and the model had to write one number per object.
    //   The full settings (min/max/relative/range/id) are in forceblocks.txt;
    //   only the strength is needed here, and appending one column is the
    //   documented-safe way to reach leveldp.
    // - touch / spawn: EffectGameObject's m_isTouchTriggered (property 11) and
    //   m_isSpawnTriggered (62), on every trigger row. THE X-CROSSING QUEUE DOES
    //   NOT ADMIT THEM: the effective gate GD applies is
    //   `m_isTrigger && [+0x4e8]==1 && !touch && !spawn` (isSpecialSpawnObject,
    //   which the model's queue was reading, is a constant false on all 37
    //   trigger classes). A queue that holds objects GD never enqueues fires
    //   things that never fire, which is part of why the parked entry-burst
    //   model came out too wide.
    // - chan: m_channelValue (170), the rotation channel a trigger switches to.
    //   Same queue question, and already dumped per-object in rotgameplay.txt --
    //   here so the ordinary trigger rows carry it too.
    // - axis: m_moveTargetMode (101), MoveTargetType {Both=0, XOnly=1, YOnly=2}:
    //   which axis a Static Camera (1914) actually touches.
    // - exstat: CameraTriggerGameObject::m_exitStatic (110).
    //   The 1914 rows are already in the dump as geometry; these two are the
    //   properties that say what they do, and the band's height depends on them.
    // - rev: EffectGameObject::m_isReverse (117). A ring (ringJump) or a pad
    //   (GJBaseGameLayer::bumpPlayer) with it set calls reversePlayer before its
    //   own impulse, which turns the player round. No official main level has
    //   one; the SubZero levels do.
    // - nocol: the byte at [object+0x515]. collidedWithObjectInternal returns
    //   false for an object that has it set, whatever the geometry says -- which
    //   is why lv22's uid 4705 (id 1910) is not a wall. The model had to stand in
    //   for that with the ID, because the byte was not dumped, and the stand-in
    //   held only while the corpus had exactly one such object: SubZero 4002's
    //   uid 11433 has the same id, is NOT flagged, and the game crushes the
    //   player against it (t=16,760). The bindings carry no name for the byte, so
    //   it is read at a literal offset, as the field probe in hooks_player.cpp
    //   already does.
    // - multiact / nomultiact: EnhancedGameObject's m_isMultiActivate (99) and
    //   m_isNoMultiActivate (444). canMultiActivate (0x1a4a60) answers the first
    //   in a classic level and NOT the second in a platformer one, and an object
    //   that can multi-activate is never marked used (activatedByPlayer 0x1a4a90),
    //   so collisionCheckObjects keeps offering it: a ring with the flag fires
    //   again on the next press while the player is still inside it. 0 on every
    //   object that is not an EnhancedGameObject.
    // - gmod / gpl: the gravity trigger's (id 2066) m_gravityValue (148), which
    //   EffectGameObject::triggerObject (0x4a5f30, its case at 0x4a6e1c) writes into
    //   the player's m_gravityMod, and which players it writes: bit 0 m_targetPlayer1
    //   (138, player 1 only), bit 1 m_targetPlayer2 (200, player 2 only), bit 2
    //   m_followCPP (201, the player that set it off). 0 on every other object.
    // - dontslide: the gameplay rotation's (id 2900) m_dontSlide (585). rotateGameplay raises
    //   the velocity-limit exemption (+0x952) when it swaps the axes (0x399faa) and lowers it
    //   again only for this flag (0x39a00d). 0 on every other object.
          "editvel,vmodx,vmody,ovrvel,force,free,touch,spawn,chan,axis,exstat,rev,"
    // - tpfm,tpf,tpang,tprmod,tprmin,tprmax: the velocity a teleport (type 28, the trigger 3022,
    //   the orb 3027) gives the player after the move -- the static or redirected force and the
    //   direction it takes; see where they are computed. 0 on every other object.
          "nocol,multiact,nomultiact,gmod,gpl,dontslide,"
          "tpfm,tpf,tpang,tprmod,tprmin,tprmax,"
    // - optudg: the Options trigger's (id 2899) m_unlinkDualGravity (property 160), On=1 / Off=-1 /
    //   unchanged=0 like optp1. processOptionsTrigger copies it to the layer byte (+0x860) that
    //   GJBaseGameLayer::flipGravity tests before turning the dual partner, and toggleDualMode
    //   tests before giving the new body the inverse gravity. 0 on every other object.
          "optudg,"
    // - extcol: GameObject::m_hasExtendedCollision (+0x280, property 511). addToSection (0x226500) files
    //   such an object in the collision pass's always-checked list instead of its section cell, and
    //   checkCollisions tests that list every tick after the 3x3 cells around the player.
          "extcol,"
    // - tpsave / tprx / tpry: a teleport portal's m_saveOffset (property 351) and its real position. With the
    //   flag the body keeps its place relative to the portal: p' = exit + (p - real position of the entry),
    //   both axes (measured on a custom level: y' = exit y + (y - 720) for entry heights 705 to 762, and x
    //   14.70 behind where it would have been, which is exit x - real x = 3,347 - 3,361.7, not the bounding
    //   box centre 3,369 that cx holds). 0 on every other row.
          "tpsave,tprx,tpry,"
    // - pcctl: the Player Control trigger's (id 1932, PlayerControlGameObject) components and targets: bit 0
    //   m_stopJump (property 540), 1 m_stopMove (541), 2 m_stopRotation (542), 3 m_stopSlide (543), then which
    //   players it is aimed at as activatePlayerControlTrigger (0x2174e0) reads them: bit 4 m_targetPlayer1 (138),
    //   bit 5 m_targetPlayer2 (200); neither is both. 0 on every other row.
          "pcctl,scx,scy,"
    // - posx,posy: GameObject::m_positionX / m_positionY (doubles at +0x3b8 / +0x3c0), the position GJBaseGameLayer::addToSection files the object
    //   in its section cell by (the rect centre cx,cy can stand up to a few px off it: a pad turned 90 degrees has its centre 2 px to one side, so two pads
    //   on one spot straddle a 100 px cell edge in the rect and not in the game). Appended at the END; a reader that knows the name reads them.
          "posx,posy,"
    // - claim: a spawn / toggle orb's Claim Touch (RingObject::m_claimTouch, +0x740, property 445). Appended at the END; 0 on every other row.
          "claim,"
    // - sscx,sscy: GameObject::m_startScaleX / m_startScaleY, the scale the level string gave the object (the game's +0x3dc / +0x3e0). scx / scy (+0x488 / +0x48c) are the scale the object holds NOW, and a
    //   call's objrects is written at a reset, where an object a Scale trigger had resized may stand as the previous attempt left it: a custom level uid 16076 reads scx 0.019068 in a call's dump against 0.227
    //   at the level's start. The dp trigger timeline's osx / osy is the ratio to the level-string scale, so scx / sscx is the ratio the dump already holds. Appended at the END.
          "sscx,sscy\n";
    // PlayLayer's anti-cheat spike (id 8, created last, at 0,105) sits in m_objects but never
    // collides: GD only hands it to destroyPlayer as a check (hooks_playlayer.cpp). Written out,
    // the model read it as a hazard on the spawn point and a ship or ball start died on tick 2
    // (two custom levels).
    PlayLayer* const pl = geode::cast::typeinfo_cast<PlayLayer*>(l);
    GameObject* const anticheat = pl ? pl->m_anticheatSpike : nullptr;
#if defined(__ANDROID__)
    GameObject* const lastObject = l->m_objects->count() > 0
        ? static_cast<GameObject*>(l->m_objects->objectAtIndex(l->m_objects->count() - 1))
        : nullptr;
#endif
    for (auto* obj : geode::cocos::CCArrayExt<GameObject*>(l->m_objects)) {
#if defined(__ANDROID__)
        const bool antiCheatFallback = obj && obj == lastObject
            && obj->m_objectID == 8
            && std::fabs(obj->getPositionX()) <= 0.01f
            && std::fabs(obj->getPositionY() - 105.0f) <= 0.01f;
        if (!obj || obj == anticheat || antiCheatFallback) continue;
#else
        if (!obj || obj == anticheat) continue;
#endif
        auto r = obj->getObjectRect();
        double sy0 = 0.0, sy1 = 0.0;
        int shz = 0, sdir = 0, sup = 0;
        if ((int)obj->m_objectType == 25) {
            sy0 = obj->slopeYPos(r.origin.x);
            sy1 = obj->slopeYPos(r.origin.x + r.size.width);
            shz = obj->m_slopeIsHazard ? 1 : 0;
            sdir = obj->m_slopeDirection;
            sup = obj->m_slopeUphill ? 1 : 0;
        }
        double tpy = 0.0, tpex = 0.0, tpey = 0.0;
        int tpg = 0, tpix = 0, tpiy = 0;
        int tpfm = 0;
        int tpsave = 0;
        double tprx = 0.0, tpry = 0.0;
        float tpf = 0.f, tpang = 0.f, tprmod = 0.f, tprmin = 0.f, tprmax = 0.f;
        // The teleport TRIGGER (id 3022) is a TeleportPortalObject too, created as a trigger:
        // EffectGameObject::triggerObject (0x4a5f30, its id table at 0x4a8384 / 0x4a8350) sends it
        // to the same teleportPlayer with no player, which then moves player 1 to the target
        // group's object, honouring the same gravity mode and ignoreX/Y. Its row is type 20, so
        // leveldp reads none of these columns from it unless it asks for them.
        // The teleport ORB (GameObjectType 46, id 3027) as well: PlayerObject::ringJump (0x398c00,
        // its type 46 branch at 0x398faf) hands the ring itself to teleportPlayer as the portal,
        // with the player that pressed it. Taken only when the object really is one.
        if ((int)obj->m_objectType == 28 || obj->m_objectID == 3022
            || ((int)obj->m_objectType == 46
                && geode::cast::typeinfo_cast<TeleportPortalObject*>(obj))) {
            auto* tp = static_cast<TeleportPortalObject*>(obj);
            tpy = obj->getRealPosition().y + tp->m_teleportYOffset;
            tpg = tp->m_gravityMode;
            tpix = tp->m_ignoreX ? 1 : 0;
            tpiy = tp->m_ignoreY ? 1 : 0;
            tpsave = tp->m_saveOffset ? 1 : 0;
            if (tpsave) {
                const auto rp = obj->getRealPosition();
                tprx = (double)rp.x;
                tpry = (double)rp.y;
            }
            GameObject* exitObj = nullptr;
            if (tp->m_orangePortal) {
                exitObj = tp->m_orangePortal;
                auto ep = tp->m_orangePortal->getRealPosition();
                tpex = ep.x;
                tpey = ep.y;
            } else if (tp->m_targetGroupID > 0) {
                // 2nd path of teleportPlayer (0x20fe8a): without a partner it
                // picks one member of the m_targetGroupID group. With several
                // members it picks RANDOMLY via an LCG, but with one it is
                // deterministic at index 0 (the cmp eax,1 at 0x20feb6 skips the
                // RNG). Both 2902s in lv22 were single-member groups (the
                // decorations uid 6435/6436).
                auto* grp = l->getGroup(tp->m_targetGroupID);
                const int n = grp ? (int)grp->count() : 0;
                if (n >= 1) {
                    auto* ex = static_cast<GameObject*>(grp->objectAtIndex(0));
                    exitObj = ex;
                    auto ep = ex->getRealPosition();
                    tpex = ep.x;
                    tpey = ep.y;
                }
                if (n != 1)
                    geode::log::info("solver: teleport uid {} target group {} has {} "
                              "members (random exit - NOT deterministic)",
                              obj->m_uniqueID, tp->m_targetGroupID, n);
            }
            // The velocity teleportPlayer gives after the move (0x2103e7..0x2105c8):
            // tpfm bit 0 m_staticForceEnabled (345), bit 1 m_staticForceAdditive (443),
            // bit 2 m_redirectForceEnabled (347, which wins over the static force);
            // tpf m_staticForce (346); tprmod / tprmin / tprmax the redirect's
            // m_redirectForceMod / Min / Max, passed to PlayerObject::redirectPlayerForce
            // (0x39fc60). tpang is the direction both use, in degrees, computed in float as
            // the game does: from the exit when there is one -- (flipped in x ? 180 : 0) +
            // (an exit of id 38 / 747 / 749 / 2064 / 2902 ? 180 : 90) - its rotation
            // (0x210105..0x210173) -- else from the portal itself, (flipped in x ? 180 :
            // 0) - its rotation (0x2103ba). A random exit (several members) takes member 0.
            tpfm = (tp->m_staticForceEnabled ? 1 : 0) | (tp->m_staticForceAdditive ? 2 : 0)
                   | (tp->m_redirectForceEnabled ? 4 : 0);
            tpf = tp->m_staticForce;
            tprmod = tp->m_redirectForceMod;
            tprmin = tp->m_redirectForceMin;
            tprmax = tp->m_redirectForceMax;
            if (exitObj) {
                const int eid = exitObj->m_objectID;
                const bool portalLike = eid == 38 || eid == 747 || eid == 749 || eid == 2064
                                        || eid == 2902;
                const float a = (portalLike ? 180.f : 90.f) - exitObj->getRotation();
                tpang = (exitObj->m_isFlipX ? 180.f : 0.f) + a;
            } else {
                tpang = (obj->m_isFlipX ? 180.f : 0.f) - obj->getRotation();
            }
        }
        double tw = 0.0;
        if (obj->m_objectID == 1935)
            tw = static_cast<EffectGameObject*>(obj)->m_timeWarpTimeMod;
        // Zoom (id 1913). The invisible ceiling is "270 / camera zoom", not a
        // per-mode constant (measured: (pmax-pmin) * camscale = exactly 270.000
        // holds for cube/spider/ball/swing/robot alike). The value is eased, so
        // duration and easing are needed too. lv1-21 have 0 of 1913; only lv22
        // has 20
        double zm = 0.0, zdur = 0.0, zrate = 0.0;
        int zease = 0;
        if (obj->m_objectID == 1913) {
            auto* e = static_cast<EffectGameObject*>(obj);
            zm = e->m_zoomValue;
            zdur = e->m_duration;
            zease = (int)e->m_easingType;
            zrate = e->m_easingRate;
        }
        // [Important] id 2900 is not a "rotation": it SETS THE DIRECTION AS AN
        // ABSOLUTE VALUE. m_groundDirection = new travel direction (1=up 2=down
        // 3=left 4=right), m_moveDirection = new gravity direction. From rot
        // alone, two objects with the same orot=0 cannot be told apart when one
        // travels +X and the other -X (= backwards).
        // Measured 2026-08-15, matches for all 20 activations in lv22 (details
        // in memory).
        int mvdir = 0, gnddir = 0;
        // Velocity change (2026-08-19, target 5): when editvel=m_editVelocity(169)
        // is set, vy at the switch tick becomes "travel speed × vmody" (the
        // default for a missing key is 0.0, and that was the real cause of the
        // "starts from rest" at lv22 t=4,665).
        // ovrvel=m_overrideVelocity(584) is an absolute assignment, not a
        // multiplication. The parsed member values are dumped, so GD's own
        // defaults carry over as-is.
        int editvel = 0, ovrvel = 0, dontslide = 0;
        float vmodx = 0.f, vmody = 0.f;
        if (obj->m_objectID == 2900) {
            auto* rg = static_cast<RotateGameplayGameObject*>(obj);
            mvdir = rg->m_moveDirection;
            gnddir = rg->m_groundDirection;
            editvel = rg->m_editVelocity ? 1 : 0;
            ovrvel = rg->m_overrideVelocity ? 1 : 0;
            dontslide = rg->m_dontSlide ? 1 : 0;
            vmodx = rg->m_velocityModX;
            vmody = rg->m_velocityModY;
        }
        // [Important] id 2899 is NOT backwards travel but the Options trigger
        // (GameOptionsTrigger). All 10 in lv22 exist to "kill / restore the
        // player's controls"; the m_controlsDisabled transitions measured in GD
        // (endtrace=1, 2026-08-18) are
        //   t=13,461 x=15,255 ON / t=14,225 x=15,765 OFF /
        //   t=18,259 x=22,275 ON / t=18,613 x=22,305 OFF /
        //   t=19,152 x=21,435 ON / t=19,577 x=21,465 OFF /
        //   t=20,110 x=22,325 ON / t=20,488 x=22,275 OFF
        // which match the x of the 10 exactly. During this the button is
        // COMPLETELY IGNORED (neither presses nor the cube's held re-jump
        // happen). No vertical overlap is needed (the trigger is at cy=1,995
        // and the player fired it at 1,890-1,920).
        // Values are GameOptionsSetting: On=1 (= disable controls) / Off=-1
        // (= restore) / Disabled=0 (= leave this item alone).
        // Flip flags and the "no effects / no touch" flags. A pad's orientation
        // does NOT show in rot: a pad attached to the ceiling still has rot=0,
        // and up/down is held by m_isFlipY. The blue pad uid1823 (11085,327) in
        // lv10 has a box that fully overlaps the player yet GD never fires it,
        // while the other 67 in the same level fire even on a |dy|=17.8 graze —
        // geometry cannot explain it, so emit the per-object differences.
        const int flx = obj->m_isFlipX ? 1 : 0;
        const int fly = obj->m_isFlipY ? 1 : 0;
        const int nofx = obj->m_hasNoEffects ? 1 : 0;
        const int notch = obj->m_isNoTouch ? 1 : 0;
        int optp1 = 0, optp2 = 0, optudg = 0;
        if (obj->m_objectID == 2899) {
            auto* go = static_cast<GameOptionsTrigger*>(obj);
            optp1 = (int)go->m_disableP1Controls;
            optp2 = (int)go->m_disableP2Controls;
            optudg = (int)go->m_unlinkDualGravity;
        }
        // The trigger properties the x-crossing queue and the band need. Read
        // from the typed members like every other column here, not from a raw
        // property table: an EffectGameObject parses them at load and the
        // members are what the game itself then reads.
        int touch = 0, spawn = 0, chan = 0, axis = 0, exstat = 0, freem = 0, rev = 0;
        if (auto* e = geode::cast::typeinfo_cast<EffectGameObject*>(obj)) {
            rev = e->m_isReverse ? 1 : 0;
            touch = e->m_isTouchTriggered ? 1 : 0;
            spawn = e->m_isSpawnTriggered ? 1 : 0;
            chan = e->m_channelValue;
            axis = (int)e->m_moveTargetMode;
            // Free Mode, property 111. The name reads as a camera setting and
            // the field is one -- it frees the camera from the mode's band,
            // which is exactly why the band stops being written -- and the
            // bindings' own source carries `// property 111` directly above it,
            // which is a stronger identification than matching an offset.
            freem = e->m_cameraIsFreeMode ? 1 : 0;
        }
        if (auto* c = geode::cast::typeinfo_cast<CameraTriggerGameObject*>(obj))
            exstat = c->m_exitStatic ? 1 : 0;
        int multiAct = 0, noMultiAct = 0;
        if (auto* eg = geode::cast::typeinfo_cast<EnhancedGameObject*>(obj)) {
            multiAct = eg->m_isMultiActivate ? 1 : 0;
            noMultiAct = eg->m_isNoMultiActivate ? 1 : 0;
        }
        // claim: a spawn / toggle orb's Claim Touch (RingObject::m_claimTouch, +0x740, property 445). RingObject::customObjectSetup (0x643d70) reads it only for a type 0x24 object;
        // pushButton (0x4f6200) fires such a ring alone and clears the hold, playerTouchedRing (0x31f5a0) does not fire it on a touch. 0 on every other row.
        int claim = 0;
        if ((int)obj->m_objectType == 36)
            if (auto* ro = geode::cast::typeinfo_cast<RingObject*>(obj)) claim = ro->m_claimTouch ? 1 : 0;
        double gmod = 0.0;
        int gpl = 0;
        if (obj->m_objectID == 2066) {
            auto* e = static_cast<EffectGameObject*>(obj);
            gmod = e->m_gravityValue;
            gpl = (e->m_targetPlayer1 ? 1 : 0) | (e->m_targetPlayer2 ? 2 : 0)
                  | (e->m_followCPP ? 4 : 0);
        }
        int pcctl = 0;
        if (obj->m_objectID == 1932) {
            auto* pc = static_cast<PlayerControlGameObject*>(obj);
            pcctl = (pc->m_stopJump ? 1 : 0) | (pc->m_stopMove ? 2 : 0) | (pc->m_stopRotation ? 4 : 0)
                    | (pc->m_stopSlide ? 8 : 0) | (pc->m_targetPlayer1 ? 16 : 0) | (pc->m_targetPlayer2 ? 32 : 0);
        }
        rf << obj->m_objectID << "," << (int)obj->m_objectType << ","
           << (r.origin.x + r.size.width * 0.5f) << ","
           << (r.origin.y + r.size.height * 0.5f) << ","
           << r.size.width << "," << r.size.height << ","
           << (int)obj->m_groupCount << "," << obj->m_uniqueID << ","
           << obj->m_objectRadius << "," << obj->getRotation() << ","
           << sy0 << "," << sy1 << "," << shz << "," << sdir << "," << sup
           << "," << obj->m_width << "," << obj->m_height
           << "," << tpy << "," << tpg << "," << tpix << "," << tpiy
           << "," << tw
           << "," << zm << "," << zdur << "," << zease << "," << zrate
           << "," << mvdir << "," << gnddir
           << "," << optp1 << "," << optp2
           << "," << flx << "," << fly << "," << nofx << "," << notch
           << "," << tpex << "," << tpey
           << "," << (obj->m_isDisabled ? 1 : 0)
           << "," << editvel << "," << vmodx << "," << vmody << "," << ovrvel
           << "," << forceOf(obj)
           << "," << freem << "," << touch << "," << spawn << "," << chan
           << "," << axis << "," << exstat << "," << rev
           << "," << (int)(unsigned char)reinterpret_cast<const char*>(obj)[offsetof(GameObject, m_isPassable)]
           << "," << multiAct << "," << noMultiAct
           << "," << gmod << "," << gpl
           << "," << dontslide
           << "," << tpfm << "," << tpf << "," << tpang
           << "," << tprmod << "," << tprmin << "," << tprmax
           << "," << optudg
           << "," << (obj->m_hasExtendedCollision ? 1 : 0)
           << "," << tpsave << "," << tprx << "," << tpry
           << "," << pcctl
           // scx,scy: m_scaleX / m_scaleY (GameObject). w0,h0 are the unscaled sprite size, and a turned object's bound alone cannot
           // give both scales when the turn is a multiple of 45 degrees (the two bound equations coincide), so a pad stretched along
           // one axis only was rebuilt with the uniform factor. Appended at the END; a reader that knows the name reads them.
           << "," << obj->m_scaleX << "," << obj->m_scaleY
           << "," << obj->m_positionX << "," << obj->m_positionY
           << "," << claim
           << "," << obj->m_startScaleX << "," << obj->m_startScaleY
           << "\n";
    }
}



inline void writeStopDump(GJBaseGameLayer* l, GDsolverFiles& files) {
    static GJBaseGameLayer* s_done = nullptr;
    if (s_done == l) return;
    s_done = l;
#if defined(GEODE_IS_WINDOWS) && GEODE_COMP_GD_VERSION >= 22090
    std::ostringstream sf;
    sf << "uid,id,target,mode,usecontrol,controlid\n";
    // areaeffect.txt: the Effect ID of every Area trigger (EnterEffectObject::m_effectID, +0x7d8; 3006..3010 and the Edit Area 3011..3015), which an Area Stop (3024) matches on its own +0x5c8; `uid,id,effectid,useeffectid`
    // multi.txt: every trigger object's m_isMultiTriggered (+0x690, property 87), spawn and touch flags; SpawnObject (GJBaseGameLayer 0x3227a0) fires a spawn-triggered trigger only when this is set or the object's virtual at +0x578 is 0; `uid,multi,spawn,touch`
    std::ostringstream mf;
    mf << "uid,multi,spawn,touch\n";
    std::ostringstream af;
    af << "uid,id,effectid,useeffectid\n";
    bool logged = false;
    for (auto* obj : geode::cocos::CCArrayExt<GameObject*>(l->m_objects)) {
        if (!obj) continue;
        auto* e = geode::cast::typeinfo_cast<EffectGameObject*>(obj);
        if (!e) continue;
        mf << obj->m_uniqueID << "," << (e->m_isMultiTriggered ? 1 : 0) << "," << (e->m_isSpawnTriggered ? 1 : 0) << "," << (e->m_isTouchTriggered ? 1 : 0) << "\n";
        if (obj->m_objectID >= 3006 && obj->m_objectID <= 3015)
            if (auto* ee = geode::cast::typeinfo_cast<EnterEffectObject*>(obj)) af << obj->m_uniqueID << "," << obj->m_objectID << "," << ee->m_effectID << "," << (ee->m_useEffectID ? 1 : 0) << "\n";
        const bool stop = obj->m_objectID == 1616;
        if (!stop && e->m_controlID == 0) continue;
        int mode = -1;
        if (stop)
            if (auto* tc = geode::cast::typeinfo_cast<TriggerControlGameObject*>(obj)) {
                const char* base = reinterpret_cast<const char*>(tc);
                const char* after = reinterpret_cast<const char*>(&tc->m_triggerControlFrame) + sizeof(std::string);
                mode = *reinterpret_cast<const int*>(after);
                if (!logged) {
                    geode::log::info("stopdump: m_triggerControlFrame=+{:#x} mode read at +{:#x}", (size_t)(reinterpret_cast<const char*>(&tc->m_triggerControlFrame) - base), (size_t)(after - base));
                    logged = true;
                }
            }
        sf << obj->m_uniqueID << "," << obj->m_objectID << "," << e->m_targetGroupID << "," << mode << "," << (e->m_targetControlID ? 1 : 0) << "," << e->m_controlID << "\n";
    }
files.stopDump = sf.str();
    files.multi = mf.str();
    files.areaEffects = af.str();
#endif
}

inline void writeTrigExt(GJBaseGameLayer* l, GDsolverFiles& files) {
    static GJBaseGameLayer* s_done = nullptr;
    if (s_done == l) return;
    s_done = l;
#if GEODE_COMP_GD_VERSION >= 22090
    std::ostringstream tf;
    tf << "uid,id,cx,cy,ord,chan,spawn,touch,target,center,tp1,tp2,mva,ctr,item1,item2,i1mode,i2mode,tgtmode,mod1,mod2,res1,res2,res3,tol,rnd1,rnd2,sgn1,sgn2,actgrp,itemraw,tfscx,tfscy,tf450,tf451,tfonlymove,tfdivx,tfdivy,tfrelrot,tfrelscale,flxmod,flymod,arprio,aru7d8,arrange,aru7fc,arch,aruse,varidx\n";
    auto mainObj = [&](int g) -> int {   // tryGetMainObject: the registered parent first, else the group's only member
        if (g <= 0) return 0;
        GameObject* m = nullptr;
        if (l->m_parentGroupsDict)
            if (auto* pa = static_cast<cocos2d::CCArray*>(l->m_parentGroupsDict->objectForKey(g)); pa && pa->count() > 0)
                m = static_cast<GameObject*>(pa->objectAtIndex(0));
        if (!m)
            if (auto* gr = l->getGroup(g); gr && gr->count() == 1) m = static_cast<GameObject*>(gr->objectAtIndex(0));
        return m ? m->m_uniqueID : -1;
    };
    long long n = 0, nE = 0;
    std::ostringstream af;   // areaedit.txt, opened by the first Edit Area trigger
    bool areaEditStarted = false;
    for (auto* obj : geode::cocos::CCArrayExt<GameObject*>(l->m_objects)) {
        if (!obj) continue;
        auto* e = geode::cast::typeinfo_cast<EffectGameObject*>(obj);
        if (e) ++nE;
        if (!e || !obj->m_isTrigger) continue;
        auto tr = obj->getObjectRect();
        tf << obj->m_uniqueID << "," << obj->m_objectID << "," << (tr.origin.x + tr.size.width * 0.5f) << "," << (tr.origin.y + tr.size.height * 0.5f) << ","
           << e->m_ordValue << "," << e->m_channelValue << "," << (e->m_isSpawnTriggered ? 1 : 0) << "," << (e->m_isTouchTriggered ? 1 : 0) << ","
           << e->m_targetGroupID << "," << e->m_centerGroupID << "," << (e->m_targetPlayer1 ? 1 : 0) << "," << (e->m_targetPlayer2 ? 1 : 0) << ",";
        const int ga = e->m_targetModCenterID > 0 ? e->m_targetModCenterID : e->m_targetGroupID;
        tf << (e->m_useMoveTarget ? mainObj(ga) : 0) << "," << mainObj(e->m_centerGroupID) << "," << e->m_itemID << "," << e->m_itemID2 << ",";
        if (auto* it = geode::cast::typeinfo_cast<ItemTriggerGameObject*>(obj))
            tf << it->m_item1Mode << "," << it->m_item2Mode << "," << it->m_targetItemMode << "," << it->m_mod1 << "," << it->m_mod2 << "," << it->m_resultType1 << ","
               << it->m_resultType2 << "," << it->m_resultType3 << "," << it->m_tolerance << "," << it->m_roundType1 << "," << it->m_roundType2 << "," << it->m_signType1 << ","
               << it->m_signType2 << ",";
        else
            tf << "-1,-1,-1,0,0,-1,-1,-1,0,-1,-1,-1,-1,";
        tf << (e->m_activateGroup ? 1 : 0) << ",";
        {   // the Item trigger's words at +0x740 .. +0x770 as the game stores them (hex), so the bindings' member names can be checked against the offsets the game's own code reads (activateItemCompareTrigger 0x33d310)
            if (geode::cast::typeinfo_cast<ItemTriggerGameObject*>(obj) || obj->m_objectID == 3022 || obj->m_objectID == 1817) {   // (a Teleport trigger's words from +0x740 to +0x7a0 too: GJBaseGameLayer::teleportPlayer 0x315f20 reads +0x748 (the exit object), +0x754, +0x759, +0x75c, +0x771/2, +0x774, +0x779..b)
                const char* b = reinterpret_cast<const char*>(obj);
                char buf[16];
                // a Pickup trigger (1817, CountTriggerGameObject::triggerObject 0x65c2b0) reads count +0x740, mode +0x744, override byte +0x749, factor float +0x74c; an Item Persist (3641, activatePersistentItemTrigger 0x33d730)
                // reads the flag bytes +0x774 .. +0x777 (enable, all, reset, timer): the words to +0x750 / +0x774 (T57)
                const int offEnd = obj->m_objectID == 3022 ? 0x7a0 : obj->m_objectID == 1817 ? 0x750 : obj->m_objectID == 3641 ? 0x774 : 0x770;
                for (int off = 0x740; off <= offEnd; off += 4) {
                    std::snprintf(buf, sizeof(buf), "%08x", *reinterpret_cast<const unsigned*>(b + off));
                    tf << (off == 0x740 ? "" : ":") << buf;
                }
            } else tf << "-";
        }
        // the Transform trigger's parameters (TransformTriggerGameObject, id 2067; named members): the object scale (properties 150 / 151), the skew (450 / 451), only-move (133), divide x / y (153 / 154), relative rotation (452),
        // relative scale (577); "-" on every other row. Appended at the end of the row, after itemraw: the earlier columns keep their places.
        if (auto* tt = geode::cast::typeinfo_cast<TransformTriggerGameObject*>(obj))
            tf << "," << tt->m_objectScaleX << "," << tt->m_objectScaleY << "," << tt->m_property450 << "," << tt->m_property451 << "," << (tt->m_onlyMove ? 1 : 0) << ","
               << (tt->m_divideX ? 1 : 0) << "," << (tt->m_divideY ? 1 : 0) << "," << (tt->m_relativeRotation ? 1 : 0) << "," << (tt->m_relativeScale ? 1 : 0);
        else
            tf << ",-,-,-,-,-,-,-,-,-";
        // the Follow trigger (id 1347; EffectGameObject, properties 72 / 73) and the Area triggers' sort words (EnterEffectObject, ids 3006..3010: m_priority = property 341, m_unk7d8 and m_areaRange and m_unk7fc, which of the
        // last three is the second sort key of processAreaEffects' comparator is read off the order file; m_enterChannel 344, m_useEffectID 355) and every object's variance index (GameObject::m_varianceIndex, 0 = none); "-" where
        // the class has none. Appended after the Transform columns: the earlier columns keep their places.
        if (obj->m_objectID == 1347) tf << "," << e->m_followXMod << "," << e->m_followYMod; else tf << ",-,-";
        if (auto* en = geode::cast::typeinfo_cast<EnterEffectObject*>(obj); en && obj->m_objectID >= 3006 && obj->m_objectID <= 3010)
            tf << "," << en->m_priority << "," << en->m_unk7d8 << "," << en->m_areaRange << "," << en->m_unk7fc << "," << en->m_enterChannel << "," << (en->m_useEffectID ? 1 : 0);
        else
            tf << ",-,-,-,-,-,-";
        tf << "," << obj->m_varianceIndex;
        tf << "\n";
        ++n;
        if (obj->m_objectID >= 3011 && obj->m_objectID <= 3015) {   // Edit Area (3011..3015): triggerAreaEffect 0x32fe50 -> EnterEffectInstance::loadTransitions 0x209ae0 reads these words
            if (!areaEditStarted) {
                areaEditStarted = true;
                af << "uid,id,cx,cy,target,effectid,useeffectid,dur,etype,erate,intype,inrate,inbuf,outtype,outrate,outbuf,raw5a0,raw740\n";
            }
            af << obj->m_uniqueID << "," << obj->m_objectID << "," << (tr.origin.x + tr.size.width * 0.5f) << "," << (tr.origin.y + tr.size.height * 0.5f) << "," << e->m_targetGroupID << ",";
            if (auto* en = geode::cast::typeinfo_cast<EnterEffectObject*>(obj))
                af << en->m_effectID << "," << (en->m_useEffectID ? 1 : 0) << "," << e->m_duration << "," << (int)e->m_easingType << "," << e->m_easingRate << "," << (int)en->m_easingInType << ","
                   << en->m_easingInRate << "," << en->m_easingInBuffer << "," << (int)en->m_easingOutType << "," << en->m_easingOutRate << "," << en->m_easingOutBuffer << ",";
            else
                af << "-1,-1," << e->m_duration << ",0,0,0,0,0,0,0,0,";
            const char* b = reinterpret_cast<const char*>(obj);
            char buf[16];
            for (int off = 0x5a0; off <= 0x5d0; off += 4) {
                std::snprintf(buf, sizeof(buf), "%08x", *reinterpret_cast<const unsigned*>(b + off));
                af << (off == 0x5a0 ? "" : ":") << buf;
            }
            af << ",";
            for (int off = 0x740; off <= 0x800; off += 4) {
                std::snprintf(buf, sizeof(buf), "%08x", *reinterpret_cast<const unsigned*>(b + off));
                af << (off == 0x740 ? "" : ":") << buf;
            }
            af << "\n";
        }
    }
    geode::log::info("trigext: {} trigger objects of {} effect objects", n, nE);
    files.triggerExtensions = tf.str();
    files.areaEdit = af.str();
#endif
}


inline void writeAreaTargets(GJBaseGameLayer* l, GDsolverFiles& files) {
    static GJBaseGameLayer* s_done = nullptr;
    if (s_done == l) return;
    s_done = l;
    // ---- areatargets.txt (cfg areadump=1): what the layer holds for an Area that works on parents ----------------------------------------------------------------
    // An Area trigger whose instance has a target-group index (EnterEffectInstance +0xc0, from the layer's key -> (index, count) map) is run by processAreaMoveGroupAction in two calls: the
    // objects that have no parent (array [index - 1]) and the parents (array [index]), each parent carrying along the children its dictionary (array [index + 1], keyed by the parent's
    // m_uniqueID) lists. The arrays are the layer's m_targetGroupsArray, filled when the level opens. Rows: `T trig key id` for every Area trigger (key = its entry in the map),
    // `M key index count` for the map, `A i uid ...` for a CCArray element, `D i parent:kid,kid ...` (one token per parent) for a CCDictionary element. Windows 2.209 only (these offsets are that build's).
#ifdef GEODE_IS_WINDOWS
    {
        std::ostringstream tf;
        tf << "# T trig index | A i uids | D i parent:kids ...\n";
        for (auto* obj : geode::cocos::CCArrayExt<GameObject*>(l->m_objects)) {
            if (!obj || obj->m_objectID < 3006 || obj->m_objectID > 3010) continue;
            // the trigger's key into the layer's (key -> index, count) map: GJBaseGameLayer's FUN_140330110 builds it as ((+0x739) + ((+0x738) + 10) * 10) * 1000000 + target group (+0x5c8)
            char* ob = reinterpret_cast<char*>(obj);
            const unsigned key = ((unsigned)(unsigned char)ob[0x739] + ((unsigned)(unsigned char)ob[0x738] + 10u) * 10u) * 1000000u + (unsigned)*reinterpret_cast<int*>(ob + 0x5c8);
            tf << "T " << obj->m_uniqueID << " " << key << " " << obj->m_objectID << "\n";
        }
        {   // ...and that map itself (std::unordered_map at the layer + 0x1060: its list head at +0x1068, a node = next, prev, key, index, count)
            char* lay = reinterpret_cast<char*>(l);
            char* head = *reinterpret_cast<char**>(lay + 0x1068);
            long long guard = 0;
            for (char* n = head ? *reinterpret_cast<char**>(head) : nullptr; n && n != head && guard < 100000; n = *reinterpret_cast<char**>(n), ++guard)
                tf << "M " << *reinterpret_cast<unsigned*>(n + 0x10) << " " << *reinterpret_cast<int*>(n + 0x14) << " " << *reinterpret_cast<int*>(n + 0x18) << "\n";
        }
        {   // the three bytes of an object that processAreaMoveGroupAction / moveAreaObject read: +0x2c8 (an x displacement is dropped), +0x520 (a child is not moved), +0x305 (the section range is skipped)
            std::string lx = "X", lk = "K", lp = "P";
            for (auto* obj : geode::cocos::CCArrayExt<GameObject*>(l->m_objects)) {
                if (!obj) continue;
                const char* ob = reinterpret_cast<const char*>(obj);
                if (ob[0x2c8]) lx += " " + std::to_string(obj->m_uniqueID);
                if (ob[0x520]) lk += " " + std::to_string(obj->m_uniqueID);
                if (ob[0x305]) lp += " " + std::to_string(obj->m_uniqueID);
            }
            tf << lx << "\n" << lk << "\n" << lp << "\n";
        }
        auto* arr = *reinterpret_cast<cocos2d::CCArray**>(reinterpret_cast<char*>(l) + offsetof(GJBaseGameLayer, m_targetGroupsArray));
        tf << "# targetGroupsArray " << (arr ? (int)arr->count() : -1) << " elements\n";
        for (unsigned i = 0; arr && i < arr->count(); ++i) {
            cocos2d::CCObject* o = arr->objectAtIndex(i);
            if (auto* a = geode::cast::typeinfo_cast<cocos2d::CCArray*>(o)) {
                tf << "A " << i;
                for (unsigned k = 0; k < a->count(); ++k)
                    if (auto* g = static_cast<GameObject*>(a->objectAtIndex(k))) tf << " " << g->m_uniqueID;
                tf << "\n";
            } else if (auto* d = geode::cast::typeinfo_cast<cocos2d::CCDictionary*>(o)) {
                tf << "D " << i;
                if (auto* keys = d->allKeys()) {
                    for (unsigned q = 0; q < keys->count(); ++q) {
                        auto* ki = geode::cast::typeinfo_cast<cocos2d::CCInteger*>(keys->objectAtIndex(q));
                        if (!ki) continue;
                        const int key = ki->getValue();
                        tf << " " << key << ":";
                        auto* kids = geode::cast::typeinfo_cast<cocos2d::CCArray*>(d->objectForKey(key));
                        if (kids)
                            for (unsigned k = 0; k < kids->count(); ++k) {
                                if (auto* g = static_cast<GameObject*>(kids->objectAtIndex(k))) tf << (k ? "," : "") << g->m_uniqueID;
                            }
                    }
                }
                tf << "\n";
            } else {
                tf << "? " << i << "\n";
            }
        }
        files.areaTargets = tf.str();
    }
#endif
}



inline void writeTriggerFiles(GJBaseGameLayer* l, GDsolverFiles& files,
                              const std::string& levelString) {
    const int reverseSync = readLevelHeaderIntForSolver(levelString, "kA42", -1);
    int endTriggers = 0;
    for (auto* object : geode::cocos::CCArrayExt<GameObject*>(l->m_objects))
        if (object && object->m_objectID == 3600) ++endTriggers;
    {
        std::ostringstream ff;
        ff << "uid,id,type,cx,cy,rot,scalex,scaley,radius,rectw,recth,"
              "force,minforce,maxforce,relative,range,forceid\n";
        long long n = 0;
        for (auto* obj : geode::cocos::CCArrayExt<GameObject*>(l->m_objects)) {
            auto* fb = geode::cast::typeinfo_cast<ForceBlockGameObject*>(obj);
            if (!fb) continue;
            const auto p = fb->getPosition();
            const auto r = fb->getObjectRect();
            ff << fb->m_uniqueID << "," << fb->m_objectID << ","
               << (int)fb->m_objectType << "," << p.x << "," << p.y << ","
               << fb->getRotation() << "," << fb->m_scaleX << ","
               << fb->m_scaleY << "," << fb->m_objectRadius << ","
               << r.size.width << "," << r.size.height << ","
               << fb->m_force << "," << fb->m_minForce << ","
               << fb->m_maxForce << "," << (fb->m_relativeForce ? 1 : 0) << ","
               << (fb->m_forceRange ? 1 : 0) << "," << fb->m_forceID << "\n";
            ++n;
        }
        geode::log::info("forceblocks: {} force blocks", n);
        files.forceBlocks = ff.str();
    }

    // ---- triggers.txt / objgroups.txt: the trigger mapping -------------------
    // grouptrace only emits "what was where and when". A touch-trigger gate does
    // not move until the player enters its box and so never shows in the
    // recording (a self-confirmation loop), so emit the relation "entering this
    // box releases the constraint on this set of uids".
    // The semantics are emitted too (added 2026-08-09). Previously the stance
    // was "do not implement easing/duration/move; leave verification of the
    // effect to the GD replay", but that was the real cause of the wall at
    // x=28,867 in lv20: of the 6 objects blocking the player's box, 5 had NOT A
    // SINGLE ROW in grouptrace, and the model, seeing the gate still closed,
    // wiped out the frontier in 7 ticks (maxAlive=12, capHits=0 = full
    // enumeration, all dead). GD flies 131px through the same spot.
    // The recording cannot be taken because of the self-confirmation loop: the
    // only way to record the gate opening is to reach it, and a model that sees
    // a closed gate cannot make a plan that reaches it.
    //
    // But 285 of the 292 triggers in lv20 are autonomous (touch=0/spawn=0) and
    // their effect is fully determined by the level data alone (of 62 Moves,
    // only 4 are touch). The culprit of the wall is one of them:
    //   uid=15728 id=901 cx=28545 target=40 dur=0.400185 oy=-105
    // The total displacement of uid 15929, the only one with a real recording,
    // matches at -104.975, and the 93 ticks it took roughly matches dur*240
    // (= GD 2.2 physics steps per second) = 96.
    //
    // Linear is NOT enough, though: matching the same recording against linear
    // interpolation deviates up to 12.4px midway, with residuals antisymmetric,
    // +11 at f=0.25 / -12 at f=0.75 = ease in-out. So the easing kind and rate
    // are emitted. lockToPlayer is emitted too (when set, the movement follows
    // the player, so it cannot be expressed as a static composition = a marker
    // to hand over to the recording side).
    // The activation condition was measured as "a plain overlap of the player's
    // hitbox and the trigger rect" (press / x crossing are irrelevant)
    {
        std::ostringstream tf;
        tf << "uid,id,cx,cy,w,h,target,center,touch,spawn,dur,ox,oy,"
              "ease,erate,lockx,locky,grav,gravmod,"
              // [2026-09-01] Appended, never inserted: a reader that stops at
              // gravmod keeps working, and the model does (nothing reads these
              // yet -- 008/009 do).
              // deg: the Rotate trigger's angle (id 1346). The one thing the
              // dump was missing to close the Rotate+Move composition; without
              // it the rotation has to be inferred from the recording.
              // t360/lockrot: [2026-09-01, second pass] deg ALONE IS NOT THE
              // ANGLE. m_rotationDegrees is only the remainder: whole turns
              // live in m_times360, and a Rotate that turns a group by two full
              // revolutions dumps deg=0. Measured on lv21 uid14789 -- deg=0,
              // while its group's uid15367 is recorded turning from +90 to
              // -629.997, i.e. -720 degrees. Eight of lv21's eighty Rotates are
              // this shape, and they are ALL THREE of the rotates whose group
              // also gets moved, so every subject that could test the
              // composition was uncomputable from the dump. The total is
              // m_times360 * 360 + m_rotationDegrees.
              // m_lockObjectRotation says whether each object's own rotation
              // follows the orbit, which decides its hitbox, not its centre.
              // ord/chan: the 2.2 trigger queue's ordering value and channel
              // (m_ordValue / m_channelValue). The queue's own build order is
              // NOT dumped -- setupLevelStart is not read yet -- so the
              // hypothesis 008/009 start from is "editor order = uid order",
              // and these two columns are what will confirm or refute it.
              // sord/sordd: the spawn ordering pair, same family.
              "deg,ord,chan,sord,sordd,t360,lockrot,"
              // [2026-09-04] Appended, never inserted, same rule as above: a
              // reader that stops at lockrot keeps working and every existing
              // dump stays valid.
              // sdelay: THE SPAWN TRIGGER'S DELAY (SpawnTriggerGameObject::
              // m_spawnDelay, key 63; see the writer). The `dur` column is m_duration, which a Spawn does not
              // use -- lv22's 141 spawns all read dur=0.5 because that is the
              // constructor's default, and the delay that actually schedules
              // the chain was not dumped at all. GD fires the chain
              // ceil(delay * 240) ticks later (0 = the same tick).
              // mvtgt/mvaxis/tmodctr/dirsnap/dirdist/dynmode: MOVE-TO. A Move
              // with m_useMoveTarget does not apply ox,oy at all -- it samples
              // getRealPosition(B) - getRealPosition(A) once, at the tick it
              // fires, so its offset depends on where the groups were by then.
              // lv22's uid18093 is one, and its displacement subtracts the
              // group's own accumulated travel (its source marker uid18094 is
              // itself a member of the group it moves). No static column can
              // express that; these say when to compute it.
              // silent: m_isSilent, which suppresses the trigger's effect.
              // What is still MISSING is the Stop trigger's mode (stop /
              // pause / resume). It is not a named member in the bindings --
              // the disassembly finds the flag on the COMMAND (cmd+0x72), not
              // on the trigger -- so lv22's twelve Stops are dumped without
              // saying which of the three they are.
              "sdelay,mvtgt,mvaxis,tmodctr,dirsnap,dirdist,dynmode,silent,togon,"
              // [2026-09-16] remap: a Spawn's (1268) group remap, property 442
              // (SpawnTriggerGameObject::m_remapObjects). A spawned trigger
              // acts on the REMAPPED group, not the one it names, so a chain
              // walked without this moves the template's group and misses the
              // real one. lv22's touch box uid17771 spawns group 493, whose
              // Moves target group 100 (six decorations) -- remapped to 508,
              // the block row the ball stands on. The level strings of lv1-22
              // hold 45 remaps, all in lv22. Written as the four raw ints of
              // each ChanceObject joined by ':' and entries by ';' ("-" when
              // empty), because which field holds the source and which the
              // target is checked against the level string, not assumed from
              // the member names.
              // [2026-09-20] THE ITEM COUNTERS, appended for the coin gates.
              // Four of the corpus' 66 coins are behind one: lv21's third waits
              // for ten id-1840 pickups (an Instant Count at target 10 spawns
              // the Move that brings it into reach), lv22's first waits for a
              // Count, and lv22's third for an Item Compare fed by a Touch. None
              // of that is visible in the columns above -- a Count trigger looks
              // like any other spawn with a target group -- so the search saw the
              // chain but never what opens it.
              //   item/item2: m_itemID / m_itemID2 (properties 80 / 95)
              //   count:      CountTriggerGameObject::m_pickupCount (77), the
              //               target the counter is compared against
              //   subcount:   m_subtractCount (78), a pickup that counts down
              //   actgrp:     m_activateGroup (56) for EVERY id, not just the
              //               Toggle the `togon` column above reports
              //   thold/ttog/tdual: the Touch trigger's mode (81 / 82 / 89),
              //               which decides whether a tap toggles or holds
              //   cmode:      CountTriggerGameObject::m_pickupTriggerMode (88),
              //               which of equals / larger / smaller the target is
              //               compared with. Exported rather than assumed: every
              //               Count in this corpus reads 0, and a rule written
              //               from that alone would be a guess about the other
              //               two.
              //   the ITEM COMPARE / ITEM EDIT block (id 3620 / 3619,
              //   ItemTriggerGameObject). lv22's third coin is behind one: a
              //   tap chain feeds it and it switches the coin's group on. Every
              //   field is exported rather than the two that look relevant,
              //   because which of them carries the comparison is exactly what
              //   is not known -- the names are the bindings' (properties
              //   476-486, 578/579), the meanings are to be read off the level
              //   this corpus already has.
              "remap,item,item2,count,subcount,actgrp,thold,ttog,tdual,cmode,"
              "i1mode,i2mode,tgtmode,mod1,mod2,res1,res2,res3,tol,rnd1,rnd2,"
              "sgn1,sgn2,"
              //   sponly:     a toggle ring's (1594, RingObject) m_isSpawnOnly
              //               (property 504): PlayerObject::ringJump SPAWNS its target
              //               group instead of toggling it (the second slot of the
              //               layer's +0x198 handler, taken when ring+0x741 is set).
              //               0 on everything that is not a RingObject.
              //   fyspd/fydel/fyoff/fymax: Follow Player Y's (1814) m_followYSpeed,
              //               m_followYDelay, m_followYOffset and m_followYMaxSpeed
              //               (properties 90 / 91 / 92 / 105). triggerObject hands the
              //               four to createPlayerFollowCommand (0x25cbf0), and
              //               processPlayerFollowActions (0x22ded0) moves every object of
              //               the target group toward player 1's y by a share of the gap
              //               each tick. Written on every row (the defaults where the
              //               row is not a 1814).
              //   lockcamx/lockcamy: a Move's m_lockToCameraX / m_lockToCameraY
              //               (properties 141 / 142): the group moves with the camera, as
              //               lockx/locky make it move with the player.
              //   events/evextra: an Event trigger's (EventLinkTrigger, 3604) m_eventIDs
              //               (property 430, ';'-separated GJGameEvent values, '-' on any other
              //               row) and m_extraID:m_extraID2 (447 / 525). Its crossing registers
              //               a listener (activateEventTrigger 0x232110); gameEventTriggered
              //               (0x231ff0) spawns the target group when one of the events happens.
              //   ctrobj: the uid of the object the game takes for m_centerGroupID, the way
              //               tryGetMainObject (0x224520) and processRotationActions (0x22b7f0)
              //               find it: the group's registered parent (m_parentGroupsDict, key 274)
              //               first, else the group's only member. -1 when neither exists (a Rotate
              //               then turns each object about itself), 0 with no centre group.
              //   movemodx/movemody: a Move's m_moveModX / m_moveModY (EffectGameObject): the multiplier on the player's (or camera's) step when the Move is locked
              //               to it -- 1 by default, but a level can set any value (a custom level's parallax thorns use -0.07: the group moves 7% of the player's
              //               step the other way). Written on every row; 1 where it is not set. Read by dp's lock machinery.
              //   advp:       an Advanced Follow trigger's (AdvancedFollowTriggerObject, 3016) own save string, GD's writing of the properties it parsed from the level:
              //               "key=value|key=value" over every key it writes (position and layer included), '-' on any other row. Which of those keys the trigger sets decides
              //               what it follows (138 = Target Player 1, 306 = X only, 307 = Y only, 71 = a group, 200 = Player 2, ...), and none of them is a column above.
              //               Read only by dp's Advanced Follow model; a dump without the column leaves it with nothing to act on.
              "sponly,fyspd,fydel,fyoff,fymax,lockcamx,lockcamy,events,evextra,ctrobj,movemodx,movemody,advp\n";
        // uid → groups it belongs to. One object can belong to several groups,
        // so the mapping is many-to-many
        std::ostringstream gf;
        gf << "uid,groups\n";
        // ...and the PICKUPS, which are what a Count trigger is waiting for.
        // A collectible carries an item id but no target group, so the trigger
        // filter below drops it -- and it must not be written into triggers.txt
        // instead: dp's chain walk treats every uid in that file as a trigger
        // (the 2899/2900 pair cost lv22 a touch chain that way, see the note
        // there), so this family gets its own file as they did.
        std::ostringstream itf;
        itf << "uid,id,cx,cy,w,h,item,points,pickup,toggle,subcount\n";
        long long nItem = 0;
        // Is m_isGroupDisabled the byte toggleGroup writes (+0x28e, 0x223cbc)? The
        // bindings carry no offsets, and grouptrace's `on` column reads this field,
        // so whether `on` can witness a toggle depends on the answer. Read off a
        // live object rather than inferred from the member order. Logged once.
        for (auto* obj : geode::cocos::CCArrayExt<GameObject*>(l->m_objects)) {
            if (!obj) continue;
            geode::log::info("offsets: GameObject::m_isGroupDisabled=+{:#x} "
                      "m_isGroupDisabledTemp=+{:#x}",
                      (size_t)(reinterpret_cast<char const*>(&obj->m_isGroupDisabled)
                               - reinterpret_cast<char const*>(obj)),
                      (size_t)(reinterpret_cast<char const*>(&obj->m_isGroupDisabledTemp)
                               - reinterpret_cast<char const*>(obj)));
            break;
        }
        long long nTrig = 0, nGrp = 0;
        for (auto* obj : geode::cocos::CCArrayExt<GameObject*>(l->m_objects)) {
            if (!obj) continue;
            if (obj->m_groupCount > 0 && obj->m_groups) {
                gf << obj->m_uniqueID;
                const int ng = std::min((int)obj->m_groupCount, 10);
                for (int i = 0; i < ng; ++i) gf << " " << (int)(*obj->m_groups)[i];
                gf << "\n";
                ++nGrp;
            }
            auto* e = geode::cast::typeinfo_cast<EffectGameObject*>(obj);
            // TRIED (2026-08-13): "also emit triggers without a target". The
            // reading was that gravity-changing triggers act on the player, not
            // on a group, and so were dropped by target==0. Could NOT tell them
            // apart: `m_gravityValue` defaults to 1.0 on every EffectGameObject,
            // so it is no criterion, and the row count just swelled from 291 to
            // 1,395. lv22 has no id 2066 (the 2.2 gravity trigger) either.
            // Next: hook `GJBaseGameLayer::flipGravity` (win 0x212b00) and look
            // directly at "who called it" (that settled the rotation sign in one
            // shot).
            // TRIED AND REVERTED (2026-09-01): letting the rotation-gameplay
            // pair (2899/2900) through this filter, so that 009 could read
            // their channel and ordering. They have no target group, so all
            // thirty of lv22's were being dropped -- but putting them in
            // triggers.txt is NOT inert. dp's chain walks resolve a uid by
            // asking whether it is a KNOWN TRIGGER (trig.find) and otherwise
            // treat it as a moved object, so thirty new keys turned thirty
            // objects into triggers, one touch chain came out empty, and lv22
            // went 153 touch triggers to 152 -- quick_regress FAILED (tracked
            // 16,886 -> 16,666). The family gets its own file below instead,
            // which leaves this one byte-identical.
            if (e && e->m_targetGroupID == 0
                && (e->m_collectibleIsPickupItem || e->m_itemID != 0)) {
                auto ir = obj->getObjectRect();
                itf << obj->m_uniqueID << "," << obj->m_objectID << ","
                    << (ir.origin.x + ir.size.width * 0.5f) << ","
                    << (ir.origin.y + ir.size.height * 0.5f) << ","
                    << ir.size.width << "," << ir.size.height << ","
                    << e->m_itemID << "," << e->m_collectiblePoints << ","
                    << (e->m_collectibleIsPickupItem ? 1 : 0) << ","
                    << (e->m_collectibleIsToggleTrigger ? 1 : 0) << ","
                    << (e->m_subtractCount ? 1 : 0) << "\n";
                ++nItem;
            }
            if (!e || e->m_targetGroupID == 0) continue;
            auto tr = obj->getObjectRect();
            // A Spawn's delay is SpawnTriggerGameObject::m_spawnDelay (property 63, +0x780), the float
            // SpawnTriggerGameObject::triggerObject (0x4b91f0) schedules the group by (plus a draw within
            // m_delayRange, property 556, which is not dumped). EffectGameObject::m_spawnTriggerDelay is another
            // field: it read 0 on every Spawn of the cov126 kits (14,736 rows; the level strings give 5,726 of
            // them a delay) and on all 141 of lv22's (34 with one).
            float sdelay = e->m_spawnTriggerDelay;
            if (auto* sp = geode::cast::typeinfo_cast<SpawnTriggerGameObject*>(obj)) sdelay = sp->m_spawnDelay;
            tf << obj->m_uniqueID << "," << obj->m_objectID << ","
               << (tr.origin.x + tr.size.width * 0.5f) << ","
               << (tr.origin.y + tr.size.height * 0.5f) << ","
               << tr.size.width << "," << tr.size.height << ","
               << e->m_targetGroupID << "," << e->m_centerGroupID << ","
               << (e->m_isTouchTriggered ? 1 : 0) << ","
               << (e->m_isSpawnTriggered ? 1 : 0) << ","
               << e->m_duration << "," << e->m_moveOffset.x << ","
               << e->m_moveOffset.y << ","
               // easing is emitted as the raw integer (GD's EasingType: 0=None,
               // 1=EaseInOut, 2=EaseIn, 3=EaseOut, 4-6=Elastic*, 7-9=Bounce*,
               // 10-12=Exp*, 13-15=Sine*, 16-18=Back*). The curve is identified
               // by matching against real recordings, so pass it through
               // uninterpreted here.
               << (int)e->m_easingType << "," << e->m_easingRate << ","
               << (e->m_lockToPlayerX ? 1 : 0) << ","
               << (e->m_lockToPlayerY ? 1 : 0) << ","
               // Values of triggers that change the player's gravity (the
               // columns are at the end, so old readers keep working)
               << e->m_gravityValue << "," << e->m_gravityMod << ","
               << e->m_rotationDegrees << "," << e->m_ordValue << ","
               << e->m_channelValue << "," << e->m_spawnOrder << ","
               << (e->m_spawnOrdered ? 1 : 0) << ","
               << e->m_times360 << ","
               << (e->m_lockObjectRotation ? 1 : 0) << ","
               << sdelay << ","
               << (e->m_useMoveTarget ? 1 : 0) << ","
               << (int)e->m_moveTargetMode << ","
               << e->m_targetModCenterID << ","
               << (e->m_isDirectionFollowSnap360 ? 1 : 0) << ","
               << e->m_directionModeDistance << ","
               << (e->m_isDynamicMode ? 1 : 0) << ","
               << (e->m_isSilent ? 1 : 0) << ","
               // togon: a Toggle's (1049) m_activateGroup -- 1 turns its target
               // group ON, 0 turns it OFF; -1 on every other id. dp needs it to
               // tell which way a touched toggle moves a group's disabled state
               // (toggleGroup 0x223bc0: +0x28e = counter < 0), because a group
               // switched off makes the rotation queue consume its 2900s without
               // firing them (checkSpawnObjects 0x21aad8). Appended at the end:
               // loadTrigRows reads the first 26 columns by position and nothing
               // else parses this file.
               << (obj->m_objectID == 1049 ? (e->m_activateGroup ? 1 : 0) : -1) << ",";
            {
                std::string rm;
                if (auto* sp = geode::cast::typeinfo_cast<SpawnTriggerGameObject*>(obj)) {
                    for (auto const& c : sp->m_remapObjects) {
                        if (!rm.empty()) rm += ";";
                        rm += std::to_string(c.m_groupID) + ":"
                            + std::to_string(c.m_oldGroupID) + ":"
                            + std::to_string(c.m_chance) + ":"
                            + std::to_string(c.m_unk00c);
                    }
                }
                tf << (rm.empty() ? std::string("-") : rm) << ",";
            }
            {
                // The item columns (see the header). m_pickupCount lives on the
                // Count subclass only, so it is -1 where the object is not one --
                // never 0, which is a legitimate target.
                int cnt = -1, cmode = -1;
                if (auto* c = geode::cast::typeinfo_cast<CountTriggerGameObject*>(obj)) {
                    cnt = c->m_pickupCount;
                    cmode = c->m_pickupTriggerMode;
                }
                tf << e->m_itemID << "," << e->m_itemID2 << "," << cnt << ","
                   << (e->m_subtractCount ? 1 : 0) << ","
                   << (e->m_activateGroup ? 1 : 0) << ","
                   << (e->m_touchHoldMode ? 1 : 0) << ","
                   << (int)e->m_touchToggleMode << ","
                   << (e->m_isDualMode ? 1 : 0) << "," << cmode;
                if (auto* it = geode::cast::typeinfo_cast<ItemTriggerGameObject*>(obj))
                    tf << "," << it->m_item1Mode << "," << it->m_item2Mode << ","
                       << it->m_targetItemMode << "," << it->m_mod1 << ","
                       << it->m_mod2 << "," << it->m_resultType1 << ","
                       << it->m_resultType2 << "," << it->m_resultType3 << ","
                       << it->m_tolerance << "," << it->m_roundType1 << ","
                       << it->m_roundType2 << "," << it->m_signType1 << ","
                       << it->m_signType2;
                else
                    tf << ",-1,-1,-1,0,0,-1,-1,-1,0,-1,-1,-1,-1";
                auto* ring = geode::cast::typeinfo_cast<RingObject*>(obj);
                tf << "," << ((ring && ring->m_isSpawnOnly) ? 1 : 0) << ","
                   << e->m_followYSpeed << "," << e->m_followYDelay << ","
                   << e->m_followYOffset << "," << e->m_followYMaxSpeed << ","
                   << (e->m_lockToCameraX ? 1 : 0) << "," << (e->m_lockToCameraY ? 1 : 0);
                {
                    std::string evs, evx = "0:0";
                    if (auto* ev = geode::cast::typeinfo_cast<EventLinkTrigger*>(obj)) {
                        for (const int id : ev->m_eventIDs) evs += (evs.empty() ? "" : ";") + std::to_string(id);
                        evx = std::to_string(ev->m_extraID) + ":" + std::to_string(ev->m_extraID2);
                    }
                    tf << "," << (evs.empty() ? "-" : evs) << "," << evx;
                }
                {
                    int ctr = 0;
                    if (e->m_centerGroupID > 0) {
                        ctr = -1;
                        GameObject* m = nullptr;
#if GEODE_COMP_GD_VERSION >= 22090
                        // 2.209: m_parentGroupsDict maps a group to the CCArray of the objects that are its parents (setGroupParent keeps
                        // the main one first). Read as an object it gave a uid taken out of whatever lay 0x39c bytes past the array, and
                        // where that page was not mapped the dump crashed the game.
                        if (l->m_parentGroupsDict)
                            if (auto* pa = static_cast<cocos2d::CCArray*>(l->m_parentGroupsDict->objectForKey(e->m_centerGroupID));
                                pa && pa->count() > 0)
                                m = static_cast<GameObject*>(pa->objectAtIndex(0));
#else
                        // 2.2081: the dictionary holds the parent object itself (measured: the dumps read this way carry real uids, and
                        // the same dump read as an array crashes in CCArray::count).
                        if (l->m_parentGroupsDict)
                            m = static_cast<GameObject*>(l->m_parentGroupsDict->objectForKey(e->m_centerGroupID));
#endif
                        if (!m)
                            if (auto* g = l->getGroup(e->m_centerGroupID); g && g->count() == 1)
                                m = static_cast<GameObject*>(g->objectAtIndex(0));
                        if (m) ctr = m->m_uniqueID;
                    }
                    std::string advp = "-";
                    if (auto* af = geode::cast::typeinfo_cast<AdvancedFollowTriggerObject*>(obj)) {
                        const std::string ss = af->getSaveString(l);
                        advp.clear();
                        for (size_t p = 0; p < ss.size();) {
                            const size_t c1 = ss.find(',', p);
                            if (c1 == std::string::npos) break;
                            size_t c2 = ss.find(',', c1 + 1);
                            if (c2 == std::string::npos) c2 = ss.size();
                            if (!advp.empty()) advp += "|";
                            std::string val = ss.substr(c1 + 1, c2 - c1 - 1);
                            // Key 57 (the groups): GD's save string writes more than the object has -- the real groups at both ends and, between them, words that change from one flight to the next
                            // (666.32370.9457.27136.501.666 and 666.488.666 for the one trigger of c146917834, whose m_groups holds 666), which put a different triggers.txt in every flight and so a different input signature in dp. The object's
                            // own groups (m_groupCount of them, as objgroups.txt reads them) are the value.
                            if (ss.compare(p, c1 - p, "57") == 0 && c1 - p == 2) {
                                val.clear();
                                if (obj->m_groups)
                                    for (int gi = 0; gi < std::min((int)obj->m_groupCount, 10); ++gi) val += (val.empty() ? "" : ".") + std::to_string((int)(*obj->m_groups)[gi]);
                                if (val.empty()) val = "-";
                            }
                            advp += ss.substr(p, c1 - p) + "=" + val;
                            p = c2 + 1;
                        }
                        if (advp.empty()) advp = "-";
                    }
                    tf << "," << ctr << "," << e->m_moveModX << "," << e->m_moveModY << "," << advp << "\n";
                }
            }
            ++nTrig;
        }
        geode::log::info("triggers: {} triggers with a target, {} grouped objects, "
                  "{} pickups", nTrig, nGrp, nItem);
        files.triggers = tf.str();
        files.objectGroups = gf.str();
        files.items = itf.str();
    }

    // ---- rotgameplay.txt: the 2.2 trigger queue's inputs ---------------------
    // 2900 (rotate gameplay) and 2899 carry no target group, so triggers.txt
    // cannot hold them (see the note at that filter -- putting them there
    // changes how dp's chain walks resolve a uid, and it cost lv22 a touch
    // trigger). A file of their own, the way levelsettings.txt is.
    //
    // What the queue needs (checkSpawnObjects, 0x21a8f0): the ACTIVE CHANNEL is
    // layer+0x33c and only rotateGameplay writes it, so each 2900 carries the
    // channel it switches to; each tick the game walks that one channel's array
    // from a per-channel counter and fires everything the player has passed.
    // chan is m_channelValue and ord is m_ordValue; the array's own build order
    // is NOT dumped (setupLevelStart is unread), which is the open question the
    // model has to answer from uid order or from a measurement.
    //
    // spx = m_spawnXPosition, dumped to settle whether the fire point is a
    // stored value or the object's own position: measured 0.000 on all thirty
    // of lv22's, while their cx spans 2,143..22,603, so it is the position.
    {
        std::ostringstream rf;
        // swarm/chanOnly/swch: the flag that gates a channel switch, the
        // "channel only" flag, and THE CHANNEL A 2900 SWITCHES TO.
        //
        // [2026-09-10] These were read raw at +0x754/+0x755/+0x758 because the
        // comment here said "this bindings version has neither m_changeChannel
        // nor m_targetChannelID". That was true of EffectGameObject, which is
        // what the cast below asks for, and FALSE of the class a 2900 actually
        // is: RotateGameplayGameObject declares m_changeChannel, m_channelOnly
        // and m_targetChannelID by name. The fields were missing from the base,
        // not from the bindings.
        //
        // Reading them off the base had one consequence, and it is visible in
        // the file: a 2899 is a GameOptionsTrigger, a DIFFERENT subclass that
        // has none of the three, so those offsets land outside it. Five of
        // lv22's ten 2899 rows came out 255/255/-1 and the other five came out
        // 1/0/1 -- the same three values on five objects sitting on five
        // different channels, which is what reading somebody else's memory
        // looks like rather than a field.
        //
        // Nothing downstream consumed it: every consumer is gated on either
        // `id == 2900` (step.hpp:390) or `rotIdx >= 0` (step.hpp:398,
        // cli.hpp:1825, frames.hpp:386), and rotIdx is -1 for a 2899 because
        // only id 2900 enters g_rotTrig (level_loader.hpp:1038). So this is
        // hygiene, not a behaviour fix -- but the numbers were in a file people
        // read, and one reader did take them for values.
        //
        // Asking for the derived type instead makes the distinction structural:
        // the cast fails for a 2899 and the row says "-", which is neither 0 nor
        // 255 and cannot be mistaken for either.
        rf << "uid,id,cx,cy,chan,ord,sord,sordd,spx,target,"
              "chanChanged,swarm,chanOnly,swch\n";
        long long n = 0;
        for (auto* obj : geode::cocos::CCArrayExt<GameObject*>(l->m_objects)) {
            if (!obj || (obj->m_objectID != 2900 && obj->m_objectID != 2899))
                continue;
            auto* e = geode::cast::typeinfo_cast<EffectGameObject*>(obj);
            if (!e) continue;
            auto tr = obj->getObjectRect();
            rf << obj->m_uniqueID << "," << obj->m_objectID << ","
               << (tr.origin.x + tr.size.width * 0.5f) << ","
               << (tr.origin.y + tr.size.height * 0.5f) << ","
               << e->m_channelValue << "," << e->m_ordValue << ","
               << e->m_spawnOrder << "," << (e->m_spawnOrdered ? 1 : 0) << ","
               << e->m_spawnXPosition << "," << e->m_targetGroupID << ","
               << (e->m_channelChanged ? 1 : 0) << ",";
            if (auto* r = geode::cast::typeinfo_cast<RotateGameplayGameObject*>(obj))
                rf << (r->m_changeChannel ? 1 : 0) << ","
                   << (r->m_channelOnly ? 1 : 0) << ","
                   << r->m_targetChannelID << "\n";
            else
                // A 2899 has no such fields. "-" rather than a number: a 0 here
                // would read as "does not switch the channel", which is a claim
                // about a field that does not exist on this object.
                rf << "-,-,-\n";
            ++n;
        }
        if (n) geode::log::info("rotgameplay: {} rotation-gameplay objects", n);
        files.rotGameplay = rf.str();
    }

    // ---- areas.txt: the area triggers (3006..3010) and what their effect reads ----------
    // dp's --areamove places an Area Move's objects by GD's formula (src/solver/areaenv.hpp) from the
    // state's own player; triggers.txt holds none of these fields. `special` is m_specialTarget, the centre
    // processAreaEffects (0x2283e0) reads at +0x614 (-1 P1, -2 P2, a group otherwise); `raw614` is that word
    // read raw, so the name can be checked against the offset in the file itself.
    {
        std::ostringstream af;
        af << "uid,id,cx,cy,target,special,raw614,center,dirType,xy,inbound,twoDir,len,lenV,off,offV,offY,offYV,"
              "modFront,modBack,deadzone,moveDist,moveDistV,angle,angleV,moveX,moveXV,moveY,moveYV,relative,"
              "relFade,eInType,eInRate,eInBuf,eOut,eOutType,eOutRate,eOutBuf,dur,scaleX,scaleXV,scaleY,scaleYV,"
              "rot,rotV\n";
        long long n = 0;
        for (auto* obj : geode::cocos::CCArrayExt<GameObject*>(l->m_objects)) {
            if (!obj || obj->m_objectID < 3006 || obj->m_objectID > 3010) continue;
            auto* e = geode::cast::typeinfo_cast<EnterEffectObject*>(obj);
            if (!e) continue;
            auto tr = obj->getObjectRect();
            af << obj->m_uniqueID << "," << obj->m_objectID << ","
               << (tr.origin.x + tr.size.width * 0.5f) << "," << (tr.origin.y + tr.size.height * 0.5f) << ","
               << e->m_targetGroupID << "," << e->m_specialTarget << ","
               << *reinterpret_cast<int*>(reinterpret_cast<char*>(e) + offsetof(EffectGameObject, m_specialTarget)) << "," << e->m_centerGroupID << ","
               << e->m_directionType << "," << (e->m_xyMode ? 1 : 0) << "," << (e->m_inbound ? 1 : 0) << ","
               << (e->m_twoDirections ? 1 : 0) << "," << e->m_length << "," << e->m_lengthVariance << ","
               << e->m_offset << "," << e->m_offsetVariance << "," << e->m_offsetY << "," << e->m_offsetYVariance
               << "," << e->m_modFront << "," << e->m_modBack << "," << e->m_deadzone << "," << e->m_moveDistance
               << "," << e->m_moveDistanceVariance << "," << e->m_moveAngle << "," << e->m_moveAngleVariance << ","
               << e->m_moveX << "," << e->m_moveXVariance << "," << e->m_moveY << "," << e->m_moveYVariance << ","
               << (e->m_relative ? 1 : 0) << "," << e->m_relativeFade << "," << (int)e->m_easingInType << ","
               << e->m_easingInRate << "," << e->m_easingInBuffer << "," << (e->m_easeOutEnabled ? 1 : 0) << ","
               << (int)e->m_easingOutType << "," << e->m_easingOutRate << "," << e->m_easingOutBuffer << ","
               << e->m_duration << "," << e->m_areaScaleX << "," << e->m_areaScaleXVariance << ","
               << e->m_areaScaleY << "," << e->m_areaScaleYVariance << "," << e->m_areaRotation << ","
               << e->m_areaRotationVariance << "\n";
            ++n;
        }
        if (n) geode::log::info("areas: {} area triggers", n);
        files.areas = af.str();
    }

    // ---- levelsettings.txt: the level's own compatibility flags -------------
    // Their own file rather than a column: they are ONE value per level, and
    // objrects is per object. Nothing reads it yet.
    //
    // kA39 = m_fixRadiusCollision is the one with a known consequence: it
    // chooses which of the two saw-collision branches GD takes (survey C1), and
    // every official level is expected to leave it and its siblings at 0. The
    // point of writing them down is the day one of them is not -- the same
    // reason the dump carries an out-of-bounds column nobody reads either.
    if (auto* ls = l->m_levelSettings) {
        std::ostringstream sf;
        sf << "fixRadiusCollision=" << (ls->m_fixRadiusCollision ? 1 : 0)
           << "\nfixGravityBug=" << (ls->m_fixGravityBug ? 1 : 0)
           << "\nfixNegativeScale=" << (ls->m_fixNegativeScale ? 1 : 0)
           << "\nfixRobotJump=" << (ls->m_fixRobotJump ? 1 : 0)
           << "\nenableImpulseFix=" << (ls->m_enableImpulseFix ? 1 : 0)
           << "\ndynamicLevelHeight=" << (ls->m_dynamicLevelHeight ? 1 : 0)
           << "\nplatformerMode=" << (ls->m_platformerMode ? 1 : 0)
           << "\nreverseGameplay=" << (ls->m_reverseGameplay ? 1 : 0)
           << "\n";
        // kA42 from the header, not from the member (level_entry.hpp levelHeaderReverseSync); no line when the level
        // string was not at hand, which dp reads as "unknown" (the debt is booked, as before the key existed).
        if (reverseSync >= 0) sf << "reverseSync=" << reverseSync << "\n";
        // ...and where GD ends the level (the solver's --goalgd): PlayLayer::checkForEnd finishes it when the
        // player reaches EndPortalObject::getSpawnPos, the portal's x - 300 / zoom (+ for a portal flipped in x).
        // 0 = no end portal. The End triggers (id 3600) are counted: they can finish it earlier.
        sf.precision(9);
        sf << "endPortalX=" << (l->m_endPortal ? l->m_endPortal->getPositionX() : 0.f)
           << "\nendPortalFlipX=" << ((l->m_endPortal && l->m_endPortal->m_flippedX) ? 1 : 0)
           << "\nendTriggers=" << endTriggers
           << "\n";
        // ...and a two-player level's own mode (kA10), written only then so that every other level's file is the bytes it was:
        // the solver gives the second body a button of its own and takes the gravity link away (dp frames.hpp g_twoPlayer).
        if (ls->m_twoPlayerMode) sf << "twoPlayer=1\n";
        // ...and Enable Player Squeeze (kA31, LevelSettingsObject +0x1c9), likewise only when set: GJBaseGameLayer's level start stores `!(+0x1c9 || layer+0x317e)` into both
        // players' +0xc48 and PlayerObject::postCollision's crush rule runs only while that is 0 (dp speed.hpp g_enablePlayerSqueeze).
        if (ls->m_enablePlayerSqueeze) sf << "enablePlayerSqueeze=1\n";
        files.levelSettings = sf.str();
        geode::log::info("levelsettings: fixRadiusCollision={} platformer={} "
                  "reverse={}", (int)ls->m_fixRadiusCollision,
                  (int)ls->m_platformerMode, (int)ls->m_reverseGameplay);
    }

    // ---- levelflags.txt: the 2.2 changes flag of the level and of its players -------------
    // PlayerObject::m_enable22Changes (+0xc4d in 2.209) is what ringJump tests before a spawn orb spends the press (dp --hsp22): the player's value is
    // NOT a function of the level's (the official lv22 is 0 on a level whose own flag is 0; one custom level is 1 on a level whose flag is 0), so it is
    // read from the player. Its own file and not a line of levelsettings.txt, which dp hashes into the input signature; dp reads it only with --levelflags,
    // which the loop names whenever the shadow of the press bytes is on (it is, unless the run's dparg says --no-hsshadow; repair.hpp hsShadowOn).
    {
        const int ls22 = l->m_levelSettings ? (l->m_levelSettings->m_enable22Changes ? 1 : 0) : -1;
        const int p22a = l->m_player1 ? (l->m_player1->m_enable22Changes ? 1 : 0) : -1;
        const int p22b = l->m_player2 ? (l->m_player2->m_enable22Changes ? 1 : 0) : -1;
        std::ostringstream ff;
        ff << "enable22Changes=" << ls22 << "\nplayer1Enable22Changes=" << p22a << "\nplayer2Enable22Changes=" << p22b << "\n";
        files.levelFlags = ff.str();
    }
}

inline bool exportGDsolverLevel(GJBaseGameLayer* layer,
                                std::string& csv,
                                GDsolverFiles& files,
                                std::string& reason) {
    if (!layer || !layer->m_objects) {
        reason = "Level object list is unavailable";
        return false;
    }
    auto* playLayer = geode::cast::typeinfo_cast<PlayLayer*>(layer);
    if (!playLayer) {
        reason = "PlayLayer is unavailable";
        return false;
    }
    std::ostringstream objectRows;
    objectRows << std::setprecision(9);
    writeObjRectsTo(objectRows, layer);
    csv = objectRows.str();
    files.objRects = csv;

    files.levelString = rawLevelStringForSolver(playLayer->m_level);
    writeTriggerFiles(layer, files, files.levelString);
    writeStopDump(layer, files);
    writeTrigExt(layer, files);
    writeAreaTargets(layer, files);

    if (csv.empty()) {
        reason = "No level geometry was exported";
        return false;
    }
    return true;
}

} // namespace autogd
