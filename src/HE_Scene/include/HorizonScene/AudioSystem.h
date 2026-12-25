#pragma once
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/AudioEngine.h>
#include <HorizonScene/Components/AudioSourceComponent.h>
#include <HorizonScene/Components/AudioListenerComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/AudioOcclusion.h>
#include <HorizonScene/AudioRoom.h>
#include <HorizonScene/AudioPath.h>
#include <HorizonScene/PhysicsWorld.h>
#include <HorizonScene/Components/CameraComponent.h>
#include <HorizonScene/Components/ColliderComponent.h>
#include <HorizonScene/Components/HierarchyComponent.h>
#include <HorizonScene/Components/RigidBodyComponent.h>
#include <HorizonScene/EntityActive.h>   // the "Active" switch: no sound from what is off
#include <HorizonScene/TransformHierarchy.h>    // worldMatrixOf: true before anything has propagated
#include <ContentManager/ContentManager.h>
#include <Diagnostics/Log.h>
#include <algorithm>
#include <vector>

// Iterates entities with AudioSourceComponent and triggers playback for those
// marked playOnStart=true. Call this once when entering Play mode.
// Call updateSpatial() each frame to keep spatial source/listener positions current.
struct AudioSystem
{
    static void playOnStart(HorizonWorld& world, AudioEngine& engine,
                            ContentManager* content)
    {
        if (!engine.isInitialized()) return;
        auto& reg = world.registry();
        auto view = reg.view<AudioSourceComponent>();
        const HE::ActiveFilter active(reg);
        for (auto [entity, src] : view.each())
        {
            if (!src.playOnStart) continue;
            if (active.off(entity)) continue;   // switched off: silent, like it is unseen
            if (!content)         continue;
            content->ensureResident(src.assetId);   // one shot: a sound still streaming would never start
            const auto* asset = content->getAudio(content->localized(src.assetId));
            if (!asset || asset->audioData.empty()) continue;

            if (src.spatial)
            {
                const glm::vec3 p = HE::worldPositionOf(world, entity);
                src.handle = engine.playSpatial(
                    *asset, src.volume, src.pitch, src.loop,
                    p.x, p.y, p.z, src.innerRange, src.range, src.busName,
                    src.attenuation, src.rolloffFactor);
            }
            else
            {
                src.handle = engine.play(*asset, src.volume, src.pitch, src.loop,
                                          src.busName);
            }
        }
    }

    // Call each frame during play mode to keep listener + spatial source positions current.
    // `physics` (optional) is what the Occlusion option casts its rays in.
    static void updateSpatial(HorizonWorld& world, AudioEngine& engine, const PhysicsWorld* physics = nullptr)
    {
        if (!engine.isInitialized()) return;
        engine.reapFinished();
        auto& reg = world.registry();
        glm::vec3 listenerPos(0.0f);

        // The first AudioListener hears, and in a level without one the camera in the picture:
        // isMain, else the first, passing over one that is switched off (as the extractor does).
        entt::entity ear = reg.view<AudioListenerComponent, TransformComponent>().front();
        if (ear == entt::null)
        {
            const HE::ActiveFilter active(reg);
            for (auto [e, t, cam] : reg.view<TransformComponent, CameraComponent>().each())
            {
                if (active.off(e)) continue;
                if (ear == entt::null || cam.isMain) ear = e;
                if (cam.isMain) break;
            }
            if (ear != entt::null)
                HE_LOG_ONCE(Audio, Info, "%s", "The level has no Audio Listener: 3D sounds are heard from the "
                                               "main camera. Add one where they should be heard from instead.");
        }
        if (ear != entt::null)
        {
            const glm::mat4 m = HE::worldMatrixOf(world, ear);
            // A column of the matrix without its scale; an entity scaled to nothing has no axes left.
            const auto axis = [&m](int column, const glm::vec3& otherwise) {
                const glm::vec3 a(m[column]);
                const float     length = glm::length(a);
                return length > 1.0e-6f ? a / length : otherwise;
            };
            const glm::vec3 forward = -axis(2, glm::vec3(0.0f, 0.0f, 1.0f));
            const glm::vec3 up      = axis(1, glm::vec3(0.0f, 1.0f, 0.0f));
            listenerPos = glm::vec3(m[3]);
            engine.setListenerTransform(
                listenerPos.x, listenerPos.y, listenerPos.z,
                forward.x, forward.y, forward.z,
                up.x, up.y, up.z);
        }

        // The rays below start in the listener and end in a source. Either may sit inside the body of
        // something above it that carries it around (the camera in the player's head), and that is no
        // wall between them. A static body above it is: the house a radio belongs to.
        const bool rays = physics && engine.spatialBackend() == HE::AudioSpatialBackend::SteamAudio;
        const auto selfAndParents = [&reg, rays](entt::entity e) {
            std::vector<uint32_t> ids;
            while (rays && e != entt::null && reg.valid(e))
            {
                const auto* body = reg.try_get<RigidBodyComponent>(e);
                if (ids.empty() || (body && body->type != RigidBodyType::Static))
                    ids.push_back(static_cast<uint32_t>(e));
                const auto* h = reg.try_get<HierarchyComponent>(e);
                e = h ? h->parent : entt::null;
            }
            return ids;
        };
        const std::vector<uint32_t> listenerSelf = selfAndParents(ear);
        const auto castRay = [&](const glm::vec3& from, const glm::vec3& dir, float maxDist) {
            return physics->raycast(from, dir, maxDist, PhysicsWorld::kNoEntity, PhysicsWorld::kAllLayers, listenerSelf);
        };

        // The room's reverb, a few times a second (26 rays; a room does not change faster).
        if (rays && engine.steamOptions().reflections)
        {
            static uint32_t s_roomTick = 0;
            if (s_roomTick++ % 6 == 0)
            {
                const HE::RoomEstimate room = HE::estimateRoom(listenerPos,
                    [&](const glm::vec3& from, const glm::vec3& dir, float maxDist) {
                        const PhysicsWorld::RaycastHit h = castRay(from, dir, maxDist);
                        if (!h.hit) return -1.0f;
                        const auto* c = reg.try_get<ColliderComponent>(static_cast<entt::entity>(h.entityId));
                        return (c && c->isTrigger) ? -1.0f : h.distance;
                    });
                engine.setRoomReverb(room.reverbTimes, room.wet);
            }
        }

        // Update spatial source positions
        auto srcView = reg.view<AudioSourceComponent, TransformComponent>();
        for (auto [entity, src, t] : srcView.each())
        {
            float x, y, z;   // unknown for a voice that has ended and is freed: nothing to place, no rays to cast
            if (!src.spatial || !engine.getSoundPosition(src.handle, x, y, z)) continue;
            const glm::vec3 pos = HE::worldPositionOf(world, entity);
            engine.setSoundPosition(src.handle, pos.x, pos.y, pos.z);
            if (!rays) continue;

            const std::vector<uint32_t> self = selfAndParents(entity);
            const auto blocked = [&](const glm::vec3& from, const glm::vec3& dir, float maxDist) {
                const PhysicsWorld::RaycastHit h = castRay(from, dir, maxDist);
                if (!h.hit || std::find(self.begin(), self.end(), h.entityId) != self.end()) return false;
                // A trigger volume is a sensor: sound goes through it.
                const auto* c = reg.try_get<ColliderComponent>(static_cast<entt::entity>(h.entityId));
                return !(c && c->isTrigger);
            };
            if (engine.steamOptions().occlusion)
            {
                const HE::OcclusionResult occ = HE::estimateOcclusion(listenerPos, pos, blocked);
                engine.setSoundOcclusion(src.handle, occ.visibility, occ.transmission);
            }
            if (engine.steamOptions().pathing)
            {
                const HE::PathResult path = HE::estimatePath(listenerPos, pos, blocked);
                engine.setSoundPath(src.handle, path.routed, path.position.x, path.position.y, path.position.z);
                // Arriving by the doorway instead of through the wall: not blocked any more, just a bit duller.
                if (path.routed && engine.steamOptions().occlusion)
                {
                    const float through[3] = { 1.0f, 1.0f, 1.0f };
                    engine.setSoundOcclusion(src.handle, HE::kPathVisibility, through);
                }
            }
        }
    }
};
