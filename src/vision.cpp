//
// YaPB, based on PODBot by Markus Klinge ("CountFloyd").
// Copyright © YaPB Project Developers <yapb@jeefo.net>.
//
// SPDX-License-Identifier: MIT
//

#include <yapb.h>

ConVar cv_max_nodes_for_predict ("max_nodes_for_predict", "25", "Maximum number for path length, to predict the enemy.", true, 15.0f, 256.0f);
ConVar cv_whose_your_daddy ("whose_your_daddy", "0", "Enables or disables extra hard difficulty for bots.");

// game console variables
ConVar mp_flashlight ("mp_flashlight", nullptr, Var::GameRef);

float Bot::isInFOV (const Vector &destination) {
   const float entityAngle = cr::wrapAngle360 (destination.yaw ()); // find yaw angle from source to destination...
   const float viewAngle = cr::wrapAngle360 (pev->v_angle.y); // get bot's current view angle...

   // return the absolute value of angle to destination entity
   // zero degrees means straight ahead, 45 degrees to the left or
   // 45 degrees to the right is the limit of the normal view angle
   const float absAngle = cr::abs (viewAngle - entityAngle);

   if (absAngle > 180.0f) {
      return 360.0f - absAngle;
   }
   return absAngle;
}

bool Bot::isInViewCone (const Vector &origin) {
   // this function returns true if the spatial vector location origin is located inside
   // the field of view cone of the bot entity, false otherwise. It is assumed that entities
   // have a human-like field of view, that is, about 90 degrees.

   return util.isInViewCone (origin, ent ());
}

bool Bot::seesItem (const Vector &destination, StringRef classname) {
   TraceResult tr {};

   // trace a line from bot's eyes to destination..
   game.testLine (getEyesPos (), destination, TraceIgnore::None, ent (), &tr);

   // check if line of sight to object is not blocked (i.e. visible)
   if (tr.flFraction < 1.0f && tr.pHit && !tr.fStartSolid) {
      return classname == tr.pHit->v.classname.str ();
   }
   return true;
}

bool Bot::seesEntity (const Vector &dest, bool fromBody) {
   TraceResult tr {};

   // trace a line from bot's eyes to destination...
   game.testLine (fromBody ? pev->origin : getEyesPos (), dest, TraceIgnore::Everything, ent (), &tr);

   // check if line of sight to object is not blocked (i.e. visible)
   return tr.flFraction >= 1.0f;
}

void Bot::setAimDirection () {
   uint32_t flags = m_aimFlags;

   // don't allow bot to look at danger positions under certain circumstances
   if (!(flags & (AimFlags::Grenade | AimFlags::Enemy | AimFlags::Entity))) {

      // check if narrow place and we're duck, do not predict enemies in that situation
      const bool duckedInNarrowPlace = isInNarrowPlace () && ((m_pathFlags & NodeFlag::Crouch) || (pev->button & IN_DUCK));

      if (duckedInNarrowPlace || isOnLadder () || isInWater () || (m_pathFlags & NodeFlag::Ladder) || (m_currentTravelFlags & PathFlag::Jump)) {
         flags &= ~(AimFlags::LastEnemy | AimFlags::PredictPath);
         m_canChooseAimDirection = false;
      }
   }

   if (flags & AimFlags::Override) {
      m_lookAt = m_lookAtSafe;
   }
   else if (flags & AimFlags::Grenade) {
      m_lookAt = m_throw;

      const float throwDistance = m_throw.distance (pev->origin);
      float coordCorrection = 0.0f;

      if (throwDistance > 100.0f && throwDistance < 800.0f) {
         coordCorrection = 0.25f * (m_throw.z - pev->origin.z);
      }
      else if (throwDistance >= 800.0f) {
         float angleCorrection = 37.0f * (throwDistance - 800.0f) / 800.0f;

         if (angleCorrection > 45.0f) {
            angleCorrection = 45.0f;
         }
         coordCorrection = throwDistance * cr::tanf (cr::deg2rad (angleCorrection)) + 0.25f * (m_throw.z - pev->origin.z);
      }
      m_lookAt.z += coordCorrection * 0.5f;
   }
   else if (flags & AimFlags::Enemy) {
      focusEnemy ();
   }
   else if (flags & AimFlags::Entity) {
      m_lookAt = m_entity;

      // do not look at hostages legs or stare at the floor approaching ground pickups
      if (m_pickupType == Pickup::Hostage) {
         m_lookAt.z += 48.0f;
      }
      else if (m_pickupType == Pickup::Weapon) {
         m_lookAt.z += 72.0f;
      }
      else if (m_pickupType == Pickup::DroppedC4 && pev->origin.distanceSq2d (m_entity) > cr::sqrf (64.0f)) {
         m_lookAt.z = getEyesPos ().z;
      }
   }
   else if (flags & AimFlags::LastEnemy) {
      m_lookAt = m_lastEnemyOrigin;

      // did bot just see enemy and is quite aggressive?
      if (m_seeEnemyTime + 2.0f - m_actualReactionTime + m_baseAgressionLevel > game.time ()) {

         // feel free to fire if shootable
         if (!usesSniper () && lastEnemyShootable ()) {
            m_wantsToFire = true;
         }
      }
   }
   else if (flags & AimFlags::PredictPath) {
      bool changePredictedEnemy = true;

      if (m_timeNextTracking < game.time () && m_trackingEdict == m_lastEnemy && util.isAlive (m_lastEnemy)) {
         changePredictedEnemy = false;
      }

      auto doFailPredict = [this] () -> void {
         if (m_timeNextTracking > game.time ()) {
            return; // do not fail instantly
         }
         m_aimFlags &= ~AimFlags::PredictPath;

         m_trackingEdict = nullptr;
         m_lookAtPredict = nullptr;
      };

      auto pathLength = m_lastPredictLength;
      auto predictNode = m_lastPredictIndex;

      auto isPredictedIndexApplicable = [&] () -> bool {
         if (!vistab.visible (m_currentNodeIndex, predictNode) || !vistab.visible (m_previousNodes[0], predictNode)) {
            predictNode = kInvalidNodeIndex;
            pathLength = kInfiniteDistanceLong;
         }
         return graph.exists (predictNode) && pathLength < cv_max_nodes_for_predict.int_ ();
      };

      if (changePredictedEnemy) {
         if (isPredictedIndexApplicable ()) {
            m_lookAtPredict = graph[predictNode].origin + pev->view_ofs;

            m_timeNextTracking = game.time () + rg.get (0.5f, 1.0f);
            m_trackingEdict = m_lastEnemy;
         }
         else {
            doFailPredict ();
         }
      }
      else {
         if (!isPredictedIndexApplicable ()) {
            doFailPredict ();
         }
      }

      if (!m_lookAtPredict.empty ()) {
         m_lookAt = m_lookAtPredict;
      }
   }
   else if (flags & AimFlags::Camp) {
      m_lookAt = m_lookAtSafe;
   }
   else if (flags & AimFlags::Nav) {
      m_lookAt = m_destOrigin;
      const bool onLadder = (m_pathFlags & NodeFlag::Ladder) || isOnLadder ();

      if (m_moveToGoal && m_seeEnemyTime + 2.0f < game.time () && !m_isStuck && m_moveSpeed > 0.0f && !(pev->button & IN_DUCK) && m_currentNodeIndex != kInvalidNodeIndex && !onLadder && !(m_pathFlags & NodeFlag::Crouch) && m_pathWalk.hasNext () && pev->origin.distanceSq (m_destOrigin) < cr::sqrf (512.0f)) {
         const auto nextPathIndex = m_pathWalk.next ();
         const auto doubleNextPath = m_pathWalk.doubleNext ();

         if (graph.exists (doubleNextPath) && vistab.visible (m_currentNodeIndex, doubleNextPath)) {
            m_lookAt = graph[doubleNextPath].origin + pev->view_ofs;
         }
         else if (graph.exists (nextPathIndex) && vistab.visible (m_currentNodeIndex, nextPathIndex)) {
            m_lookAt = graph[nextPathIndex].origin + pev->view_ofs;
         }
         else {
            m_lookAt = m_destOrigin;
         }
      }
      else {
         m_lookAt = m_destOrigin;
      }

      if (m_canChooseAimDirection && m_seeEnemyTime + 2.5f < game.time () && m_currentNodeIndex != kInvalidNodeIndex && !onLadder) {
         const auto dangerIndex = practice.getIndex (m_team, m_currentNodeIndex, m_currentNodeIndex);

         if (graph.exists (dangerIndex) && vistab.visible (m_currentNodeIndex, dangerIndex) && !(graph[dangerIndex].flags & NodeFlag::Crouch)) {
            const Vector dangerSpot = graph[dangerIndex].origin + pev->view_ofs;
            const float dangerDistSq = pev->origin.distanceSq (graph[dangerIndex].origin);

            // pre-aim forward/side danger angles (avoid robotic 180-degree backward head snaps while running)
            if (dangerDistSq >= cr::sqrf (220.0f) && isInFOV (dangerSpot - getEyesPos ()) < 105.0f) {
               m_lookAt = dangerSpot;

               // add danger flags
               m_aimFlags |= AimFlags::Danger;
            }
         }
      }

      // try look at next node if on ladder
      if (onLadder && m_pathWalk.hasNext ()) {
         const auto &nextPath = graph[m_pathWalk.next ()];

         if ((nextPath.flags & NodeFlag::Ladder) && m_destOrigin.distanceSq (pev->origin) < cr::sqrf (120.0f) && nextPath.origin.z > m_pathOrigin.z + 45.0f) {
            m_lookAt = nextPath.origin;
         }
      }

      // try to look at last victim for a little, maybe there's some one else
      if (game.isNullEntity (m_enemy) && m_difficulty >= Difficulty::Normal && !m_forgetLastVictimTimer.elapsed () && !m_lastVictimOrigin.empty ()) {
         m_lookAt = m_lastVictimOrigin;
      }

      // competitive crosshair discipline: keep view leveled near head height on flat paths instead of staring at floor/nodes
      if (!onLadder && !isInWater () && !(m_pathFlags & NodeFlag::Crouch)) {
         const float eyeZ = getEyesPos ().z;

         if (m_lookAt == m_destOrigin || pev->origin.distanceSq2d (m_lookAt) < cr::sqrf (96.0f) || cr::abs (m_lookAt.z - eyeZ) < 42.0f) {
            m_lookAt.z = eyeZ;
         }
      }
   }

   if (m_lookAt.empty ()) {
      m_lookAt = m_destOrigin;
   }
}

void Bot::checkDarkness () {

   // do not check for darkness at the start of the round
   if (m_spawnTime + 5.0f > game.time () || !graph.exists (m_currentNodeIndex)) {
      return;
   }

   // do not check every frame
   if (m_checkDarkTime > game.time () || cr::fequal (m_path->light, kInvalidLightLevel)) {
      return;
   }

   const auto lightLevel = m_path->light;
   const auto skyColor = illum.getSkyColor ();
   const auto flashOn = (pev->effects & EF_DIMLIGHT);

   if (mp_flashlight.bool_ () && !m_hasNVG) {
      const auto tid = getCurrentTaskId ();

      if (!flashOn && tid != Task::Camp && tid != Task::Attack && m_heardSoundTime + 3.0f < game.time () && m_flashLevel > 30 && ((skyColor > 50.0f && lightLevel < 10.0f) || (skyColor <= 50.0f && lightLevel < 40.0f))) {
         pev->impulse = 100;
      }
      else if (flashOn && (((lightLevel > 15.0f && skyColor > 50.0f) || (lightLevel > 45.0f && skyColor <= 50.0f)) || tid == Task::Camp || tid == Task::Attack || m_flashLevel <= 0 || m_heardSoundTime + 3.0f >= game.time ())) {
         pev->impulse = 100;
      }
   }
   else if (m_hasNVG) {
      if (flashOn) {
         pev->impulse = 100;
      }
      else if (!m_usesNVG && ((skyColor > 50.0f && lightLevel < 15.0f) || (skyColor <= 50.0f && lightLevel < 40.0f))) {
         issueCommand ("nightvision");
      }
      else if (m_usesNVG && ((lightLevel > 20.0f && skyColor > 50.0f) || (lightLevel > 45.0f && skyColor <= 50.0f))) {
         issueCommand ("nightvision");
      }
   }
   m_checkDarkTime = game.time () + rg.get (2.0f, 4.0f);
}

void Bot::changePitch (float speed) {
   // this function turns a bot towards its ideal_pitch

   const float idealPitch = cr::wrapAngle (pev->idealpitch);
   const float curent = cr::wrapAngle (pev->v_angle.x);

   // turn from the current v_angle pitch to the idealpitch by selecting
   // the quickest way to turn to face that direction

   // find the difference in the curent and ideal angle
   float normalizePitch = cr::wrapAngle (idealPitch - curent);

   if (normalizePitch > 0.0f) {
      if (normalizePitch > speed) {
         normalizePitch = speed;
      }
   }
   else {
      if (normalizePitch < -speed) {
         normalizePitch = -speed;
      }
   }
   pev->v_angle.x = cr::wrapAngle (curent + normalizePitch);

   if (pev->v_angle.x > 89.9f) {
      pev->v_angle.x = 89.9f;
   }

   if (pev->v_angle.x < -89.9f) {
      pev->v_angle.x = -89.9f;
   }
   pev->angles.x = -pev->v_angle.x / 3;
}

void Bot::changeYaw (float speed) {
   // this function turns a bot towards its ideal_yaw

   const float idealPitch = cr::wrapAngle (pev->ideal_yaw);
   const float curent = cr::wrapAngle (pev->v_angle.y);

   // turn from the current v_angle yaw to the ideal_yaw by selecting
   // the quickest way to turn to face that direction

   // find the difference in the curent and ideal angle
   float normalizePitch = cr::wrapAngle (idealPitch - curent);

   if (normalizePitch > 0.0f) {
      if (normalizePitch > speed) {
         normalizePitch = speed;
      }
   }
   else {
      if (normalizePitch < -speed) {
         normalizePitch = -speed;
      }
   }
   pev->v_angle.y = cr::wrapAngle (curent + normalizePitch);
   pev->angles.y = pev->v_angle.y;
}

void Bot::updateBodyAngles () {
   // set the body angles to point the gun correctly
   pev->angles.x = -pev->v_angle.x * (1.0f / 3.0f);
   pev->angles.y = pev->v_angle.y;

   pev->angles.clampAngles ();

   // calculate frustum plane data here, since look angles update functions call this last one
   frustum.calculate (m_viewFrustum, pev->v_angle, getEyesPos ());
}

void Bot::updateLookAngles () {
   const float delta = cr::clamp (game.time () - m_lookUpdateTime, cr::kFloatEqualEpsilon, kViewFrameUpdate);
   m_lookUpdateTime = game.time ();

   // adjust all body and view angles to face an absolute vector
   Vector direction = (m_lookAt - getEyesPos ()).angles ();
   direction.x = -direction.x; // invert for engine

   // competitive spray / recoil pull-down compensation during active gunfire
   if ((m_aimFlags & AimFlags::Enemy) && !usesKnife () && !usesSniper () && !m_isUsingGrenade && ((m_oldButtons & IN_ATTACK) || m_shootTime + 0.15f > game.time ())) {
      float recoilComp = 0.0f;

      if (m_difficulty == Difficulty::Normal) {
         recoilComp = 0.30f;
      }
      else if (m_difficulty == Difficulty::Hard) {
         recoilComp = 0.55f;
      }
      else if (m_difficulty >= Difficulty::Expert) {
         recoilComp = hasWhoseYourDaddy () ? 0.90f : 0.78f;
      }

      if (recoilComp > 0.0f) {
         direction.x = cr::clamp (direction.x - pev->punchangle.x * recoilComp, -89.0f, 89.0f);
         direction.y = cr::wrapAngle (direction.y - pev->punchangle.y * recoilComp);
      }
   }
   direction.clampAngles ();

   // lower skilled bot's have lower aiming
   if (m_difficulty == Difficulty::Noob) {
      updateLookAnglesNewbie (direction, delta);
      updateBodyAngles ();

      return;
   }

   const bool isCombatAim = ((m_aimFlags & (AimFlags::Enemy | AimFlags::LastEnemy | AimFlags::Grenade)) != 0) || m_wantsToFire;
   const bool isHoldingPixel = !isCombatAim && ((m_aimFlags & AimFlags::Camp) != 0);
   const bool isWydCombat = (m_difficulty == Difficulty::Expert) && ((m_aimFlags & AimFlags::Enemy) != 0) && (m_wantsToFire || usesSniper ()) && hasWhoseYourDaddy ();

   // fast/competitive spring-damper tuning (crisp flicks, clean stops, zero vertical bobble)
   float yawStiffness = 160.0f;
   float yawZeta = 1.00f;
   float yawMaxAccel = 3000.0f;
   float yawMaxVel = 500.0f;

   if (isWydCombat) {
      yawStiffness = 520.0f;
      yawZeta = 0.85f;
      yawMaxAccel = 9200.0f;
      yawMaxVel = 1200.0f;
   }
   else if (isCombatAim) {
      if (m_difficulty >= Difficulty::Expert) {
         yawStiffness = 400.0f;
         yawZeta = 0.82f;
         yawMaxAccel = 7000.0f;
         yawMaxVel = 960.0f;
      }
      else if (m_difficulty == Difficulty::Hard) {
         yawStiffness = 290.0f;
         yawZeta = 0.84f;
         yawMaxAccel = 5200.0f;
         yawMaxVel = 780.0f;
      }
      else {
         yawStiffness = 195.0f;
         yawZeta = 0.88f;
         yawMaxAccel = 3600.0f;
         yawMaxVel = 580.0f;
      }
   }
   else if (isHoldingPixel) {
      yawStiffness = 95.0f;
      yawZeta = 1.06f;
      yawMaxAccel = 1800.0f;
      yawMaxVel = 320.0f;
   }
   else {
      // navigation / corner pre-aiming: responsive and smooth
      const float navScale = 0.85f + 0.08f * cr::clamp (static_cast <float> (m_difficulty), 1.0f, 4.0f);
      yawStiffness = 145.0f * navScale;
      yawZeta = 1.00f;
      yawMaxAccel = 2800.0f * navScale;
      yawMaxVel = 470.0f * navScale;
   }

   // pitch tracks slightly softer and critically damped so the crosshair stays steady vertically
   const float pitchStiffness = yawStiffness * 0.72f;
   const float pitchZeta = isCombatAim ? 0.98f : 1.06f;
   const float pitchMaxAccel = yawMaxAccel * 0.72f;
   const float pitchMaxVel = yawMaxVel * 0.72f;

   const float yawDamping = 2.0f * cr::sqrtf (yawStiffness) * yawZeta;
   const float pitchDamping = 2.0f * cr::sqrtf (pitchStiffness) * pitchZeta;

   m_idealAngles = pev->v_angle;

   // sub-step when frame delta is large so camera motion stays identical across server tickrates
   const int subSteps = delta > 0.02f ? 2 : 1;
   const float stepDelta = delta / static_cast <float> (subSteps);

   for (int step = 0; step < subSteps; ++step) {
      const float angleDiffYaw = cr::anglesDifference (direction.y, m_idealAngles.y);
      const float angleDiffPitch = cr::anglesDifference (direction.x, m_idealAngles.x);

      if (cr::abs (angleDiffYaw) < 0.25f && cr::abs (m_lookYawVel) < 20.0f) {
         m_lookYawVel = 0.0f;
         m_idealAngles.y = direction.y;
      }
      else {
         const float yawAccel = cr::clamp (yawStiffness * angleDiffYaw - yawDamping * m_lookYawVel, -yawMaxAccel, yawMaxAccel);
         m_lookYawVel = cr::clamp (m_lookYawVel + stepDelta * yawAccel, -yawMaxVel, yawMaxVel);

         float yawMove = stepDelta * m_lookYawVel;

         if (cr::abs (angleDiffYaw) < 2.0f && cr::abs (yawMove) > cr::abs (angleDiffYaw) * 1.15f) {
            yawMove = angleDiffYaw;
            m_lookYawVel = 0.0f;
         }
         m_idealAngles.y = cr::wrapAngle (m_idealAngles.y + yawMove);
      }

      if (cr::abs (angleDiffPitch) < 0.25f && cr::abs (m_lookPitchVel) < 20.0f) {
         m_lookPitchVel = 0.0f;
         m_idealAngles.x = direction.x;
      }
      else {
         const float pitchAccel = cr::clamp (pitchStiffness * angleDiffPitch - pitchDamping * m_lookPitchVel, -pitchMaxAccel, pitchMaxAccel);
         m_lookPitchVel = cr::clamp (m_lookPitchVel + stepDelta * pitchAccel, -pitchMaxVel, pitchMaxVel);

         float pitchMove = stepDelta * m_lookPitchVel;

         if (cr::abs (angleDiffPitch) < 2.0f && cr::abs (pitchMove) > cr::abs (angleDiffPitch) * 1.15f) {
            pitchMove = angleDiffPitch;
            m_lookPitchVel = 0.0f;
         }
         m_idealAngles.x = cr::clamp (m_idealAngles.x + pitchMove, -89.0f, 89.0f);
      }
   }

   pev->v_angle = m_idealAngles;
   pev->v_angle.clampAngles ();

   updateBodyAngles ();
}

void Bot::updateLookAnglesNewbie (const Vector &direction, float delta) {
   Vector spring { 13.0f, 13.0f, 0.0f };
   Vector damperCoefficient { 0.22f, 0.22f, 0.0f };

   const float offset = cr::clamp (static_cast <float> (m_difficulty), 1.0f, 4.0f) * 25.0f;

   Vector influence = Vector (0.25f, 0.17f, 0.0f) * (100.0f - offset) / 100.f;
   Vector randomization = Vector (2.0f, 0.18f, 0.0f) * (100.0f - offset) / 100.f;

   const float noTargetRatio = 0.3f;
   const float offsetDelay = 1.2f;

   Vector stiffness;
   Vector randomize;

   m_idealAngles = direction.get2d ();
   m_idealAngles.clampAngles ();

   if (m_aimFlags & (AimFlags::Enemy | AimFlags::Entity)) {
      m_playerTargetTime = game.time ();
      m_randomizedIdealAngles = m_idealAngles;

      stiffness = spring * (0.2f + offset / 125.0f);
   }
   else {
      // is it time for bot to randomize the aim direction again (more often where moving) ?
      if (m_randomizeAnglesTime < game.time () && ((pev->velocity.length () > 1.0f && m_angularDeviation.length () < 5.0f) || m_angularDeviation.length () < 1.0f)) {
         // is the bot standing still ?
         if (pev->velocity.length () < 1.0f) {
            randomize = randomization * 0.2f; // randomize less
         }
         else {
            randomize = randomization;
         }
         // randomize targeted location bit (slightly towards the ground)
         m_randomizedIdealAngles = m_idealAngles + Vector (rg.get (-randomize.x * 0.5f, randomize.x * 1.5f), rg.get (-randomize.y, randomize.y), 0.0f);

         // set next time to do this
         m_randomizeAnglesTime = game.time () + rg.get (0.4f, offsetDelay);
      }
      float stiffnessMultiplier = noTargetRatio;

      // take in account whether the bot was targeting someone in the last N seconds
      if (game.time () - (m_playerTargetTime + offsetDelay) < noTargetRatio * 10.0f) {
         stiffnessMultiplier = 1.0f - (game.time () - m_timeLastFired) * 0.1f;

         // don't allow that stiffness multiplier less than zero
         if (stiffnessMultiplier < 0.0f) {
            stiffnessMultiplier = 0.5f;
         }
      }

      // also take in account the remaining deviation (slow down the aiming in the last 10°)
      stiffnessMultiplier *= m_angularDeviation.length () * 0.1f * 0.5f;

      // but don't allow getting below a certain value
      if (stiffnessMultiplier < 0.35f) {
         stiffnessMultiplier = 0.35f;
      }
      stiffness = spring * stiffnessMultiplier; // increasingly slow aim
   }
   // compute randomized angle deviation this time
   m_angularDeviation = m_randomizedIdealAngles - pev->v_angle;
   m_angularDeviation.clampAngles ();

   // spring/damper model aiming
   m_aimSpeed.x = stiffness.x * m_angularDeviation.x - damperCoefficient.x * m_aimSpeed.x;
   m_aimSpeed.y = stiffness.y * m_angularDeviation.y - damperCoefficient.y * m_aimSpeed.y;

   // influence of y movement on x axis and vice versa (less influence than x on y since it's
   // easier and more natural for the bot to "move its mouse" horizontally than vertically)
   m_aimSpeed.x += cr::clamp (m_aimSpeed.y * influence.y, -50.0f, 50.0f);
   m_aimSpeed.y += cr::clamp (m_aimSpeed.x * influence.x, -200.0f, 200.0f);

   // move the aim cursor
   pev->v_angle = pev->v_angle + delta * Vector (m_aimSpeed.x, m_aimSpeed.y, 0.0f);
   pev->v_angle.clampAngles ();
}

bool Frustum::isObjectInsidePlane (const Plane &plane, const Vector &center, float height, float radius) const {
   auto isPointInsidePlane = [&] (const Vector &point) -> bool {
      return plane.result + (plane.normal | point) >= 0.0f;
   };

   const Vector &test = plane.normal.get2d ();
   const Vector &top = center + Vector (0.0f, 0.0f, height * 0.5f) + test * radius;
   const Vector &bottom = center - Vector (0.0f, 0.0f, height * 0.5f) + test * radius;

   return isPointInsidePlane (top) || isPointInsidePlane (bottom);
}

void Frustum::calculate (Planes &planes, const Vector &viewAngle, const Vector &viewOffset) {
   Vector forward, right, up;
   viewAngle.angleVectors (&forward, &right, &up);

   auto fc = viewOffset + forward * kMaxViewDistance;
   auto nc = viewOffset + forward * kMinViewDistance;

   auto fbl = fc + (up * m_farHeight * 0.5f) - (right * m_farWidth * 0.5f);
   auto fbr = fc + (up * m_farHeight * 0.5f) + (right * m_farWidth * 0.5f);
   auto ftl = fc - (up * m_farHeight * 0.5f) - (right * m_farWidth * 0.5f);
   auto ftr = fc - (up * m_farHeight * 0.5f) + (right * m_farWidth * 0.5f);
   auto nbl = nc + (up * m_nearHeight * 0.5f) - (right * m_nearWidth * 0.5f);
   auto nbr = nc + (up * m_nearHeight * 0.5f) + (right * m_nearWidth * 0.5f);
   auto ntl = nc - (up * m_nearHeight * 0.5f) - (right * m_nearWidth * 0.5f);
   auto ntr = nc - (up * m_nearHeight * 0.5f) + (right * m_nearWidth * 0.5f);

   auto setPlane = [&] (PlaneSide side, const Vector &v1, const Vector &v2, const Vector &v3) {
      auto &plane = planes[static_cast <int> (side)];

      plane.normal = ((v2 - v1) ^ (v3 - v1)).normalize ();
      plane.point = v2;

      plane.result = -(plane.normal | plane.point);
   };

   setPlane (PlaneSide::Top, ftl, ntl, ntr);
   setPlane (PlaneSide::Bottom, fbr, nbr, nbl);
   setPlane (PlaneSide::Left, fbl, nbl, ntl);
   setPlane (PlaneSide::Right, ftr, ntr, nbr);
   setPlane (PlaneSide::Near, nbr, ntr, ntl);
   setPlane (PlaneSide::Far, fbl, ftl, ftr);
}

bool Frustum::check (const Planes &planes, edict_t *ent) const {
   constexpr auto kOffset = Vector (0.0f, 0.0f, 5.0f);
   const Vector &origin = ent->v.origin - kOffset;

   for (const auto &plane : planes) {
      if (!isObjectInsidePlane (plane, origin, 60.0f, 16.0f)) {
         return false;
      }
   }
   return true;
}
