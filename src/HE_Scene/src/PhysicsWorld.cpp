// Must come first — Jolt requires this before any other Jolt include.
#include <Jolt/Jolt.h>
#include <algorithm>
#include <thread>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <unordered_set>
#if defined(__APPLE__)
#include <pthread.h>   // pthread_setname_np: Jolt names its workers only on Windows and Linux
#endif

JPH_SUPPRESS_WARNINGS

#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/EstimateCollisionResponse.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/BodyLockMulti.h>
#include <Jolt/Physics/Constraints/TwoBodyConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>

#include <Diagnostics/Log.h>
#include <ContentManager/ContentManager.h>
#include <JobSystem/JobSystem.h>
#include <Physics/CollisionLayers.h>

#include "HorizonScene/PhysicsWorld.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/EntityActive.h"   // the "Active" switch: no body for what is off
#include "HorizonScene/TransformHierarchy.h"
#include "HorizonScene/WaterQuery.h"
#include "HorizonScene/WaterRipples.h"
#include "HorizonScene/Components/TransformComponent.h"
#include "HorizonScene/Components/RigidBodyComponent.h"
#include "HorizonScene/Components/ColliderComponent.h"
#include "HorizonScene/Components/CharacterControllerComponent.h"
#include "HorizonScene/Components/JointComponent.h"
#include "HorizonScene/Components/EntityIdComponent.h"
#include "HorizonScene/Components/MeshComponent.h"
#include "HorizonScene/Components/LODComponent.h"

#include <glm/gtc/quaternion.hpp>
#include <atomic>
#include <chrono>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// ─── Layer definitions ────────────────────────────────────────────────────────

// An ObjectLayer carries TWO things: the project's collision channel and whether
// the body moves.
//
//     ObjectLayer = (userLayer << 1) | isMoving          // 5 of 16 bits used
//     BroadPhaseLayer = isMoving ? MOVING : NON_MOVING
//
// The broadphase stays at TWO layers on purpose. Jolt builds one quadtree per
// broadphase layer, and "moves / does not move" is the split that pays for
// itself; sixteen channels there would be sixteen trees and a step backwards.
// The channel is decided one level down, in the object-pair filter, which is a
// matrix lookup and costs nothing to widen.
namespace HELayers {
    static constexpr JPH::ObjectLayer NUM_LAYERS =
        static_cast<JPH::ObjectLayer>(HE::CollisionLayerConfig::kCount) * 2;

    static constexpr JPH::ObjectLayer encode(uint8_t userLayer, bool moving) {
        return static_cast<JPH::ObjectLayer>(
            (static_cast<JPH::ObjectLayer>(userLayer) << 1) | (moving ? 1u : 0u));
    }
    static constexpr int  channelOf(JPH::ObjectLayer layer) { return layer >> 1; }
    static constexpr bool isMoving(JPH::ObjectLayer layer)  { return (layer & 1u) != 0u; }

    // The two the class used before channels existed — the Default channel's
    // pair. Still the right answer wherever no component can name a channel.
    static constexpr JPH::ObjectLayer NON_MOVING = encode(HE::CollisionLayerConfig::kDefault, false);
    static constexpr JPH::ObjectLayer MOVING     = encode(HE::CollisionLayerConfig::kDefault, true);
}

namespace HEBPLayers {
    static constexpr JPH::BroadPhaseLayer NON_MOVING(0);
    static constexpr JPH::BroadPhaseLayer MOVING(1);
    static constexpr uint32_t NUM_LAYERS = 2;
}

class BPLayerInterfaceImpl final : public JPH::BroadPhaseLayerInterface
{
public:
    JPH::uint GetNumBroadPhaseLayers() const override { return HEBPLayers::NUM_LAYERS; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        JPH_ASSERT(layer < HELayers::NUM_LAYERS);
        return HELayers::isMoving(layer) ? HEBPLayers::MOVING : HEBPLayers::NON_MOVING;
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override {
        return (layer == HEBPLayers::NON_MOVING) ? "NON_MOVING" : "MOVING";
    }
#endif
};

class ObjectVsBPLayerFilterImpl : public JPH::ObjectVsBroadPhaseLayerFilter
{
public:
    bool ShouldCollide(JPH::ObjectLayer obj, JPH::BroadPhaseLayer bp) const override {
        // A moving body has to visit both trees; a non-moving one only needs the
        // moving tree, because nothing in its own can come to meet it. The
        // channel plays no part here — it is decided in the pair filter below,
        // after the broadphase has already thrown away the far-apart pairs.
        return HELayers::isMoving(obj) ? true : bp == HEBPLayers::MOVING;
    }
};

class ObjectLayerPairFilterImpl : public JPH::ObjectLayerPairFilter
{
public:
    // Its OWN copy of the matrix, not a reference into the config the project
    // owns. Two reasons: this is asked once per candidate pair per step, so it
    // must not be a call across the HorizonCore DLL boundary; and the config the
    // editor edits may be reassigned or destroyed while the simulation runs.
    ObjectLayerPairFilterImpl() { setLayers(HE::CollisionLayerConfig{}); }

    void setLayers(const HE::CollisionLayerConfig& config) {
        for (int a = 0; a < HE::CollisionLayerConfig::kCount; ++a)
            for (int b = 0; b < HE::CollisionLayerConfig::kCount; ++b)
                m_matrix[a][b] = config.collides(a, b);
    }

    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        // Two bodies that cannot move cannot resolve a contact between them —
        // this line is the whole of the old behaviour and has nothing to do with
        // the channels.
        if (!HELayers::isMoving(a) && !HELayers::isMoving(b))
            return false;
        return m_matrix[HELayers::channelOf(a)][HELayers::channelOf(b)];
    }

private:
    bool m_matrix[HE::CollisionLayerConfig::kCount][HE::CollisionLayerConfig::kCount];
};

// The channel a component asked for, made safe to use as an index. uint8_t goes
// to 255 and nothing upstream validates it: an out-of-range value would index
// past the matrix and trip Jolt's own assert in GetBroadPhaseLayer. Loud,
// because a body silently in the wrong channel is a bug nobody can see.
static uint8_t sanitizeChannel(uint8_t requested, uint32_t entityId, const char* what)
{
    if (requested < HE::CollisionLayerConfig::kCount)
        return requested;
    HE_LOG_WARN(Physics, "Entity %u: %s names collision layer %u, but only 0..%d exist "
                         "— using Default (0)",
                entityId, what, static_cast<unsigned>(requested),
                HE::CollisionLayerConfig::kCount - 1);
    return HE::CollisionLayerConfig::kDefault;
}

// ─── Process-global Jolt init (run once, never torn down) ─────────────────────
// RegisterTypes / Factory are global state inside Jolt; re-registering after
// UnregisterTypes corrupts internal maps. We initialise once per process and
// intentionally skip the shutdown (the small factory object is reclaimed on exit).
static void joltEnsureInit()
{
    static std::once_flag s_flag;
    std::call_once(s_flag, []() {
        JPH::RegisterDefaultAllocator();
#ifdef JPH_ENABLE_ASSERTS
        // Debug builds of Jolt: its default handler breaks into the debugger, which without one ends the process (a full
        // contact cache asserts at the end of Update(), right before it returns the error step() counts). Logged instead.
        JPH::AssertFailed = [](const char* expr, const char* msg, const char* file, JPH::uint line) -> bool {
            HE_LOG_WARN(Physics, "Jolt assert: %s%s%s (%s:%u)", expr, msg ? ": " : "", msg ? msg : "", file, static_cast<unsigned>(line));
            return false;
        };
#endif
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
        HE_LOG_INFO(Physics, "%s", "Jolt physics initialised (process-global types registered)");
    });
}

// ─── Contact listener — buffers collision enter/exit events thread-safely ────
class HEContactListener : public JPH::ContactListener
{
public:
    // ── JointComponent::collideConnected, and the only place it is enforced ───
    // Jolt has no per-constraint "these two may not touch" flag: a constraint
    // and a contact are separate things to the solver. The alternative it does
    // offer — collision GROUPS on the bodies — assigns one group per body, which
    // cannot express "A ignores B, B ignores C, A still hits C", and that is
    // exactly the shape of a chain.
    //
    // So the pair is rejected here, before the manifold is ever built. Cheaper
    // than it looks: the set is empty in a scene with no joints, and even a
    // ragdoll's worth of pairs is a handful of hashes on contacts that were
    // going to be rejected anyway.
    JPH::ValidateResult OnContactValidate(const JPH::Body& b1, const JPH::Body& b2,
                                          JPH::RVec3Arg, const JPH::CollideShapeResult&) override
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (!m_noCollidePairs.empty() &&
                m_noCollidePairs.count(bodyPairKey(b1.GetID(), b2.GetID())) != 0)
                return JPH::ValidateResult::RejectAllContactsForThisBodyPair;
        }
        return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
    }

    // Called from PhysicsWorld whenever a joint is born or dies — never from
    // inside Update(), which is what makes the lock above uncontended in
    // practice rather than only correct.
    void setPairCollides(const JPH::BodyID& a, const JPH::BodyID& b, bool collides)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (collides) m_noCollidePairs.erase(bodyPairKey(a, b));
        else          m_noCollidePairs.insert(bodyPairKey(a, b));
    }

    void OnContactAdded(const JPH::Body& b1, const JPH::Body& b2,
                        const JPH::ContactManifold& manifold, JPH::ContactSettings& settings) override
    {
        PhysicsWorld::CollisionEvent ev;
        ev.entityA = static_cast<uint32_t>(b1.GetUserData());
        ev.entityB = static_cast<uint32_t>(b2.GetUserData());
        // What a hit handler wants besides "who": where, which way, how hard.
        // The bodies may be read here (they are locked for this callback).
        if (manifold.mRelativeContactPointsOn1.size() > 0)
        {
            const JPH::RVec3 p = manifold.GetWorldSpaceContactPointOn1(0);
            ev.point = { static_cast<float>(p.GetX()), static_cast<float>(p.GetY()), static_cast<float>(p.GetZ()) };
        }
        const JPH::Vec3 n = manifold.mWorldSpaceNormal;
        ev.normal = { n.GetX(), n.GetY(), n.GetZ() };
        const JPH::Vec3 rv = b2.GetLinearVelocity() - b1.GetLinearVelocity();
        ev.relativeVelocity = { rv.GetX(), rv.GetY(), rv.GetZ() };

        // A contact involving a SENSOR is an overlap, everything else a blocking
        // hit. The split lives here because it is the only place that can see
        // the bodies — and doing it here means a graph never has to ask which
        // kind of contact it was handed.
        const bool overlap = b1.IsSensor() || b2.IsSensor();

        // How hard: the normal impulse over the manifold's points. Jolt keeps the
        // solver's own impulses private (ContactConstraintManager), so this is its
        // documented stand-in, solved for this pair alone in this callback. Reading
        // the velocity change after Update instead gives 0 for a speculative contact
        // (added a step before the bodies touch), which is most first contacts.
        if (!overlap && (b1.IsDynamic() || b2.IsDynamic()))
        {
            JPH::CollisionEstimationResult est;
            JPH::EstimateCollisionResponse(b1, b2, manifold, est, settings.mCombinedFriction,
                                           settings.mCombinedRestitution);
            for (const auto& i : est.mImpulses) ev.impulse += i.mContactImpulse;
        }

        std::lock_guard<std::mutex> lock(m_mutex);
        // Jolt reports contacts per *sub shape* pair, so one body pair can produce
        // several callbacks (compound/mesh shapes). Gameplay only cares about the
        // body pair, hence the ref count: enter fires on the first sub-shape
        // contact, exit on the last one.
        ActiveContact& contact = m_active[bodyPairKey(b1.GetID(), b2.GetID())];
        if (contact.refCount++ == 0)
        {
            // Cache the entity ids AND the kind *here*: OnContactRemoved is not
            // allowed to look at the bodies at all, so this is the only place we
            // can resolve either.
            contact.event   = ev;
            contact.overlap = overlap;
            (overlap ? m_enteredOverlap : m_entered).push_back(ev);
        }
    }

    void OnContactRemoved(const JPH::SubShapeIDPair& pair) override
    {
        // Called from the physics job with all bodies locked — and the bodies may
        // already have been destroyed. We therefore never touch them here and
        // resolve the entity ids from the cache filled in OnContactAdded.
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_active.find(bodyPairKey(pair.GetBody1ID(), pair.GetBody2ID()));
        if (it == m_active.end())
            return;   // contact belongs to a torn-down scene (see reset()) — drop it
        if (--it->second.refCount == 0)
        {
            (it->second.overlap ? m_exitedOverlap : m_exited).push_back(it->second.event);
            m_active.erase(it);
        }
    }

    // With Jolt's thread pool the callbacks above arrive from several workers,
    // in whatever order they finish. Handing the events out sorted by entity
    // pair keeps what scripts see the same from run to run (Thema 153).
    static void sortEvents(std::vector<PhysicsWorld::CollisionEvent>& events)
    {
        std::sort(events.begin(), events.end(),
                  [](const PhysicsWorld::CollisionEvent& a, const PhysicsWorld::CollisionEvent& b)
                  { return a.entityA != b.entityA ? a.entityA < b.entityA : a.entityB < b.entityB; });
    }

    // How many events one poll hands out per list (0 = all of them). What does not
    // fit stays at the FRONT of its queue and goes out first at the next poll, in the
    // order it would have gone out in: nothing is dropped and nothing overtakes.
    // Set between steps, read under the lock.
    void setLimit(uint32_t perPoll)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_limit = perPoll;
    }

    // Events still queued behind a limit: the carried-over ones, which the next
    // poll hands out first.
    uint32_t backlog()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return static_cast<uint32_t>(m_enteredCarry + m_exitedCarry + m_enteredOverlapCarry + m_exitedOverlapCarry);
    }

    // Events held back by a limit, summed over polls.
    uint64_t deferredTotal()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_deferredTotal;
    }

    // An exit is never handed out ahead of an enter that is still queued: the
    // enter of the same contact can only be in front of it, and a script that sees
    // "stopped touching" before "started touching" is the reorder this must not do.
    // The cost is that exits wait for the enters, which is what a backlog is.
    std::vector<PhysicsWorld::CollisionEvent> pollEntered()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return take(m_entered, m_enteredCarry, false);
    }

    std::vector<PhysicsWorld::CollisionEvent> pollOverlapEntered()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return take(m_enteredOverlap, m_enteredOverlapCarry, false);
    }

    std::vector<PhysicsWorld::CollisionEvent> pollOverlapExited()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return take(m_exitedOverlap, m_exitedOverlapCarry, m_enteredOverlapCarry > 0);
    }

    std::vector<PhysicsWorld::CollisionEvent> pollExited()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return take(m_exited, m_exitedCarry, m_enteredCarry > 0);
    }

    // Forget every buffered event and every tracked contact. PhysicsWorld::clear()
    // calls this after destroying the bodies: Jolt still emits OnContactRemoved for
    // their cached contacts during the next Update(), and without this the listener
    // would report exit events for entities of the previous scene.
    void reset()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_active.clear();
        m_noCollidePairs.clear();
        m_entered.clear();
        m_exited.clear();
        m_enteredOverlap.clear();
        m_exitedOverlap.clear();
        m_enteredCarry = m_exitedCarry = m_enteredOverlapCarry = m_exitedOverlapCarry = 0;
    }

    // reset() for ONE entity — what removeEntity() needs and what clear() did to
    // the whole world. Without it, destroying a single body leaves its cached
    // contacts in m_active, Jolt fires OnContactRemoved for them during the next
    // Update(), and the listener happily reports an exit event naming an entity
    // that has already been destroyed. The queued events go too: an enter that
    // nobody drained yet is about a body that no longer exists.
    //
    // A linear scan is enough. m_active holds ACTIVE CONTACTS, not bodies, and
    // a removal is a gameplay-rate event — a reverse index would be bookkeeping
    // maintained every frame to speed up something that happens on a kill.
    void purgeEntity(uint32_t entityId)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto it = m_active.begin(); it != m_active.end(); )
        {
            if (it->second.event.entityA == entityId || it->second.event.entityB == entityId)
                it = m_active.erase(it);
            else
                ++it;
        }
        // Keeps count of how many of the carried-over events survive, so the part of
        // the queue that is "already sorted, goes out first" stays that part.
        const auto drop = [entityId](std::vector<PhysicsWorld::CollisionEvent>& queue, size_t& carried) {
            size_t kept = 0, keptCarried = 0;
            for (size_t i = 0; i < queue.size(); ++i)
            {
                if (queue[i].entityA == entityId || queue[i].entityB == entityId)
                    continue;
                if (i < carried)
                    ++keptCarried;
                queue[kept++] = queue[i];
            }
            queue.resize(kept);
            carried = keptCarried;
        };
        drop(m_entered, m_enteredCarry);
        drop(m_exited, m_exitedCarry);
        drop(m_enteredOverlap, m_enteredOverlapCarry);
        drop(m_exitedOverlap, m_exitedOverlapCarry);
    }

private:
    struct ActiveContact
    {
        uint32_t                     refCount = 0;
        PhysicsWorld::CollisionEvent event;
        // Which queue this contact's EXIT belongs in. Decided on the add side,
        // because OnContactRemoved may not touch the bodies to ask again.
        bool                         overlap = false;
    };

    // Jolt already hands out body pairs sorted by BodyID, but sort defensively so
    // the add- and remove-side keys can never disagree. Index+sequence number is
    // used (not the raw index) so a recycled body slot yields a different key.
    static uint64_t bodyPairKey(const JPH::BodyID& a, const JPH::BodyID& b)
    {
        uint32_t lo = a.GetIndexAndSequenceNumber();
        uint32_t hi = b.GetIndexAndSequenceNumber();
        if (lo > hi)
            std::swap(lo, hi);
        return (static_cast<uint64_t>(lo) << 32) | static_cast<uint64_t>(hi);
    }

    // One poll of one queue. The first `carried` events were sorted and held back by
    // an earlier poll and go out first; only what arrived since is sorted (by entity
    // pair, as always), so with no limit this is exactly "swap the queue out and
    // sort it". `hold` leaves the queue alone (an exit waiting for the enters).
    std::vector<PhysicsWorld::CollisionEvent> take(std::vector<PhysicsWorld::CollisionEvent>& queue,
                                                   size_t& carried, bool hold)
    {
        std::vector<PhysicsWorld::CollisionEvent> result;
        if (hold)
        {
            // Everything in it stays; the part that arrived since is not sorted yet,
            // but it will be when the poll that takes it comes.
            return result;
        }
        std::sort(queue.begin() + static_cast<std::ptrdiff_t>(carried), queue.end(),
                  [](const PhysicsWorld::CollisionEvent& a, const PhysicsWorld::CollisionEvent& b)
                  { return a.entityA != b.entityA ? a.entityA < b.entityA : a.entityB < b.entityB; });
        if (m_limit == 0 || queue.size() <= m_limit)
        {
            result.swap(queue);
            carried = 0;
            return result;
        }
        result.assign(queue.begin(), queue.begin() + static_cast<std::ptrdiff_t>(m_limit));
        queue.erase(queue.begin(), queue.begin() + static_cast<std::ptrdiff_t>(m_limit));
        carried = queue.size();
        m_deferredTotal += queue.size();
        return result;
    }

    std::mutex m_mutex;
    uint32_t   m_limit = 0;
    uint64_t   m_deferredTotal = 0;
    size_t     m_enteredCarry = 0, m_exitedCarry = 0, m_enteredOverlapCarry = 0, m_exitedOverlapCarry = 0;
    std::unordered_map<uint64_t, ActiveContact> m_active;
    // Body pairs held together by a joint whose collideConnected is false.
    // Keyed the same way m_active is, so a recycled body slot cannot inherit an
    // old joint's exemption.
    std::unordered_set<uint64_t> m_noCollidePairs;
    std::vector<PhysicsWorld::CollisionEvent> m_entered;
    std::vector<PhysicsWorld::CollisionEvent> m_exited;
    std::vector<PhysicsWorld::CollisionEvent> m_enteredOverlap;
    std::vector<PhysicsWorld::CollisionEvent> m_exitedOverlap;
};

namespace {
// A built collider plus the one thing the caller cannot see from the shape: a
// triangle mesh is a surface, not a solid, and Jolt cannot simulate it as
// anything but static (MeshShape::MustBeStatic returns true). Jolt does not
// ENFORCE that — it simply integrates a body with meaningless inertia — so the
// engine has to.
struct ColliderBuild
{
    JPH::ShapeSettings::ShapeResult result;
    bool                            mustBeStatic = false;
};
} // namespace

// ─── Impl ─────────────────────────────────────────────────────────────────────
struct PhysicsWorld::Impl
{
    BPLayerInterfaceImpl     bpLayerInterface;
    ObjectVsBPLayerFilterImpl ovbpFilter;
    ObjectLayerPairFilterImpl ooFilter;

    // What Jolt's caches were sized by (see HE::PhysicsLimits). Declared before the
    // allocator, which is sized from it.
    const HE::PhysicsLimits      limits;

    // Both must outlive every Update() call — keep as members.
    //
    // The scratch block is sized from the caps (HE::PhysicsTuning::tempBytesFor)
    // and falls back to the heap when a step wants more. It used to be Jolt's plain
    // TempAllocatorImpl at a fixed 10 MB, which std::abort()s the process on
    // overflow while the measured peak was 8.6 to 9.9 MB of it.
    JPH::TempAllocatorImplWithMallocFallback tempAllocator;
    std::size_t                  tempBlockBytes = 0;
    JPH::JobSystemThreadPool     jobSystem;
    JPH::PhysicsSystem           physicsSystem;
    HEContactListener            contactListener;

    // Threads that take part in a step, the caller included (setThreadCount).
    int                          threads = 1;
    // What the steps said about themselves (stepStats()).
    PhysicsWorld::StepStats      stats;

    // Entity id (cast to uint32_t) → Jolt body id
    std::unordered_map<uint32_t, JPH::BodyID> entityToBody;
    // Shapes initialize() built ahead on several threads; buildBodyFor takes them out.
    std::unordered_map<uint32_t, ColliderBuild> shapesAhead;
    // Ground that belongs to no entity (addGroundField), by the caller's key.
    std::unordered_map<uint64_t, JPH::BodyID> groundFields;

    // Entity id → CharacterVirtual (for CharacterControllerComponent entities)
    std::unordered_map<uint32_t, std::unique_ptr<JPH::CharacterVirtual>> entityToCharacter;

    // Entity id → the character's object layer, remembered from the build. A
    // CharacterVirtual has no layer of its own (it is not a body), but every
    // query it makes needs one to be filtered against — so it is kept beside the
    // character rather than read from the component at query time: a character
    // whose collision layer changed must be rebuilt anyway (the editor's
    // PlayPhysicsInputs fingerprint covers that), and reading it fresh would let
    // the ground check and the slide disagree within one step.
    //
    // A parallel map rather than a struct in the one above, because the map is
    // read as `unique_ptr` in a dozen places and the only writer of this one is
    // the build. Never contains an entry the character map does not.
    std::unordered_map<uint32_t, JPH::ObjectLayer> characterLayer;

    // The layer to filter a character's queries with. Falls back to the Character
    // channel for an id the build never recorded — that cannot happen today, but
    // the fallback keeps a future caller from filtering against layer 0-static
    // and quietly walking through walls.
    JPH::ObjectLayer characterLayerOf(uint32_t entityId) const
    {
        const auto it = characterLayer.find(entityId);
        return it != characterLayer.end()
            ? it->second
            : HELayers::encode(HE::CollisionLayerConfig::kCharacter, true);
    }

    // ── Joints ────────────────────────────────────────────────────────────────
    // One live constraint per entity, keyed by the entity whose JointComponent
    // authored it ("entity A"). `partner` is remembered beside the Ref because
    // the reverse question — which joints does THIS body appear in — has to be
    // answerable when the partner is destroyed, and a Jolt constraint will not
    // hand its bodies back as entity ids.
    struct JointRecord
    {
        JPH::Ref<JPH::TwoBodyConstraint> constraint;
        uint32_t                         partner = 0;   // entity B
        // The two bodies, kept because the contact filter for collideConnected
        // is keyed by BodyID and a joint outlives the map lookup that found
        // them: by the time a joint is torn down, entityToBody may already have
        // lost the entry (destroyBodyFor erases the body it is about to remove).
        JPH::BodyID                      bodyA;
        JPH::BodyID                      bodyB;
    };
    std::unordered_map<uint32_t, JointRecord> joints;

    // Take a joint out of the simulation: the constraint AND the contact
    // exemption its collideConnected asked for. Every path that erases from
    // `joints` goes through here, because forgetting the second half leaves two
    // bodies permanently passing through each other after the joint that
    // excused them is gone.
    void detachJoint(const JointRecord& record)
    {
        physicsSystem.RemoveConstraint(record.constraint);
        setJointedPairCollides(record.bodyA, record.bodyB, true);
    }

    // The exemption itself, plus the one thing that makes a CHANGE to it visible.
    //
    // Jolt caches the outcome of a body pair from the previous step and reuses
    // it while neither body's cache is invalid (PhysicsSystem::ProcessBodyPair,
    // mUseBodyPairContactCache) — and "these two do not collide" is an outcome
    // like any other. Without this, OnContactValidate is simply not asked again
    // and a joint that is cut, or a collideConnected switched on mid-game, has
    // no effect at all until something else disturbs the pair. It is safe on a
    // body that has already gone: the lock fails and the call does nothing.
    void setJointedPairCollides(const JPH::BodyID& a, const JPH::BodyID& b, bool collides)
    {
        contactListener.setPairCollides(a, b, collides);
        auto& bodyInterface = physicsSystem.GetBodyInterface();
        bodyInterface.InvalidateContactCache(a);
        bodyInterface.InvalidateContactCache(b);
    }

    // Joints that are authored but not built: the partner has not spawned yet,
    // or the entity's own body was just torn down for a rebuild. Retried after
    // every successful body build.
    //
    // `attempts` is what keeps this from becoming a leak. It is reset to zero on
    // every pass that resolved ANYTHING, because a chain resolves one link per
    // pass and the entries at the far end would otherwise be dropped for being
    // patient. Only a pass in which nothing at all moved counts against them.
    //
    // `patient` is the other kind of waiting: the partner is not late, it is in
    // a streamed cell that is not loaded, and it will be back whenever the camera
    // is. Such an entry is not failing, so it is never counted against and never
    // given up on (a cell may be a long walk away, and every other cell's load
    // would otherwise use up its eight passes); it is retried quietly when its
    // partner exists, and it falls off the list once its owner is gone.
    struct PendingJoint
    {
        uint32_t entityId = 0;
        int      attempts = 0;
        bool     patient  = false;
    };
    std::vector<PendingJoint> pendingJoints;

    // Give up after this many fruitless passes and say so once. The number is
    // "more than any plausible spawn order needs" rather than a tuned value.
    static constexpr int kMaxJointAttempts = 8;

    // Joints that BROKE, waiting for pollJointBroken(). Plain vector rather than
    // the contact listener's mutex-guarded pair, because the only writer is
    // step() on the calling thread — Jolt never reports a broken constraint,
    // this class decides it.
    std::vector<PhysicsWorld::CollisionEvent> brokenJoints;

    void queueJoint(uint32_t entityId)
    {
        for (const auto& p : pendingJoints)
            if (p.entityId == entityId)
                return;
        pendingJoints.push_back({ entityId, 0, false });
    }

    // The same, for a joint that waits for a cell (see PendingJoint::patient). An
    // entry that is on the list already becomes patient: the partner it waited for
    // is the one that has just gone.
    void queuePatientJoint(uint32_t entityId)
    {
        for (auto& p : pendingJoints)
            if (p.entityId == entityId)
            {
                p.patient  = true;
                p.attempts = 0;
                return;
            }
        pendingJoints.push_back({ entityId, 0, true });
    }

    // Remove just the joint this entity AUTHORED, and leave alone the ones other
    // entities aimed AT it. That is what addJoint and removeJoint mean by "this
    // entity's joint"; PhysicsWorld::destroyJointsInvolving is the wider sweep,
    // and it is wider because a dying BODY takes both directions with it.
    bool destroyOwnJoint(uint32_t entityId)
    {
        const auto it = joints.find(entityId);
        const bool had = it != joints.end();
        if (had)
        {
            detachJoint(it->second);
            joints.erase(it);
        }
        unqueueJoint(entityId);
        return had;
    }

    void unqueueJoint(uint32_t entityId)
    {
        pendingJoints.erase(
            std::remove_if(pendingJoints.begin(), pendingJoints.end(),
                           [entityId](const PendingJoint& p) { return p.entityId == entityId; }),
            pendingJoints.end());
    }

    // Where ColliderShape::Mesh / ::ConvexHull get their triangles. Nullable —
    // see PhysicsWorld::setContentManager.
    ContentManager* content = nullptr;

    // The world this simulation belongs to, remembered from whichever call last
    // named it (initialize/step/addEntity). setPosition() needs it to keep the
    // TransformComponent in step with the teleport, and it takes no world of its
    // own: a teleport is written from game code that already knows the entity id
    // and nothing else. Never dereferenced without a validity check.
    HorizonWorld* world = nullptr;

    bool initialized = false;

    // step() iterates THESE, not the maps themselves. Rebuilt each step from the
    // map keys so that adding or removing a body from game code driven by the
    // step (a spawn on landing, a pickup that deletes itself) cannot invalidate
    // the iterator underneath it — that would be a rehash mid-loop, i.e. the
    // kind of crash that only shows up in a shipped build. Members rather than
    // locals so the per-frame allocation happens once.
    std::vector<std::pair<uint32_t, JPH::BodyID>> stepBodies;   // entity, its body
    std::vector<uint32_t>                         stepCharacters;

    // What the write-back last put into a resting (inactive) TOP-LEVEL body's
    // transform, and the Jolt pose it came from (SCN-601). For a top-level entity
    // the written pose is a function of the Jolt pose alone, so when Jolt still
    // reports that pose and the transform still holds what was written, writing
    // again would only repeat the values and set dirty: every sleeping body was a
    // changed transform on every step. The skip is exact
    // whatever this holds: a stale entry can only match when the transform
    // already has the right values. Erased with the body, so it does not grow.
    struct WriteBackMemo
    {
        glm::vec3 worldPos { 0.0f };
        glm::quat worldRot { 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 position { 0.0f };   // what the transform was given
        glm::vec3 rotation { 0.0f };
    };
    std::unordered_map<uint32_t, WriteBackMemo> writeBackMemo;

    // ── Time budget (Thema 178 step 3) ────────────────────────────────────────
    // See HE::PhysicsBudgetConfig. The budget is spent on the work around Update():
    // what queries and body work charged since the previous step comes off first,
    // the characters take the rest.
    HE::PhysicsBudgetConfig budget;
    HE::PhysicsBudgetStats  budgetStats;
    // Scene queries and body add/remove charge here from wherever they run (a
    // query may come from a job), the step takes the sums.
    std::atomic<int64_t>    queryNs{0};
    std::atomic<uint32_t>   queryCount{0};
    std::atomic<int64_t>    bodyNs{0};
    // Body work nests (addEntities → addEntity, removeEntityTree → removeEntityImpl);
    // only the outermost call charges. Game thread only, like every writer.
    int                     bodyWorkDepth = 0;
    // The time a character that was put off still owes (steppedDt), by entity.
    // Absent = nothing owed. Only the step writes it; removeEntity erases.
    std::unordered_map<uint32_t, float> characterOwed;

    // ── Water (Thema 179 step 2, PhysicsWorld::applyWater) ───────────────────
    // setWaterPhysics; HE_PHYSICS_WATER=0 starts a world with it off.
    bool                    waterOn = HE::PhysicsTuning::waterFromEnv() != 0;
    // Seconds of dt step() has been given since initialize(): the clock of the waves.
    double                  simTime = 0.0;
    // The landscapes with water, kept from step to step so that the wet rectangle of
    // one is only rescanned when its field's revision moved.
    HE::water::WaterIndex   waterIndex;
    // The time a body that the buoyancy put off still owes it (steppedDt), by entity.
    // Only the ones put off have an entry. Written by applyWater alone.
    std::unordered_map<uint32_t, float> waterOwed;
    // What the water made of a body at its latest serving, by entity: the share of its
    // volume under water and the lift (buoyancy factor times share: how many times its
    // own weight the water carries it). One map for both, so that the two cannot be
    // remembered for different sets of bodies.
    struct WaterTrack
    {
        float share = 0.0f;
        float lift  = 0.0f;
    };
    std::unordered_map<uint32_t, WaterTrack> waterTrack;
    // Bodies that went into the water or came out of it since the last pollWaterEvents
    // (Thema 179 step 5). Written by applyWater alone, bounded by kMaxWaterEvents.
    std::vector<PhysicsWorld::WaterEvent> waterEvents;
    // What the latest applyWater did, for the budget stats.
    uint32_t                waterWet = 0, waterDeferred = 0;
    // The rings on the water (Thema 179 step 3): raised by applyWater, aged by step(),
    // read by whoever packs them for the renderer. Display only.
    HE::water::RippleField  ripples;
    // When (simTime) a body last left a trail ring, by entity: a body moving through the
    // surface raises one every kTrailInterval, not one per step. Only a body that is
    // wet and moving has an entry; removeEntity and clear() erase.
    std::unordered_map<uint32_t, double> waterTrailAt;
    // Scratch, kept so the per-step allocation happens once.
    struct WaterCandidate
    {
        uint32_t            entity = 0;
        JPH::BodyID         id;
        float               owed   = 0.0f;
        HE::water::Surface  surface;
    };
    std::vector<WaterCandidate>    waterScratch;
    std::vector<HE::water::Region> waterRegions;
    std::unordered_map<uint32_t, float> waterOwedNext;
    std::unordered_map<uint32_t, WaterTrack> waterTrackNext;
    // The bodies the water has forbidden to sleep, by entity (with the body to give the
    // permission back to). A body afloat rides a surface that never stands still: left to
    // Jolt it would drop below the sleep speed in a lull between two waves, fall asleep,
    // and hang there while the water moved on — and the water only serves active bodies.
    // It may sleep again once it is fully under, out of the water, or the water is off.
    std::unordered_map<uint32_t, JPH::BodyID> waterNoSleep;
    std::unordered_set<uint32_t>              waterSeen;

    // ── Region hold (setRegionHold) ──────────────────────────────────────────
    // The test the application gave, or empty.
    PhysicsWorld::HoldTest holdTest;
    // The cheap half of it (setRegionHold's `mayHold`), or empty: false means the
    // test would say "no" to every position.
    PhysicsWorld::HoldProbe holdProbe;
    // Whether this step has to ask the test about anything. True without a probe,
    // and whenever a body or a character is held (it may have to be let go).
    bool holdNeeded() const
    {
        if (!holdTest)
            return false;
        if (!holdProbe || holdProbe())
            return true;
        return !heldBodies.empty() || !heldCharacters.empty();
    }
    // Every DYNAMIC body, by entity: the only ones the hold is asked about. Kept
    // beside entityToBody so that the per-step pass walks the few things that can
    // fall and not all the (tens of thousands of) static ones. A character's own
    // proxy is kinematic and is not in it. The body id rides along, so the pass
    // does not look the entity up in entityToBody once per body per step.
    std::unordered_map<uint32_t, JPH::BodyID> dynamicBodies;
    // The ones among them that are out of Jolt's broad phase right now. They stay
    // in entityToBody, so hasPhysics() is still true for them and a rebuild or a
    // removal finds them.
    std::unordered_set<uint32_t> heldBodies;
    // Characters that were not stepped the last time they were looked at.
    std::unordered_set<uint32_t> heldCharacters;

    // Hard limits handed to Jolt below. Exceeding the BODY table makes
    // CreateAndAddBody return an invalid id, which used to be swallowed silently —
    // the scene then simply had objects that never fell. That is logged instead.
    //
    // They were 1024 each — the numbers from Jolt's HelloWorld, whose own
    // comment says a real project wants "something in the order of 65536"
    // bodies and pairs and ~10240 contact constraints. 1024 bodies was the
    // first wall a larger world hit, long before float precision
    // (docs/world-streaming-baseline-2026-10-06.md §3.6). Jolt allocates the
    // body table and broadphase up front from these, a few MB per world.
    //
    // The pair and constraint caps are HE::PhysicsLimits now (`limits`): a dense
    // pile of ten thousand bodies filled the old ones in every step, and Jolt
    // dropped contacts without a word (docs/physics-threading-baseline.md §4).
    static constexpr uint32_t kMaxBodies = PhysicsWorld::kMaxBodies;

    explicit Impl(const HE::PhysicsLimits& lim)
        : limits(lim),
          tempAllocator(tempBlockSize(lim))
    {
        tempBlockBytes = tempBlockSize(lim);

        // Named, so a profiler and a thread dump can tell the Jolt workers from the
        // engine pool and the driver threads; Jolt names its own only on Windows and
        // Linux, and on macOS they were "(unnamed)" between Metal and SDL threads.
        // The log name matches what the engine pool does for its workers.
        jobSystem.SetThreadInitFunction([](int index)
        {
            char name[16];
            std::snprintf(name, sizeof(name), "Jolt-%d", index);
            HE::Log::setThreadName(name);
#if defined(__APPLE__)
            pthread_setname_np(name);
#endif
        });

        // Jolt's own worker threads (the caller joins in too). The environment
        // can pin the number from the start; the project's setting arrives later
        // through setThreadCount, once the application has read it. Whatever the
        // count, the simulation stays deterministic (Jolt, Docs/Architecture.md
        // "Deterministic Simulation").
        threads = HE::PhysicsTuning::resolveThreads(0, HE::PhysicsTuning::threadsFromEnv(),
                                                    std::thread::hardware_concurrency());
        jobSystem.Init(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, threads - 1);
        // The time budget: the default, unless the environment pins it; the project's
        // setting arrives through setBudget, like the thread count.
        budget.frameMs = HE::PhysicsBudgetRules::resolveFrameMs(
            budget.frameMs, HE::PhysicsBudgetRules::frameMsFromEnv());
        physicsSystem.Init(
            kMaxBodies,
            0,      // num body mutexes (0 = auto)
            lim.maxBodyPairs,
            lim.maxContactConstraints,
            bpLayerInterface,
            ovbpFilter,
            ooFilter
        );
        physicsSystem.SetContactListener(&contactListener);
    }

    // The scratch block for these caps, in the 32 bits Jolt's constructor takes.
    static JPH::uint tempBlockSize(const HE::PhysicsLimits& lim)
    {
        const std::size_t bytes = HE::PhysicsTuning::tempBytesFor(kMaxBodies, lim.maxContactConstraints);
        return static_cast<JPH::uint>(std::min<std::size_t>(bytes, 0xF0000000u));
    }
};

// The bodies of one addEntities charge: created and recorded in entityToBody, but
// not in the broad phase yet. Only addEntities makes one, and puts the lot in.
struct PhysicsWorld::BodyBatch
{
    std::vector<JPH::BodyID> ids;
};

// ─── Time budget: charging the work around Update() ───────────────────────────
namespace {

using BudgetClock = std::chrono::steady_clock;

// The newest step's numbers from ANY world, for the profiler panel (which has no
// handle on the world). Written once per step, read by the UI thread.
std::mutex             g_publishedMutex;
HE::PhysicsBudgetStats g_published;

void publishBudgetStats(const HE::PhysicsBudgetStats& stats)
{
    std::lock_guard<std::mutex> lock(g_publishedMutex);
    g_published = stats;
}

int64_t nsSince(BudgetClock::time_point from)
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(BudgetClock::now() - from).count();
}

thread_local int t_queryDepth = 0;

// Charges the scene query it lives in to the budget (and counts it). Queries are
// synchronous - a script wants the answer on this line - so they cannot be put off;
// they come off the characters' share of the budget in the next step instead. Nested
// queries (a query that calls another) charge once. Templated on the world's private
// Impl only so that this file-level class does not have to name it.
template <class ImplT>
class QueryCharge
{
public:
    explicit QueryCharge(ImplT* impl) : m_impl(impl), m_outer(t_queryDepth++ == 0), m_start(BudgetClock::now()) {}
    ~QueryCharge()
    {
        --t_queryDepth;
        if (!m_impl || !m_outer)
            return;
        m_impl->queryNs.fetch_add(nsSince(m_start), std::memory_order_relaxed);
        m_impl->queryCount.fetch_add(1, std::memory_order_relaxed);
    }
    QueryCharge(const QueryCharge&)            = delete;
    QueryCharge& operator=(const QueryCharge&) = delete;
private:
    ImplT*                  m_impl;
    bool                    m_outer;
    BudgetClock::time_point m_start;
};

// The same for the bodies a streamed cell adds and removes. Game thread only (every
// writer of the body tables is), so the nesting depth needs no atomics.
template <class ImplT>
class BodyWorkCharge
{
public:
    explicit BodyWorkCharge(ImplT* impl) : m_impl(impl), m_outer(impl && impl->bodyWorkDepth++ == 0), m_start(BudgetClock::now()) {}
    ~BodyWorkCharge()
    {
        if (!m_impl)
            return;
        --m_impl->bodyWorkDepth;
        if (m_outer)
            m_impl->bodyNs.fetch_add(nsSince(m_start), std::memory_order_relaxed);
    }
    BodyWorkCharge(const BodyWorkCharge&)            = delete;
    BodyWorkCharge& operator=(const BodyWorkCharge&) = delete;
private:
    ImplT*                  m_impl;
    bool                    m_outer;
    BudgetClock::time_point m_start;
};

} // namespace

// ─── World space ──────────────────────────────────────────────────────────────
namespace {

// Jolt knows exactly one space, the world's. TransformComponent stores a LOCAL
// pose, and the world pose is what falls out of walking the parent chain — so
// every pose crossing this boundary has to be converted, in both directions.
// Skipping the conversion is not a rounding error, it is two different worlds:
// an additively streamed zone hangs its whole content under the loaded scene's
// root, so its meshes stand at the zone position while its colliders sit at the
// authored origin, and NavigationSystem (which bakes from world matrices) walks
// a level the player collides with somewhere else.
//
// The walk goes through HE::TransformHierarchy rather than TransformComponent::
// worldMatrix, deliberately: worldMatrix is only as fresh as the last
// propagateTransforms(), and a body is built the moment an entity is SPAWNED —
// before anything has propagated. Reading it there hands Jolt the identity.

// A world matrix pulled apart into the three things Jolt is built from.
struct WorldPose
{
    glm::vec3 position{ 0.0f };
    glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
    glm::vec3 scale{ 1.0f };
};

WorldPose decomposeWorld(const glm::mat4& m)
{
    WorldPose out;
    out.position = glm::vec3(m[3]);

    glm::vec3 axis[3] = { glm::vec3(m[0]), glm::vec3(m[1]), glm::vec3(m[2]) };
    const float len[3] = { glm::length(axis[0]), glm::length(axis[1]), glm::length(axis[2]) };
    out.scale = glm::vec3(len[0], len[1], len[2]);

    // A zero scale is a real input, not a pathological one — the inspector lets
    // a user type 0 and every shape builder below already clamps against it.
    // Dividing by it would put a NaN in the quaternion and from there into the
    // body, where it surfaces as "the object disappeared".
    for (int i = 0; i < 3; ++i)
        axis[i] /= std::max(len[i], 1.0e-6f);

    // Column lengths cannot see a MIRROR: an odd number of negative scale axes
    // still leaves three positive lengths and a left-handed basis, which
    // quat_cast reads as a rotation that does not exist. The determinant is what
    // sees it. The sign goes on X by convention — any single axis rebuilds the
    // same matrix, and keeping it on one axis preserves the sign of the PRODUCT,
    // which is what buildMeshShape() reads to flip its triangle winding.
    if (glm::determinant(glm::mat3(m)) < 0.0f)
    {
        out.scale.x = -out.scale.x;
        axis[0]     = -axis[0];
    }

    out.rotation = glm::normalize(glm::quat_cast(glm::mat3(axis[0], axis[1], axis[2])));
    return out;
}

// The pose an entity actually stands at, parents included.
WorldPose worldPoseOf(HorizonWorld& world, Entity entity)
{
    return decomposeWorld(HE::worldMatrixOf(world, entity));
}

// The other direction, and the half that is easy to forget: what comes back out
// of Jolt is a WORLD pose, and a local one is where TransformComponent keeps it.
// A child written back raw walks away from its parent by the parent's offset on
// every single step, visibly, until it leaves the level.
//
// NOT COVERED, deliberately: the rotation half is exact only while the parent
// chain is free of NON-UNIFORM scale. Non-uniform scale shears a child, and a
// sheared basis has no rotation to extract — what comes out below is the closest
// rotation to it, so a physics-driven child of a squashed parent renders at a
// slightly different angle than its collider. Making that exact means storing a
// matrix per transform, which is a change to the transform format rather than to
// physics.
void writeBackWorldPose(HorizonWorld& world, Entity entity, TransformComponent& transform,
                        const glm::vec3& worldPos, const glm::quat& worldRot)
{
    // Position through the shared helper rather than a local copy of "invert the
    // parent": a second copy of that maths is exactly the drift
    // TransformHierarchy exists to prevent. It early-outs for a top-level entity,
    // which is the ordinary case — HorizonWorld::createEntity parents everything
    // to the world root, and the root carries no transform of its own.
    transform.position = HE::localPositionForWorld(world, entity, worldPos);

    glm::quat       localRot = worldRot;
    entt::registry& reg      = world.registry();
    const auto*     h        = reg.try_get<HierarchyComponent>(entity);
    const Entity    parent   = h ? h->parent : entt::null;
    if (parent != entt::null && parent != world.rootEntity() && reg.valid(parent))
        localRot = glm::normalize(glm::inverse(worldPoseOf(world, parent).rotation) * worldRot);

    transform.rotation = glm::degrees(glm::eulerAngles(localRot));
    transform.dirty    = true;
}

} // namespace

// ─── Collision shapes ─────────────────────────────────────────────────────────
namespace {

// The mesh a collider is built from: LOD0 when the entity has LODs, otherwise
// MeshComponent's own id.
//
// NOT MeshComponent::meshAssetId on a LOD entity: LODSystem overwrites that
// every frame with whatever level suits the camera distance, so a collider built
// from it would change shape as the player walks towards it. NavigationSystem
// takes LOD0 for the same reason, and physics and navigation disagreeing about
// the shape of the world is precisely the defect this is fixing.
const StaticMeshAsset* colliderSourceMesh(const entt::registry& reg, entt::entity entity,
                                          ContentManager* content)
{
    if (!content)
        return nullptr;

    HE::UUID meshId{};
    if (const auto* mc = reg.try_get<MeshComponent>(entity))
        meshId = mc->meshAssetId;
    if (const auto* lod = reg.try_get<LODComponent>(entity); lod && !lod->levels.empty())
        meshId = lod->levels.front().meshId;
    if (meshId == HE::UUID{})
        return nullptr;

    // Loaded here when it is not resident: a packaged game streams its scene's meshes and builds
    // the bodies in the same frame, and a body is built once. Without this the box stays for good.
    content->ensureResident(meshId);
    return content->getStaticMesh(meshId);
}

// Positions of a mesh asset, in whichever of the two layouts it carries: cooked
// (packaged) meshes are interleaved pos3+norm3+uv2, loose (editor) ones keep
// tightly packed positions. Same two cases NavigationSystem walks.
struct MeshPositions
{
    const float* data   = nullptr;
    std::size_t  count  = 0;
    std::size_t  stride = 0;
};

MeshPositions meshPositions(const StaticMeshAsset& mesh)
{
    MeshPositions p;
    if (mesh.cooked && !mesh.interleaved.empty())
    {
        p.count  = mesh.vertexCount;
        p.stride = 8;
        if (mesh.interleaved.size() < p.count * p.stride)
            return {};   // truncated cooked blob — better no shape than garbage
        p.data = mesh.interleaved.data();
    }
    else if (!mesh.vertices.empty())
    {
        p.data   = mesh.vertices.data();
        p.count  = mesh.vertices.size() / 3;
        p.stride = 3;
    }
    return p;
}

glm::vec3 scaledVertex(const MeshPositions& p, std::size_t i, const glm::vec3& scale)
{
    return { p.data[i * p.stride + 0] * scale.x,
             p.data[i * p.stride + 1] * scale.y,
             p.data[i * p.stride + 2] * scale.z };
}

// Box that encloses the scaled mesh. The fallback for every mesh-shaped collider
// that cannot be built — an approximate body still stops the player, an absent
// one drops them through the floor with nothing on screen to explain it.
JPH::ShapeSettings::ShapeResult boxFromMeshBounds(const MeshPositions& p, const glm::vec3& scale)
{
    // A Jolt box is centred on the body's own origin, and a mesh's bounds need
    // not be — so the extent is taken from the furthest vertex in each direction
    // rather than from the box's width. That over-covers an off-centre mesh,
    // which is the right way round for a fallback: too much collision is
    // noticeable and fixable, too little is a player falling through the world.
    glm::vec3 half(0.01f);
    for (std::size_t i = 0; i < p.count; ++i)
        half = glm::max(half, glm::abs(scaledVertex(p, i, scale)));
    return JPH::BoxShapeSettings(JPH::Vec3(half.x, half.y, half.z)).Create();
}

// Triangle mesh collider. Exact, static-only, and the right answer for level
// geometry: a house imported from glTF is a house, not the box around it.
JPH::ShapeSettings::ShapeResult buildMeshShape(const StaticMeshAsset& mesh, const glm::vec3& scale)
{
    JPH::ShapeSettings::ShapeResult failed;

    const MeshPositions p = meshPositions(mesh);
    if (!p.data || p.count == 0 || mesh.indices.size() < 3)
    {
        failed.SetError("mesh asset carries no triangles on the CPU");
        return failed;
    }

    JPH::VertexList verts;
    verts.reserve(p.count);
    for (std::size_t i = 0; i < p.count; ++i)
    {
        const glm::vec3 v = scaledVertex(p, i, scale);
        verts.push_back(JPH::Float3(v.x, v.y, v.z));
    }

    // Jolt treats mesh triangles as SINGLE SIDED and expects counter-clockwise
    // winding. A mirrored scale (odd number of negative axes) reverses it, and
    // the result would be a house you can walk into but not out of.
    const bool flipped = (scale.x * scale.y * scale.z) < 0.0f;

    JPH::IndexedTriangleList tris;
    tris.reserve(mesh.indices.size() / 3);
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
    {
        const uint32_t a = mesh.indices[i + 0];
        const uint32_t b = mesh.indices[i + 1];
        const uint32_t c = mesh.indices[i + 2];
        if (a >= p.count || b >= p.count || c >= p.count)
            continue;   // malformed asset — drop the triangle, keep the mesh
        tris.push_back(JPH::IndexedTriangle(a, flipped ? c : b, flipped ? b : c));
    }
    if (tris.empty())
    {
        failed.SetError("every triangle of the mesh asset was degenerate or out of range");
        return failed;
    }

    return JPH::MeshShapeSettings(std::move(verts), std::move(tris)).Create();
}

// Convex hull of the same triangles. What Mesh cannot be: dynamic. A crate, a
// rock, a piece of debris — anything that has to fall and tumble but is not
// honestly a box.
JPH::ShapeSettings::ShapeResult buildConvexHullShape(const StaticMeshAsset& mesh,
                                                     const glm::vec3&       scale,
                                                     uint32_t               entityId)
{
    JPH::ShapeSettings::ShapeResult failed;

    const MeshPositions p = meshPositions(mesh);
    if (!p.data || p.count == 0)
    {
        failed.SetError("mesh asset carries no vertices on the CPU");
        return failed;
    }

    JPH::Array<JPH::Vec3> points;
    points.reserve(p.count);
    for (std::size_t i = 0; i < p.count; ++i)
    {
        const glm::vec3 v = scaledVertex(p, i, scale);
        points.push_back(JPH::Vec3(v.x, v.y, v.z));
    }

    // A hull may hold at most ConvexHullShape::cMaxPointsInHull (256) points, and
    // Jolt reports that as an ERROR rather than simplifying — a detailed asset
    // would otherwise end up with no body at all. mHullTolerance is how far a
    // point may sit outside the hull, so raising it is exactly "give me a coarser
    // hull"; the ladder below asks for the tightest one that fits.
    for (const float tolerance : { 1.0e-3f, 0.05f, 0.25f })
    {
        JPH::ConvexHullShapeSettings settings(points);
        settings.mHullTolerance = tolerance;
        JPH::ShapeSettings::ShapeResult result = settings.Create();
        if (!result.HasError())
        {
            if (tolerance > 1.0e-3f)
                HE_LOG_WARN(Physics, "Entity %u: convex hull needed a %.2f m tolerance to fit "
                                     "Jolt's %d-point limit — the collider is coarser than the mesh",
                            entityId, static_cast<double>(tolerance),
                            JPH::ConvexHullShape::cMaxPointsInHull);
            return result;
        }
        failed = std::move(result);
    }
    return failed;
}

// The one place that turns a ColliderComponent into a Jolt shape. initialize()
// and addEntity() both come through here, because two copies of this switch
// would be two engines' worth of collision behaviour within a release of each
// other.
//
// `worldScale` is the entity's scale AFTER its parents, not TransformComponent::
// scale — a prop inside a scaled zone is drawn at the composed scale, so that is
// the size its collider has to be.
//
// KNOWN LIMITATION, and it predates this: only the two shapes below that are
// built from geometry (Mesh, Convex Hull) and the no-collider
// fallback take scale into account at all. Box, Sphere and Capsule use their
// AUTHORED dimensions and ignore scale entirely. Making those scale means
// wrapping every shape in a JPH::ScaledShape — one decision for all five, plus a
// migration for every scene whose colliders were authored around the current
// behaviour — so it is a deliberate hold, not an oversight.
ColliderBuild buildColliderShape(const entt::registry& reg,
                                 entt::entity          entity,
                                 const glm::vec3&      worldScale,
                                 ContentManager*       content)
{
    const uint32_t entityId = static_cast<uint32_t>(entity);
    const auto*    col      = reg.try_get<ColliderComponent>(entity);
    ColliderBuild  out;

    if (!col)
    {
        // abs(): decomposeWorld puts a mirror's sign on X, and a box has no
        // mirrored form — the signed value would clamp to a 0.01 m slab.
        const glm::vec3 halfEx = glm::max(glm::abs(worldScale) * 0.5f, glm::vec3(0.01f));
        out.result = JPH::BoxShapeSettings(JPH::Vec3(halfEx.x, halfEx.y, halfEx.z)).Create();
        return out;
    }

    // The box every failing branch falls back to. Authored half extents, so it
    // is at least the size the user drew in the inspector.
    const auto authoredBox = [col]() {
        return JPH::BoxShapeSettings(
            JPH::Vec3(std::max(0.01f, col->halfExtents.x),
                      std::max(0.01f, col->halfExtents.y),
                      std::max(0.01f, col->halfExtents.z))).Create();
    };

    // The limitation above is deliberate; being SILENT about it was not. An
    // authored primitive on a scaled entity is drawn at one size and collides at
    // another, and nothing said so — the third-person template shipped a 1 m
    // collider under a 60 m floor exactly this way, and the first person to press
    // Play walked off the middle of the world and fell out of it.
    //
    // The scaled entity is the only case worth a word: at scale 1 the authored
    // number IS the size. Throttled, and it names the factor so the fix (multiply
    // the extents yourself, or delete the collider and let the scaled fallback
    // build it) is arithmetic rather than a hunt.
    if (col->shape == ColliderShape::Box || col->shape == ColliderShape::Sphere ||
        col->shape == ColliderShape::Capsule)
    {
        const glm::vec3 s = glm::abs(worldScale);
        if (std::abs(s.x - 1.0f) > 0.01f || std::abs(s.y - 1.0f) > 0.01f ||
            std::abs(s.z - 1.0f) > 0.01f)
            HE_LOG_THROTTLE(Physics, Warning, 10.0,
                "Entity %u: a Box/Sphere/Capsule collider uses its AUTHORED size and ignores "
                "the entity's scale (%.2f, %.2f, %.2f) - so it collides at a different size "
                "than it is drawn. Scale the collider's own numbers by that factor, or remove "
                "the Collider component and let physics build one from the scale",
                entityId, s.x, s.y, s.z);
    }

    switch (col->shape)
    {
    case ColliderShape::Sphere:
        out.result = JPH::SphereShapeSettings(std::max(0.01f, col->radius)).Create();
        break;

    case ColliderShape::Capsule: {
        const float halfCyl = std::max(0.0f, col->height * 0.5f - col->radius);
        out.result = JPH::CapsuleShapeSettings(halfCyl, std::max(0.01f, col->radius)).Create();
        break;
    }

    case ColliderShape::Mesh:
    case ColliderShape::ConvexHull: {
        const bool wantsMesh = col->shape == ColliderShape::Mesh;
        out.mustBeStatic     = wantsMesh;

        const StaticMeshAsset* mesh = colliderSourceMesh(reg, entity, content);
        if (!mesh)
        {
            HE_LOG_ERROR(Physics, "Entity %u: %s collider has no mesh to build from (%s) "
                                  "— falling back to a box collider",
                         entityId, wantsMesh ? "Mesh" : "Convex Hull",
                         content ? "the entity has no mesh asset, or it is not loaded"
                                 : "the physics world has no ContentManager");
            out.result       = authoredBox();
            out.mustBeStatic = false;
            break;
        }

        // The SIGNED world scale on purpose: buildMeshShape reads the sign of
        // its product to flip the triangle winding of a mirrored entity.
        out.result = wantsMesh ? buildMeshShape(*mesh, worldScale)
                               : buildConvexHullShape(*mesh, worldScale, entityId);
        if (out.result.HasError())
        {
            HE_LOG_ERROR(Physics, "Entity %u: %s collider could not be built (%s) "
                                  "— falling back to the mesh's bounding box",
                         entityId, wantsMesh ? "Mesh" : "Convex Hull",
                         out.result.GetError().c_str());
            const MeshPositions p = meshPositions(*mesh);
            out.result = (p.data && p.count > 0) ? boxFromMeshBounds(p, worldScale)
                                                 : authoredBox();
            out.mustBeStatic = false;
        }
        break;
    }

    case ColliderShape::Box:
        out.result = authoredBox();
        break;

    default:
        // Was `default: // Box` for all three of the original shapes, which meant
        // every value added to the enum afterwards became a silent cube. That
        // reads as "physics ignores my setting" and has no log line to find.
        // The retired height-field value (5) lands here too: a scene may still hold it.
        HE_LOG_ERROR(Physics, "Entity %u: collider shape %u is retired or unknown to this build "
                              "— falling back to a box collider",
                     entityId, static_cast<unsigned>(col->shape));
        out.result = authoredBox();
        break;
    }

    return out;
}

// Why a teleport (or a push) found nothing to act on. Spelled once, because it
// is read by whoever wrote the game script, not by whoever wrote the engine.
constexpr const char* kNoPhysicsReason =
    "the entity has neither a rigid body nor a character controller — add a "
    "RigidBodyComponent (or a CharacterControllerComponent) to give it one, or "
    "use transform.setPosition to move something that has no physics at all";

// Why a jump found nothing to jump with. Same audience as the line above.
constexpr const char* kNoCharacterReason =
    "it has no character controller — a jump moves a CharacterControllerComponent, "
    "so add one to the entity, or launch a rigid body with Physics.Body.addImpulse instead";

// The authoring component behind a character, or null. In one place because the
// jump reads it (jumpSpeed), gates on it (isGrounded, airTime) and mirrors back
// into it — three lookups that must not be able to disagree about validity.
CharacterControllerComponent* characterComponentOf(HorizonWorld* world, uint32_t entityId)
{
    if (!world) return nullptr;
    auto&        reg    = world->registry();
    const Entity entity = static_cast<Entity>(entityId);
    return reg.valid(entity) ? reg.try_get<CharacterControllerComponent>(entity) : nullptr;
}

// Coyote time: how long after walking off a ledge a jump is still granted.
// 0.12 s is about seven fixed steps — long enough to cover a player who pressed
// the button one frame late, short enough that nobody can read it as a second
// jump. See PhysicsWorld::jumpCharacter for why this is a constant and not an
// authored field.
constexpr float kCoyoteWindow = 0.12f;

// The bodies a character walks through: its own, and triggers.
//
// Its own is the kinematic collision proxy on the same entity, which sits
// exactly where the character is: collided with, it stops the character from
// moving, and after a teleport it would be the ground it stands on in mid-air.
// It is also every solid part that hangs on the character (a shield), which
// comes along when the character is turned or teleported (moveChildBodies).
// Dynamic bodies below it are loose and stay obstacles.
//
// A trigger blocks nothing, and nobody listens to a character's sensor contacts
// (the proxy raises the overlap events), so it can only pass for ground.
class CharacterBodyFilter final : public JPH::BodyFilter
{
public:
    CharacterBodyFilter(HorizonWorld* world, uint32_t entityId)
        : m_world(world), m_self(static_cast<Entity>(entityId)) {}

    bool ShouldCollideLocked(const JPH::Body& inBody) const override
    {
        if (inBody.IsSensor()) return false;
        Entity at = static_cast<Entity>(static_cast<uint32_t>(inBody.GetUserData()));
        if (at == m_self) return false;
        if (inBody.IsDynamic() || !m_world) return true;
        const entt::registry& reg = m_world->registry();
        while (reg.valid(at))
        {
            const auto* h = reg.try_get<HierarchyComponent>(at);
            if (!h) break;
            at = h->parent;
            if (at == m_self) return false;
        }
        return true;
    }

private:
    HorizonWorld* m_world;
    Entity        m_self;
};

// Does the character stand on something, or slide down it? Not Jolt's
// IsSupported(), which also says yes to a wall or a ceiling brushed in mid-air:
// every contact that does not carry the character is "steep ground" to it. The
// limit is the one Jolt averages the ground normal with, about 85 degrees.
bool isOnGround(const JPH::CharacterVirtual& character)
{
    using Ground = JPH::CharacterBase::EGroundState;
    return character.GetGroundState() == Ground::OnGround
        || (character.GetGroundState() == Ground::OnSteepGround && character.GetGroundNormal().GetY() >= 0.08f);
}

// The character's share in a collision with this body, by mass: 0 against a
// feather, 1 against anything that is not loose.
float shareOfBlow(const JPH::PhysicsSystem& system, const JPH::CharacterVirtual& character, const JPH::BodyID& id)
{
    const JPH::BodyLockRead lock(system.GetBodyLockInterface(), id);
    if (!lock.Succeeded() || !lock.GetBody().IsDynamic()) return 1.0f;
    return 1.0f / (1.0f + lock.GetBody().GetMotionProperties()->GetInverseMass() * character.GetMass());
}

// Does the ground take the character along? A loose body lighter than the
// character does not: Jolt puts the character's weight on it in every step, so its
// velocity is mostly the kick it got from the character, and riding that throws
// the character off.
bool isCarried(const JPH::PhysicsSystem& system, const JPH::CharacterVirtual& character)
{
    return isOnGround(character) && shareOfBlow(system, character, character.GetGroundBodyID()) >= 0.5f;
}

// The four filters every CharacterVirtual query takes. Bundled because
// ExtendedUpdate in step() and RefreshContacts after a teleport must use the
// SAME ones — a character refreshed against a different filter set would resolve
// its ground against a different world than it walks in.
struct CharacterFilters
{
    JPH::DefaultBroadPhaseLayerFilter bp;
    JPH::DefaultObjectLayerFilter     ol;
    CharacterBodyFilter               body;
    JPH::ShapeFilter                  shape;

    // `layer` is the character's OWN object layer — what the matrix is consulted
    // for. It is always a moving one (a character that cannot move is not a
    // character), so only the channel varies from one character to the next, and
    // that is why the filters are built per character rather than once per step.
    CharacterFilters(const ObjectVsBPLayerFilterImpl& ovbp, const ObjectLayerPairFilterImpl& oo,
                     JPH::ObjectLayer layer, HorizonWorld* world, uint32_t entityId)
        : bp(ovbp, layer), ol(oo, layer), body(world, entityId) {}
};

// What a character forgets in a teleport (setPosition/setTransform).
void settleTeleported(CharacterControllerComponent& cc, bool resetVelocity)
{
    // Spend the coyote credit: a teleport is not a step off a ledge, and the
    // ground the character was standing on is not under it any more. Without
    // this, a player respawned into mid-air could still jump off nothing for the
    // length of the window. The next step re-earns it if they arrived on solid
    // ground.
    cc.airTime = kCoyoteWindow;
    // The mirror too, not only Jolt: every mover reads the vertical speed back
    // from here and would hand the fall that was just reset to the next step.
    if (resetVelocity)
        cc.velocity = cc.groundVelocity = glm::vec3(0.0f);
}

} // namespace

// ─── PhysicsWorld ─────────────────────────────────────────────────────────────
PhysicsWorld::PhysicsWorld()
    : PhysicsWorld(HE::PhysicsLimits{})
{
}

PhysicsWorld::PhysicsWorld(const HE::PhysicsLimits& limits)
{
    joltEnsureInit();
    HE::PhysicsLimits lim = limits;
    // A cap of zero is a world that can never hold a contact; Jolt asserts on it.
    lim.maxBodyPairs          = std::max<uint32_t>(lim.maxBodyPairs, 1u);
    lim.maxContactConstraints = std::max<uint32_t>(lim.maxContactConstraints, 1u);
    m_impl = std::make_unique<Impl>(lim);
    // Once per process: a test run builds hundreds of worlds, and the line is for
    // the log of a game or an editor session, where there is one.
    HE_LOG_ONCE(Physics, Info,
                "Physics world: %d thread(s) per step (%d Jolt worker(s) + the caller) on %u hardware "
                "thread(s); limits %u body pairs, %u contact constraints; %zu MiB scratch block",
                m_impl->threads, m_impl->threads - 1, std::thread::hardware_concurrency(),
                lim.maxBodyPairs, lim.maxContactConstraints, m_impl->tempBlockBytes >> 20);
}

PhysicsWorld::~PhysicsWorld()
{
    clear();
}

void PhysicsWorld::setThreadCount(int threads)
{
    if (!m_impl)
        return;
    const int resolved = HE::PhysicsTuning::resolveThreads(
        threads, HE::PhysicsTuning::threadsFromEnv(), std::thread::hardware_concurrency());
    if (resolved == m_impl->threads)
        return;   // joining and starting workers is not free, and nothing would change

    // Jolt's SetNumThreads joins the workers and starts new ones; it is only legal
    // between steps, which is the only place the applications call this from.
    m_impl->jobSystem.SetNumThreads(resolved - 1);
    HE_LOG_INFO(Physics, "Physics threads: %d -> %d (%d Jolt worker(s) + the caller)",
                m_impl->threads, resolved, resolved - 1);
    m_impl->threads = resolved;
}

int PhysicsWorld::threadCount() const
{
    return m_impl ? m_impl->threads : 1;
}

PhysicsWorld::StepStats PhysicsWorld::stepStats() const
{
    return m_impl ? m_impl->stats : StepStats{};
}

void PhysicsWorld::setBudget(const HE::PhysicsBudgetConfig& config)
{
    if (!m_impl)
        return;
    HE::PhysicsBudgetConfig resolved = config;
    // The environment wins over whatever the application asks for (a benchmark or a
    // bug report pins it), 0 meaning "no budget".
    resolved.frameMs = HE::PhysicsBudgetRules::resolveFrameMs(
        config.frameMs, HE::PhysicsBudgetRules::frameMsFromEnv());
    m_impl->budget = resolved;
    m_impl->contactListener.setLimit(resolved.eventsPerPoll);
    if (resolved.frameMs <= 0.0)
        m_impl->characterOwed.clear();   // no budget: nobody owes anything
}

HE::PhysicsBudgetConfig PhysicsWorld::budget() const
{
    return m_impl ? m_impl->budget : HE::PhysicsBudgetConfig{};
}

HE::PhysicsBudgetStats PhysicsWorld::budgetStats() const
{
    return m_impl ? m_impl->budgetStats : HE::PhysicsBudgetStats{};
}

HE::PhysicsBudgetStats PhysicsWorld::lastBudgetStats()
{
    std::lock_guard<std::mutex> lock(g_publishedMutex);
    return g_published;
}

void PhysicsWorld::setWaterPhysics(bool on)
{
    if (!m_impl)
        return;
    m_impl->waterOn = on;
    if (!on)
    {
        // Nothing is owed and nothing is wet while the water does nothing.
        m_impl->waterOwed.clear();
        m_impl->waterTrack.clear();
        m_impl->waterTrailAt.clear();
    }
}

bool PhysicsWorld::waterPhysics() const
{
    return m_impl && m_impl->waterOn;
}

double PhysicsWorld::simTime() const
{
    return m_impl ? m_impl->simTime : 0.0;
}

float PhysicsWorld::submergedFraction(uint32_t entityId) const
{
    if (!m_impl)
        return 0.0f;
    const auto it = m_impl->waterTrack.find(entityId);
    return it != m_impl->waterTrack.end() ? it->second.share : 0.0f;
}

float PhysicsWorld::waterLift(uint32_t entityId) const
{
    if (!m_impl)
        return 0.0f;
    const auto it = m_impl->waterTrack.find(entityId);
    return it != m_impl->waterTrack.end() ? it->second.lift : 0.0f;
}

std::vector<PhysicsWorld::WaterEvent> PhysicsWorld::pollWaterEvents()
{
    if (!m_impl)
        return {};
    std::vector<WaterEvent> result;
    result.swap(m_impl->waterEvents);
    return result;
}

HE::water::RippleField& PhysicsWorld::waterRipples()
{
    return m_impl->ripples;
}

const HE::water::RippleField& PhysicsWorld::waterRipples() const
{
    return m_impl->ripples;
}

HE::PhysicsLimits PhysicsWorld::limits() const
{
    return m_impl ? m_impl->limits : HE::PhysicsLimits{};
}

std::size_t PhysicsWorld::tempBytes() const
{
    return m_impl ? m_impl->tempBlockBytes : 0;
}

void PhysicsWorld::setContentManager(ContentManager* content)
{
    if (m_impl)
        m_impl->content = content;
}

void PhysicsWorld::setCollisionLayers(const HE::CollisionLayerConfig& config)
{
    if (!m_impl)
        return;
    // The filter is a member of Impl and Jolt only holds a pointer to it (handed
    // over in PhysicsSystem::Init), so writing through it here is all it takes —
    // no re-Init, no rebuild of any body. Bodies keep the object layer they were
    // created with; only the answer to "may these two touch" changes.
    m_impl->ooFilter.setLayers(config);

    // …and then every body is woken, which is the half that is easy to miss. A
    // SLEEPING body is not in Jolt's active set: nothing re-asks the broadphase
    // about it, so switching the floor out from under a settled crate would
    // leave it hanging in the air until something else disturbed it. That is
    // precisely the case an author hits — edit the matrix during play, on a
    // scene that has come to rest — so the wake-up is not an optimisation
    // detail, it is what makes the promise above true.
    //
    // Statics are skipped by Jolt itself, and this runs once per matrix edit
    // (the editor on a change, GameApplication before a single body exists), so
    // it never touches the frame loop.
    //
    // Not the held ones: a body the region hold took out of the broad phase must
    // not be woken (Jolt would put it on its active list, outside the tree). It
    // is woken when the hold ends, and by then the matrix is the new one.
    std::vector<JPH::BodyID> ids;
    ids.reserve(m_impl->entityToBody.size());
    for (const auto& [entityId, bodyId] : m_impl->entityToBody)
        if (!m_impl->heldBodies.count(entityId))
            ids.push_back(bodyId);
    if (!ids.empty())
        m_impl->physicsSystem.GetBodyInterface().ActivateBodies(
            ids.data(), static_cast<int>(ids.size()));
}

bool PhysicsWorld::buildBodyFor(HorizonWorld& world, uint32_t entityId, BodyBatch* batch)
{
    auto&        reg    = world.registry();
    const Entity entity = static_cast<Entity>(entityId);
    if (!reg.valid(entity))
        return false;

    const auto* transform = reg.try_get<TransformComponent>(entity);
    const auto* rb        = reg.try_get<RigidBodyComponent>(entity);
    if (!transform || !rb)
        return false;

    // The WORLD pose, composed from the parent chain here and now — not
    // TransformComponent's own fields, which are LOCAL. Treating a local pose as
    // a world one is how an additively streamed zone ended up with its meshes at
    // the zone position and its colliders at the authored origin, and how a
    // prefab spawned at (100, 0, 100) gave its child a collider at (2, 0, 0)
    // instead of (102, 0, 100). It is built ONCE per body, here and in
    // addEntity() — step() never rebuilds — so the upward walk is paid per spawn,
    // not per frame.
    const WorldPose pose = worldPoseOf(world, entity);

    const auto* col   = reg.try_get<ColliderComponent>(entity);
    auto          ahead = m_impl->shapesAhead.extract(entityId);
    ColliderBuild build = ahead ? std::move(ahead.mapped()) : buildColliderShape(reg, entity, pose.scale, m_impl->content);
    if (build.result.HasError())
    {
        HE_LOG_ERROR(Physics, "Entity %u: rigid-body collider shape could not be built (%s) "
                              "— entity has no physics body",
                     entityId, build.result.GetError().c_str());
        return false;
    }

    const JPH::Quat  jq { pose.rotation.x, pose.rotation.y, pose.rotation.z, pose.rotation.w };
    const JPH::RVec3 pos(pose.position.x, pose.position.y, pose.position.z);

    // The authored channel travels with the body; the moving bit is decided by
    // the motion type below and packed in at the end, so a downgrade to Static
    // cannot leave the two disagreeing.
    const uint8_t channel = sanitizeChannel(rb->collisionLayer, entityId, "its rigid body");

    JPH::EMotionType motionType;
    bool             moving;
    switch (rb->type)
    {
    case RigidBodyType::Dynamic:
        motionType = JPH::EMotionType::Dynamic;
        moving     = true;
        break;
    case RigidBodyType::Kinematic:
        motionType = JPH::EMotionType::Kinematic;
        moving     = true;
        break;
    default: // Static
        motionType = JPH::EMotionType::Static;
        moving     = false;
        break;
    }

    // A triangle mesh is a surface with no inside, so Jolt cannot give it mass or
    // inertia — but it does not refuse the body either, it simulates it with
    // nonsense. Downgrade loudly: an object that stopped
    // moving is a bug the author can see and fix, a body integrating garbage is
    // one they cannot.
    if (build.mustBeStatic && motionType != JPH::EMotionType::Static)
    {
        HE_LOG_WARN(Physics, "Entity %u: a %s rigid body cannot use this collider shape "
                             "(Jolt has no solver state for a surface) — forced to Static. "
                             "Use Convex Hull for a body that has to move.",
                    entityId, rb->type == RigidBodyType::Dynamic ? "Dynamic" : "Kinematic");
        motionType = JPH::EMotionType::Static;
        moving     = false;
    }

    JPH::BodyCreationSettings bcs(build.result.Get(), pos, jq, motionType,
                                  HELayers::encode(channel, moving));
    // Gated on the FINAL motion type, not on rb->type: after a downgrade, asking
    // Jolt to calculate inertia for a static mesh body is a request it cannot
    // satisfy.
    if (motionType == JPH::EMotionType::Dynamic)
    {
        bcs.mMassPropertiesOverride.mMass = rb->mass;
        bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
    }
    bcs.mFriction    = rb->friction;
    bcs.mRestitution = rb->restitution;
    // ColliderComponent::isTrigger was authored, serialised and drawn in its
    // own debug colour, but never reached Jolt — so a trigger volume blocked
    // like a wall and produced no overlap events at all. A sensor passes
    // bodies through and still reports contacts, which is what the
    // OnBeginOverlap / OnEndOverlap pair is built from.
    bcs.mIsSensor = col && col->isTrigger;

    const JPH::EActivation activation = (motionType == JPH::EMotionType::Static)
        ? JPH::EActivation::DontActivate
        : JPH::EActivation::Activate;

    // Store entity ID in body user data for reverse lookup during raycasts.
    // This is the ONLY body → entity mapping: raycast, sphereCast, overlapSphere
    // and every collision event read it and nothing else. A body created without
    // it is invisible to all of them, silently.
    bcs.mUserData = static_cast<uint64_t>(entityId);

    // In a charge the body is only CREATED here and goes into the broad phase with
    // the others (addEntities), activated then; a lone build adds it at once.
    auto&       bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    JPH::BodyID bodyId;
    if (batch)
    {
        const JPH::Body* created = bodyInterface.CreateBody(bcs);
        if (created)
            bodyId = created->GetID();
    }
    else
        bodyId = bodyInterface.CreateAndAddBody(bcs, activation);
    if (bodyId.IsInvalid())
    {
        HE_LOG_ERROR(Physics, "Entity %u: body creation failed — the %u-body limit is "
                              "most likely exhausted (%zu created so far)",
                     entityId, Impl::kMaxBodies, m_impl->entityToBody.size());
        return false;
    }

    if (batch)
        batch->ids.push_back(bodyId);
    m_impl->entityToBody[entityId] = bodyId;
    if (motionType == JPH::EMotionType::Dynamic)
        m_impl->dynamicBodies[entityId] = bodyId;
    return true;
}

bool PhysicsWorld::buildCharacterFor(HorizonWorld& world, uint32_t entityId)
{
    auto&        reg    = world.registry();
    const Entity entity = static_cast<Entity>(entityId);
    if (!reg.valid(entity))
        return false;

    const auto* transform = reg.try_get<TransformComponent>(entity);
    const auto* cc        = reg.try_get<CharacterControllerComponent>(entity);
    if (!transform || !cc)
        return false;

    // An entity carrying BOTH a CharacterController and a RigidBody is the
    // NORMAL case, not an exotic one: EntityHost::defaultComponents gives it to
    // every PlayerCharacter, because the kinematic body is the collision proxy
    // other bodies see and the character is what moves. Both are built.
    //
    // The two are kept from fighting elsewhere: the body write-back skips
    // character entities (the character owns the transform), the character
    // ignores its own body while stepping, and the body is dragged along after
    // (see step()).
    //
    // Only a capsule or a sphere collider is honoured here — a character IS a
    // capsule as far as Jolt's walk/step/slide solver is concerned, so a box or
    // a mesh collider on a character entity still yields the default capsule.
    //
    // The dimensions below are the AUTHORED ones; world scale is not applied,
    // exactly as for Box/Sphere/Capsule in buildColliderShape (see the limitation
    // noted there). A character scaled by its transform keeps a full-size capsule.
    JPH::ShapeSettings::ShapeResult shapeResult;
    const auto* col = reg.try_get<ColliderComponent>(entity);
    if (col && col->shape == ColliderShape::Capsule)
    {
        const float halfCyl = std::max(0.0f, col->height * 0.5f - col->radius);
        shapeResult = JPH::CapsuleShapeSettings(halfCyl, std::max(0.01f, col->radius)).Create();
    }
    else if (col && col->shape == ColliderShape::Sphere)
    {
        shapeResult = JPH::SphereShapeSettings(std::max(0.01f, col->radius)).Create();
    }
    else
    {
        // Default: capsule height=2.0, radius=0.3
        shapeResult = JPH::CapsuleShapeSettings(0.7f, 0.3f).Create();
    }
    if (shapeResult.HasError())
    {
        HE_LOG_ERROR(Physics, "Entity %u: character-controller shape could not be built (%s) "
                              "— the character will not move",
                     entityId, shapeResult.GetError().c_str());
        return false;
    }

    JPH::CharacterVirtualSettings cvs;
    cvs.mMass             = cc->mass;
    cvs.mCharacterPadding = cc->skinWidth;
    cvs.mShape            = shapeResult.Get();
    cvs.mUp               = JPH::Vec3::sAxisY();
    cvs.mMaxSlopeAngle    = JPH::DegreesToRadians(cc->slopeLimit);

    // World pose, for the same reason buildBodyFor uses one: a character spawned
    // as part of a prefab or inside an additively loaded zone stands where the
    // hierarchy puts it, not where its own local transform says.
    const WorldPose  pose = worldPoseOf(world, entity);
    const JPH::RVec3 pos(pose.position.x, pose.position.y, pose.position.z);
    const JPH::Quat  jq { pose.rotation.x, pose.rotation.y, pose.rotation.z, pose.rotation.w };

    m_impl->entityToCharacter[entityId] = std::make_unique<JPH::CharacterVirtual>(
        &cvs, pos, jq, static_cast<uint64_t>(entityId), &m_impl->physicsSystem);
    // Always a MOVING layer: the character is the thing that walks, and a
    // non-moving one would never be asked about the non-moving tree it needs to
    // stand on.
    m_impl->characterLayer[entityId] = HELayers::encode(
        sanitizeChannel(cc->collisionLayer, entityId, "its character controller"), true);
    return true;
}

// ─── Joints ───────────────────────────────────────────────────────────────────
namespace {

// A hinge needs a second axis to say where angle zero is; a slider needs one to
// pin down the rotation it forbids. Any perpendicular does, as long as BOTH
// bodies are given the SAME one — that is what defines the current pose as the
// zero pose, which is Jolt's own recipe for setting a constraint up in world
// space.
glm::vec3 anyPerpendicular(const glm::vec3& axis)
{
    // Cross with whichever cardinal the axis is least parallel to, or the result
    // is a zero-length vector and the joint's frame is undefined.
    const glm::vec3 reference = std::abs(axis.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f)
                                                        : glm::vec3(1.0f, 0.0f, 0.0f);
    return glm::normalize(glm::cross(reference, axis));
}

JPH::Vec3 toJolt(const glm::vec3& v) { return JPH::Vec3(v.x, v.y, v.z); }

// ── The motor, on the two types that have one ────────────────────────────────
// Hinge and Slider are the joints with a single degree of freedom, which is what
// there is to drive; the other three have nothing to turn or push. Returns false
// for those, so the caller can say so rather than pretending it worked.
//
// THE FORCE IS THE SWITCH. At or below zero the motor is Off, which is the
// default and so nothing an old scene carries starts moving; a target of zero
// with force behind it is a brake, which is how a door is held shut. Reading the
// target as the switch would have made that ordinary case unreachable.
//
// The limits are set BEFORE the state: Jolt asserts in SetMotorState that the
// MotorSettings are valid, and a torque limit is part of being valid.
bool applyJointMotor(JPH::TwoBodyConstraint& constraint, float targetSpeed, float maxForce)
{
    const bool on = maxForce > 0.0f;
    switch (constraint.GetSubType())
    {
    case JPH::EConstraintSubType::Hinge:
    {
        auto& hinge = static_cast<JPH::HingeConstraint&>(constraint);
        // Newton-METRES: an angular motor's budget is a torque, and Jolt reads
        // the torque limit for a hinge and the force limit for a slider.
        hinge.GetMotorSettings().SetTorqueLimit(on ? maxForce : 0.0f);
        hinge.SetTargetAngularVelocity(targetSpeed);   // rad/s, Jolt's own unit
        hinge.SetMotorState(on ? JPH::EMotorState::Velocity : JPH::EMotorState::Off);
        return true;
    }
    case JPH::EConstraintSubType::Slider:
    {
        auto& slider = static_cast<JPH::SliderConstraint&>(constraint);
        slider.GetMotorSettings().SetForceLimit(on ? maxForce : 0.0f);
        slider.SetTargetVelocity(targetSpeed);         // m/s
        slider.SetMotorState(on ? JPH::EMotorState::Velocity : JPH::EMotorState::Off);
        return true;
    }
    default:
        return false;
    }
}

// How hard the joint is pulling, in newtons, over a step of `dt`.
//
// The solver accumulates an IMPULSE per step (newton-seconds), so the force is
// that over the step length — which is what an author types into a break force
// and what the same number means for a body's weight. Each constraint type
// spells its accumulator differently and none of them share a base class member
// for it, hence the switch; the ROTATION lambdas are deliberately left out, so
// what breaks a joint is the pull on it and not the twist.
float jointForceMagnitude(const JPH::TwoBodyConstraint& constraint, float dt)
{
    if (dt <= 0.0f)
        return 0.0f;
    float impulse = 0.0f;
    switch (constraint.GetSubType())
    {
    case JPH::EConstraintSubType::Fixed:
        impulse = static_cast<const JPH::FixedConstraint&>(constraint)
                      .GetTotalLambdaPosition().Length();
        break;
    case JPH::EConstraintSubType::Point:
        impulse = static_cast<const JPH::PointConstraint&>(constraint)
                      .GetTotalLambdaPosition().Length();
        break;
    case JPH::EConstraintSubType::Hinge:
        impulse = static_cast<const JPH::HingeConstraint&>(constraint)
                      .GetTotalLambdaPosition().Length();
        break;
    case JPH::EConstraintSubType::Slider:
        // Two components, because a slider only constrains the two directions it
        // does NOT travel along.
        impulse = static_cast<const JPH::SliderConstraint&>(constraint)
                      .GetTotalLambdaPosition().Length();
        break;
    case JPH::EConstraintSubType::Distance:
        // One number, and a SIGNED one: a rope pulls at one end of its range and
        // pushes at the other, and both count against the same limit.
        impulse = std::abs(static_cast<const JPH::DistanceConstraint&>(constraint)
                               .GetTotalLambdaPosition());
        break;
    default:
        return 0.0f;
    }
    return impulse / dt;
}

} // namespace

bool PhysicsWorld::buildJointFor(HorizonWorld& world, uint32_t entityId)
{
    auto&        reg    = world.registry();
    const Entity entity = static_cast<Entity>(entityId);
    if (!reg.valid(entity))
        return false;

    const auto* jc = reg.try_get<JointComponent>(entity);
    if (!jc)
        return false;

    // A hard refusal drops the entry: retrying it every spawn for the rest of
    // the session would log the same complaint forever. A "not ready yet" leaves
    // it queued and stays silent — that is the normal state halfway through
    // building a chain.
    const auto refuse = [&](const char* why) {
        HE_LOG_ERROR(Physics, "Entity %u: joint not built — %s", entityId, why);
        m_impl->unqueueJoint(entityId);
        return false;
    };

    if (jc->target == HE::UUID{})
        return refuse("it names no other entity");

    const Entity targetEntity = world.findByEntityId(jc->target);
    if (targetEntity == entt::null)
        return false;   // not spawned yet — the pending list is for exactly this
    const uint32_t targetId = static_cast<uint32_t>(targetEntity);
    if (targetId == entityId)
        return refuse("it names itself");

    const auto itA = m_impl->entityToBody.find(entityId);
    const auto itB = m_impl->entityToBody.find(targetId);
    if (itA == m_impl->entityToBody.end() || itB == m_impl->entityToBody.end())
    {
        // Both entities are here and one of them has no BODY. That is a
        // different thing from "not spawned yet" and it is worth saying out
        // loud, because the usual cause is a Character Controller on the other
        // end: a CharacterVirtual is not a body and cannot be jointed to. Still
        // a soft failure — a body can arrive later — so it stays queued and the
        // give-up message has the last word.
        HE_LOG_WARN(Physics, "Entity %u: joint waiting — entity %u has no rigid body "
                             "(a Character Controller is not one)",
                    entityId, itA == m_impl->entityToBody.end() ? entityId : targetId);
        return false;
    }

    // Not to a body the region hold has out of the broad phase (see applyRegionHold):
    // it waits, as a joint waits for a partner that is away, and the hold's end builds it.
    if (m_impl->heldBodies.count(entityId) || m_impl->heldBodies.count(targetId))
    {
        m_impl->queuePatientJoint(entityId);
        return false;
    }

    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    const JPH::EMotionType motionA = bodyInterface.GetMotionType(itA->second);
    const JPH::EMotionType motionB = bodyInterface.GetMotionType(itB->second);
    if (motionA == JPH::EMotionType::Static && motionB == JPH::EMotionType::Static)
        return refuse("both bodies are Static, so nothing could ever move");

    // The anchors are LOCAL and the axis is a LOCAL direction; Jolt is told about
    // them in world space. The walk goes through the parent chain here and now,
    // never through TransformComponent::worldMatrix — a joint built the frame an
    // entity spawned would read the identity out of that field and anchor the
    // whole chain at the origin, where it would not crash but would slowly pull
    // everything to (0, 0, 0).
    const glm::mat4  matA  = HE::worldMatrixOf(world, entity);
    const glm::mat4  matB  = HE::worldMatrixOf(world, targetEntity);
    const glm::vec3  worldAnchorA = glm::vec3(matA * glm::vec4(jc->anchorA, 1.0f));
    const glm::vec3  worldAnchorB = glm::vec3(matB * glm::vec4(jc->anchorB, 1.0f));

    // The axis is a DIRECTION, so it takes the rotation and not the translation.
    glm::vec3 worldAxis{ 0.0f };
    const bool needsAxis = jc->type == JointType::Hinge || jc->type == JointType::Slider;
    if (needsAxis)
    {
        if (glm::length(jc->axis) < 1.0e-5f)
            return refuse("its axis has no length, so there is no direction to hinge or slide on");
        worldAxis = glm::normalize(decomposeWorld(matA).rotation * glm::normalize(jc->axis));
        // NEGATED for Jolt, and this one sign is the whole authoring convention.
        //
        // Jolt measures a hinge's angle and a slider's travel as body2 moving
        // along the axis relative to body1 — and body1 here is THIS entity, the
        // one that owns the component. Handed the axis as authored, a positive
        // limit and a positive motor speed would move the OTHER entity along it,
        // which reads backwards for the case the whole component is shaped
        // around: the door owns the joint and the frame is the target, so "open
        // to 90°" has to mean the door swings, not the building.
        //
        // Flipping the axis flips both at once, which is why it happens here and
        // not at the two places that consume it: the limits and the motor share
        // Jolt's convention, and negating one of them alone would leave a motor
        // driving away from the limit it was given.
        worldAxis = -worldAxis;
    }

    // Limits arrive in DEGREES for an angle and metres for a distance, and
    // min >= max is the authored way of saying "no limit". Jolt additionally
    // requires the range to contain zero — the pose the joint is built in is
    // position zero — and asserts in a debug build if it does not. Widening is
    // the friendlier answer than refusing: "the door opens from 10° to 90°"
    // means a door that opens 90°, and saying so is more use than dropping the
    // joint.
    const bool  limited = jc->minLimit < jc->maxLimit;
    float       loLimit = jc->minLimit;
    float       hiLimit = jc->maxLimit;
    if (limited && (loLimit > 0.0f || hiLimit < 0.0f))
    {
        HE_LOG_WARN(Physics, "Entity %u: joint limits %.2f..%.2f do not contain 0, which is the "
                             "pose the joint is built in — widened to %.2f..%.2f",
                    entityId, loLimit, hiLimit,
                    std::min(loLimit, 0.0f), std::max(hiLimit, 0.0f));
        loLimit = std::min(loLimit, 0.0f);
        hiLimit = std::max(hiLimit, 0.0f);
    }

    // Built on the stack and handed to Create() below; Jolt copies what it needs.
    JPH::FixedConstraintSettings    fixedSettings;
    JPH::PointConstraintSettings    pointSettings;
    JPH::HingeConstraintSettings    hingeSettings;
    JPH::SliderConstraintSettings   sliderSettings;
    JPH::DistanceConstraintSettings distanceSettings;
    JPH::TwoBodyConstraintSettings* settings = nullptr;

    switch (jc->type)
    {
    case JointType::Fixed:
        // No anchors: a weld keeps the relative pose the two bodies are ALREADY
        // in, which is what an author who broke one object into pieces means.
        fixedSettings.mSpace           = JPH::EConstraintSpace::WorldSpace;
        fixedSettings.mAutoDetectPoint = true;
        settings = &fixedSettings;
        break;

    case JointType::Point:
        // ONE shared pivot, from anchorA. Two separate points would tell Jolt to
        // make them coincide, and the first step would snap the two bodies
        // together — the classic way an authored joint destroys a scene.
        pointSettings.mSpace  = JPH::EConstraintSpace::WorldSpace;
        pointSettings.mPoint1 = pointSettings.mPoint2 = toJolt(worldAnchorA);
        settings = &pointSettings;
        break;

    case JointType::Hinge:
    {
        const glm::vec3 normal = anyPerpendicular(worldAxis);
        hingeSettings.mSpace       = JPH::EConstraintSpace::WorldSpace;
        hingeSettings.mPoint1      = hingeSettings.mPoint2      = toJolt(worldAnchorA);
        hingeSettings.mHingeAxis1  = hingeSettings.mHingeAxis2  = toJolt(worldAxis);
        hingeSettings.mNormalAxis1 = hingeSettings.mNormalAxis2 = toJolt(normal);
        // Jolt wants radians and takes min from [-pi, 0], max from [0, pi].
        hingeSettings.mLimitsMin = limited
            ? std::max(glm::radians(loLimit), -JPH::JPH_PI) : -JPH::JPH_PI;
        hingeSettings.mLimitsMax = limited
            ? std::min(glm::radians(hiLimit),  JPH::JPH_PI) :  JPH::JPH_PI;
        settings = &hingeSettings;
        break;
    }

    case JointType::Slider:
        // mAutoDetectPoint, like Fixed: the pose the drawer was authored in is
        // travel zero, so the limits an author types are measured from where the
        // thing already sits.
        sliderSettings.mSpace           = JPH::EConstraintSpace::WorldSpace;
        sliderSettings.mAutoDetectPoint = true;
        sliderSettings.SetSliderAxis(toJolt(worldAxis));
        sliderSettings.mLimitsMin = limited ? loLimit : -FLT_MAX;
        sliderSettings.mLimitsMax = limited ? hiLimit :  FLT_MAX;
        settings = &sliderSettings;
        break;

    case JointType::Distance:
        // The one type that reads BOTH anchors, because a rope really does run
        // from a point on one thing to a point on another.
        distanceSettings.mSpace  = JPH::EConstraintSpace::WorldSpace;
        distanceSettings.mPoint1 = toJolt(worldAnchorA);
        distanceSettings.mPoint2 = toJolt(worldAnchorB);
        // Negative means "whatever they are apart right now", which is the taut
        // rope an author placed by hand. A distance cannot be negative, so the
        // widening above is undone here for the lower end.
        distanceSettings.mMinDistance = limited ? std::max(loLimit, 0.0f) : -1.0f;
        distanceSettings.mMaxDistance = limited ? std::max(hiLimit, 0.0f) : -1.0f;
        settings = &distanceSettings;
        break;

    default:
        return refuse("its type is not one this engine builds");
    }

    // Create() needs the Body objects themselves, not their ids. Both are locked
    // at once rather than one after the other: two single locks taken in the
    // order the map happens to hand them out is the shape of a deadlock, and
    // BodyLockMultiWrite sorts them for exactly that reason.
    JPH::Ref<JPH::TwoBodyConstraint> constraint;
    {
        const JPH::BodyID ids[2] = { itA->second, itB->second };
        JPH::BodyLockMultiWrite lock(m_impl->physicsSystem.GetBodyLockInterface(), ids, 2);
        JPH::Body* bodyA = lock.GetBody(0);
        JPH::Body* bodyB = lock.GetBody(1);
        if (!bodyA || !bodyB)
            return false;
        constraint = settings->Create(*bodyA, *bodyB);
    }
    if (constraint == nullptr)
        return refuse("Jolt refused to create the constraint");

    m_impl->physicsSystem.AddConstraint(constraint);
    m_impl->joints[entityId] =
        Impl::JointRecord{ constraint, targetId, itA->second, itB->second };
    m_impl->unqueueJoint(entityId);

    // Both of these come from the COMPONENT and are re-applied on every build,
    // which is what makes them survive a scene load and a rebuild of either
    // body. A motor started from a script and then forgotten here would stop the
    // first time the entity's collider changed.
    if (jc->motorMaxForce != 0.0f || jc->motorTarget != 0.0f)
    {
        if (!applyJointMotor(*constraint, jc->motorTarget, jc->motorMaxForce))
            HE_LOG_WARN(Physics, "Entity %u: a %s joint has no motor to drive — only a Hinge "
                                 "or a Slider does, and the motor fields are ignored here",
                        entityId, jc->type == JointType::Fixed    ? "Fixed"
                                : jc->type == JointType::Point    ? "Point"
                                                                  : "Distance");
    }
    m_impl->setJointedPairCollides(itA->second, itB->second, jc->collideConnected);

    // A settled crate does not feel a rope that was tied to it while it slept:
    // Jolt only solves constraints between active bodies. (Not a held one: it is
    // outside the broad phase and is woken by the hold's end.)
    if (motionA != JPH::EMotionType::Static && !m_impl->heldBodies.count(entityId))
        bodyInterface.ActivateBody(itA->second);
    if (motionB != JPH::EMotionType::Static && !m_impl->heldBodies.count(targetId))
        bodyInterface.ActivateBody(itB->second);
    return true;
}

void PhysicsWorld::destroyJointsInvolving(uint32_t entityId, JointFate fate)
{
    if (fate == JointFate::Drop)
        m_impl->unqueueJoint(entityId);
    if (m_impl->joints.empty())
        return;

    // Both sides, not just the one this entity authored. A chain whose MIDDLE
    // link dies has a joint pointing at it from the link behind, and a Jolt
    // constraint holds raw Body pointers — leaving that one in place is a read
    // of freed memory on the next step, with no assertion anywhere to catch it.
    std::vector<uint32_t> owners;
    for (const auto& [owner, record] : m_impl->joints)
        if (owner == entityId || record.partner == entityId)
            owners.push_back(owner);

    for (const uint32_t owner : owners)
    {
        const auto it = m_impl->joints.find(owner);
        if (it == m_impl->joints.end())
            continue;
        m_impl->detachJoint(it->second);
        m_impl->joints.erase(it);
        // A REBUILD wants the joint back — addEntity tears the old body down and
        // puts a new one up, and the chain it was part of has to survive that.
        // Every owner, including this entity's own joint: it is a rebuild for
        // that one too. A permanent removal instead lets the entries fall off
        // the list on their own, which is where the give-up message comes from.
        //
        // A WAIT is a rebuild that is not due yet: the entity belongs to a streamed
        // cell and comes back with it. Every owner is queued as one that waits, the
        // surviving ones above all (a door of the base, hinged to a frame in the
        // cell); the ones that were in the cell die with it, and the next retry
        // drops their entries because the entity is gone.
        if (fate == JointFate::Rebuild)
            m_impl->queueJoint(owner);
        else if (fate == JointFate::Wait)
            m_impl->queuePatientJoint(owner);
    }
}

void PhysicsWorld::resolvePendingJoints(HorizonWorld& world)
{
    if (m_impl->pendingJoints.empty())
        return;

    // A snapshot, because buildJointFor removes its own entry on success and on
    // a refusal — both of which would invalidate an iterator over the list.
    struct Waiting { uint32_t id; bool patient; };
    std::vector<Waiting> ids;
    ids.reserve(m_impl->pendingJoints.size());
    for (const auto& p : m_impl->pendingJoints)
        ids.push_back({ p.entityId, p.patient });

    bool progress = false;
    for (const auto& [id, patient] : ids)
    {
        const Entity entity = static_cast<Entity>(id);
        if (!world.registry().valid(entity) || !world.registry().all_of<JointComponent>(entity))
        {
            m_impl->unqueueJoint(id);   // nothing left to build — not a failure
            continue;
        }
        if (patient)
        {
            // The partner of a joint that waits for a cell is not late, it is
            // away; asking buildJointFor about it every pass would only repeat its
            // complaint about a body that is not there. Look first, in silence.
            const auto& jc = world.registry().get<JointComponent>(entity);
            if (jc.target != HE::UUID{})
            {
                const Entity partner = world.findByEntityId(jc.target);
                if (partner == entt::null
                    || !m_impl->entityToBody.count(id)
                    || !m_impl->entityToBody.count(static_cast<uint32_t>(partner))
                    || m_impl->heldBodies.count(id)
                    || m_impl->heldBodies.count(static_cast<uint32_t>(partner)))
                    continue;
            }
        }
        if (buildJointFor(world, id))
            progress = true;
    }

    // A chain resolves one link per pass, so the entries at the far end are
    // patient rather than broken: a pass that built ANYTHING forgives all of
    // them. Only a pass in which nothing moved counts against the survivors —
    // the ones that are not waiting for a cell, that is: those are not counted.
    for (auto& p : m_impl->pendingJoints)
        if (!p.patient)
            p.attempts = progress ? 0 : p.attempts + 1;

    const auto giveUp = [this](const Impl::PendingJoint& p) {
        if (p.patient || p.attempts < Impl::kMaxJointAttempts)
            return false;
        // Said once, at the point it stops being tried. Anything else would
        // either repeat every spawn or say nothing at all, and "my joint does
        // not exist and nothing mentioned it" is the expensive kind of silence.
        // Deliberately naming BOTH ways an entry gets stuck. The first draft
        // said only "has no rigid body", which is a lie for the other one — the
        // partner was destroyed and the entity it names is gone — and this tree
        // treats a log that misleads as worse than no log at all.
        HE_LOG_WARN(Physics, "Entity %u: its joint was never built — the entity it names either "
                             "never gained a rigid body (a Character Controller is not one) or "
                             "no longer exists. Giving up on it.",
                    p.entityId);
        return true;
    };
    m_impl->pendingJoints.erase(
        std::remove_if(m_impl->pendingJoints.begin(), m_impl->pendingJoints.end(), giveUp),
        m_impl->pendingJoints.end());
}

void PhysicsWorld::initialize(HorizonWorld& world)
{
    clear();

    m_impl->world = &world;
    auto& reg     = world.registry();

    // Every view is collected BEFORE anything is built. The builders reach for
    // components a scene may not have any storage for yet, and creating a pool
    // is exactly what invalidates a view that is being iterated.
    //
    // An entity that is switched off (the Details panel's Active box, its own
    // or an ancestor's) gets no body: off means it is not in the game, and a
    // collider standing where nothing is drawn is the invisible wall nobody
    // meant. Only here, at the start — addEntity is a runtime request and does
    // what it is asked.
    const HE::ActiveFilter active(reg);
    const auto collect = [&active](auto view) {
        std::vector<uint32_t> ids;
        for (auto entity : view)
            if (!active.off(entity))
                ids.push_back(static_cast<uint32_t>(entity));
        return ids;
    };

    const std::vector<uint32_t> bodies =
        collect(reg.view<TransformComponent, RigidBodyComponent>());
    const std::vector<uint32_t> characters =
        collect(reg.view<TransformComponent, CharacterControllerComponent>());
    const std::vector<uint32_t> jointed = collect(reg.view<JointComponent>());

    // Cutting triangle meshes into Jolt's trees is nearly all of this function's time (0.7 s
    // for 144 bodies), and no shape needs another: ahead, on several threads. The bodies are
    // made below in the same order as ever. The loads stay here, a ContentManager takes them
    // from one thread only; on the workers the meshes are only read.
    struct Cut { uint32_t entityId; glm::vec3 scale; ColliderBuild build; };
    std::vector<Cut> cuts;
    for (uint32_t entityId : bodies)
    {
        const Entity entity = static_cast<Entity>(entityId);
        const auto*  col    = reg.try_get<ColliderComponent>(entity);
        if (col && (col->shape == ColliderShape::Mesh || col->shape == ColliderShape::ConvexHull) &&
            colliderSourceMesh(reg, entity, m_impl->content))
            cuts.push_back({ entityId, worldPoseOf(world, entity).scale, {} });
    }
    parallel_for(cuts.size(),[&](std::size_t i) {
        cuts[i].build = buildColliderShape(reg, static_cast<Entity>(cuts[i].entityId), cuts[i].scale, m_impl->content);
    }, "Collider shapes", 1);
    for (Cut& c : cuts)
        m_impl->shapesAhead.emplace(c.entityId, std::move(c.build));

    for (uint32_t entityId : bodies)
        buildBodyFor(world, entityId);
    m_impl->shapesAhead.clear();
    for (uint32_t entityId : characters)
        buildCharacterFor(world, entityId);

    // PHASE TWO, and it has to be a second pass: a joint needs both bodies to
    // exist, and the order entt hands entities out guarantees nothing about
    // which of the two comes first. Half a chain would build and the other half
    // would not, differently on every run.
    //
    // Nothing goes on the pending list here (but for the one case below). Every
    // body a scene HAS was built in phase one, so a joint that cannot be built now
    // names something that has no body at all — buildJointFor says so and drops
    // it, rather than leaving an entry that would resolve on the first unrelated
    // spawn.
    std::size_t builtJoints = 0;
    for (uint32_t entityId : jointed)
        if (buildJointFor(world, entityId))
            ++builtJoints;

    // The one case that does go on the list: a partner that is not in the world at
    // all. With streamed cells that is no mistake, the partner may be in a cell
    // that has not been loaded yet, and the joint has to be there when it is. (A
    // partner that exists and has no body is the other thing, said and dropped
    // above; so is every refusal.) These wait for the partner as long as it takes.
    for (uint32_t entityId : jointed)
    {
        if (m_impl->joints.count(entityId))
            continue;
        const auto* jc = reg.try_get<JointComponent>(static_cast<Entity>(entityId));
        if (jc && jc->target != HE::UUID{} && world.findByEntityId(jc->target) == entt::null)
            m_impl->queuePatientJoint(entityId);
    }

    m_impl->physicsSystem.OptimizeBroadPhase();
    m_impl->initialized = true;

    HE_LOG_INFO(Physics, "Physics world initialised: %zu rigid body/-ies, "
                         "%zu character controller(s), %zu joint(s)",
                m_impl->entityToBody.size(), m_impl->entityToCharacter.size(), builtJoints);
    if (m_impl->entityToBody.size() > Impl::kMaxBodies * 9 / 10)
        HE_LOG_WARN(Physics, "Body count %zu is close to the hard limit of %u",
                    m_impl->entityToBody.size(), Impl::kMaxBodies);
}

// ─── Runtime composition ──────────────────────────────────────────────────────

bool PhysicsWorld::addEntity(HorizonWorld& world, uint32_t entityId)
{
    BodyWorkCharge bodyCharge(m_impl.get());
    if (!m_impl)
        return false;

    m_impl->world       = &world;
    auto&        reg    = world.registry();
    const Entity entity = static_cast<Entity>(entityId);
    if (!reg.valid(entity))
        return false;

    // Idempotent means REPLACE, and replace means tear the old one down first.
    // Overwriting the map entry alone would leave the previous Jolt body in the
    // world forever — invisible, blocking, and answering every raycast with this
    // same entity id.
    //
    // The one place that asks for the joints BACK, and the reason removeEntity
    // is not called here: a new body is going up in the same breath, so the
    // chain this entity was part of has to survive the swap. resolvePendingJoints
    // below rebuilds them.
    removeEntityImpl(entityId, JointFate::Rebuild);

    bool built = buildBodyFor(world, entityId);
    built      = buildCharacterFor(world, entityId) || built;

    // A new body may be the missing half of somebody else's joint — the second
    // link of a chain, the wall a grapple was already fired at. It may equally
    // be the REBUILT half of one: removeEntity above tore the old body down and
    // put every joint that named it back on the list. Both cases are the same
    // pass, and so is the entity's OWN joint, which nothing else would have put
    // on the list the first time it is spawned.
    if (built)
    {
        if (reg.all_of<JointComponent>(entity))
            m_impl->queueJoint(entityId);
        resolvePendingJoints(world);
    }

    // Deliberately no OptimizeBroadPhase() here: it rebuilds the entire broad
    // phase tree, and Jolt inserts single bodies incrementally on purpose. Doing
    // it per spawn would make firing a weapon cost a full scene rebuild.

    if (built && !m_impl->initialized)
        HE_LOG_THROTTLE(Physics, Warning, 5.0,
                        "Entity %u was given a physics body before the world was initialised — "
                        "it will not simulate, and initialize() discards it", entityId);
    return built;
}

int PhysicsWorld::addEntities(HorizonWorld& world, const std::vector<uint32_t>& entityIds)
{
    BodyWorkCharge bodyCharge(m_impl.get());
    if (!m_impl || entityIds.empty())
        return 0;

    m_impl->world = &world;
    auto& reg     = world.registry();

    // Phase one: every body is CREATED (it owns its slot in Jolt's body table and
    // is in entityToBody), none is in the broad phase yet. Everything that does
    // not depend on the other entities of the charge happens here, in order, with
    // the same builders addEntity uses.
    BodyBatch batch;
    batch.ids.reserve(entityIds.size());
    std::unordered_set<uint32_t> seen;
    seen.reserve(entityIds.size());
    int built = 0;
    for (const uint32_t entityId : entityIds)
    {
        const Entity entity = static_cast<Entity>(entityId);
        if (!reg.valid(entity) || !seen.insert(entityId).second)
            continue;

        // Replace-if-present, as addEntity. The teardown is only run when there is
        // something to tear down: a charge of fresh entities (the normal case, a
        // slice of a cell) would otherwise pay a walk over every joint in the
        // world per entity, to find that none names a body that does not exist.
        if (hasPhysics(entityId))
            removeEntityImpl(entityId, JointFate::Rebuild);

        bool one = buildBodyFor(world, entityId, &batch);
        one      = buildCharacterFor(world, entityId) || one;
        if (!one)
            continue;
        ++built;
        if (reg.all_of<JointComponent>(entity))
            m_impl->queueJoint(entityId);
    }

    // Phase two: the bodies go into the broad phase together. Jolt sorts them by
    // layer and builds one subtree per layer to merge into the live one, which is
    // what the single adds of addEntity cannot do, and activates the moving ones
    // (a static body is not activated, whatever the mode says).
    if (!batch.ids.empty())
    {
        auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
        const int count = static_cast<int>(batch.ids.size());
        const JPH::BodyInterface::AddState state =
            bodyInterface.AddBodiesPrepare(batch.ids.data(), count);
        bodyInterface.AddBodiesFinalize(batch.ids.data(), count, state, JPH::EActivation::Activate);
    }

    // Phase three, ONCE for the charge: a body of the charge may be the missing
    // half of a joint of the base or of another entity of the charge (they are all
    // in now), and the entries that wait for a cell are looked at.
    if (built > 0)
    {
        resolvePendingJoints(world);
        if (!m_impl->initialized)
            HE_LOG_THROTTLE(Physics, Warning, 5.0,
                            "%d entities were given physics bodies before the world was initialised — "
                            "they will not simulate, and initialize() discards them", built);
    }
    return built;
}

std::size_t PhysicsWorld::bodyCount() const
{
    return m_impl ? m_impl->entityToBody.size() + m_impl->groundFields.size() : 0;
}

int PhysicsWorld::addEntityTree(HorizonWorld& world, uint32_t rootEntityId)
{
    if (!m_impl)
        return 0;

    auto&        reg  = world.registry();
    const Entity root = static_cast<Entity>(rootEntityId);
    if (!reg.valid(root))
        return 0;

    // A spawn is a subtree, not an entity: a PlayerCharacter prefab brings child
    // entities, and their colliders are as much part of "the thing that was
    // spawned" as the root's.
    int built = 0;
    std::vector<Entity> pending{ root };
    while (!pending.empty())
    {
        const Entity current = pending.back();
        pending.pop_back();
        if (!reg.valid(current))
            continue;
        if (addEntity(world, static_cast<uint32_t>(current)))
            ++built;
        if (const auto* hierarchy = reg.try_get<HierarchyComponent>(current))
            for (Entity child : hierarchy->children)
                pending.push_back(child);
    }
    return built;
}

void PhysicsWorld::removeEntity(uint32_t entityId)
{
    // Every caller of the PUBLIC entry point means it permanently: removeEntityTree,
    // the two reaps in step(), the zone unloads in both applications, entity.destroy
    // from a script. None of them is going to put the body back, so a joint aimed at
    // this entity must not go on the pending list waiting for one.
    removeEntityImpl(entityId, JointFate::Drop);
}

void PhysicsWorld::removeEntityImpl(uint32_t entityId, JointFate fate)
{
    BodyWorkCharge bodyCharge(m_impl.get());
    if (!m_impl)
        return;
    destroyBodyFor(entityId, fate);
    // A CharacterVirtual has no Jolt body of its own (mInnerBodyShape is never
    // set), so it appears in no raycast, overlap or contact — erasing the owning
    // pointer IS its complete removal.
    m_impl->entityToCharacter.erase(entityId);
    m_impl->characterLayer.erase(entityId);
    m_impl->heldCharacters.erase(entityId);
    m_impl->characterOwed.erase(entityId);
    // What the water remembers of a body goes with it (its body is gone: no permission
    // to give back).
    m_impl->waterOwed.erase(entityId);
    m_impl->waterTrack.erase(entityId);
    m_impl->waterNoSleep.erase(entityId);
    m_impl->waterTrailAt.erase(entityId);
    // …and so do the events that nobody has asked for yet: a script that polls later must
    // not be handed an entity that is gone (the same line pollCollisionExit draws).
    if (!m_impl->waterEvents.empty())
        m_impl->waterEvents.erase(
            std::remove_if(m_impl->waterEvents.begin(), m_impl->waterEvents.end(),
                           [entityId](const WaterEvent& e) { return e.entity == entityId; }),
            m_impl->waterEvents.end());
}

int PhysicsWorld::removeEntityTree(HorizonWorld& world, uint32_t rootEntityId, bool requeueJoints)
{
    BodyWorkCharge bodyCharge(m_impl.get());
    if (!m_impl)
        return 0;

    // The streamed cell's own removal keeps the joints it cut for the return of
    // the entity; every other one is permanent (see removeEntity).
    const JointFate fate = requeueJoints ? JointFate::Wait : JointFate::Drop;

    auto&        reg  = world.registry();
    const Entity root = static_cast<Entity>(rootEntityId);
    if (!reg.valid(root))
    {
        // The handle is already gone, so the hierarchy cannot be walked. Remove
        // what we can name and let step()'s reap collect the rest.
        const bool had = hasPhysics(rootEntityId);
        removeEntityImpl(rootEntityId, fate);
        return had ? 1 : 0;
    }

    int removed = 0;
    std::vector<Entity> pending{ root };
    while (!pending.empty())
    {
        const Entity current = pending.back();
        pending.pop_back();
        if (!reg.valid(current))
            continue;
        const uint32_t id = static_cast<uint32_t>(current);
        if (hasPhysics(id))
        {
            removeEntityImpl(id, fate);
            ++removed;
        }
        if (const auto* hierarchy = reg.try_get<HierarchyComponent>(current))
            for (Entity child : hierarchy->children)
                pending.push_back(child);
    }
    return removed;
}

bool PhysicsWorld::hasPhysics(uint32_t entityId) const
{
    if (!m_impl)
        return false;
    return m_impl->entityToBody.count(entityId) != 0 ||
           m_impl->entityToCharacter.count(entityId) != 0;
}

bool PhysicsWorld::hasCharacter(uint32_t entityId) const
{
    if (!m_impl)
        return false;
    return m_impl->entityToCharacter.count(entityId) != 0;
}

bool PhysicsWorld::addJoint(HorizonWorld& world, uint32_t entityA, uint32_t entityB,
                            const JointDesc& desc)
{
    if (!m_impl)
        return false;

    m_impl->world = &world;
    auto&        reg = world.registry();
    const Entity a   = static_cast<Entity>(entityA);
    const Entity b   = static_cast<Entity>(entityB);
    if (!reg.valid(a) || !reg.valid(b))
    {
        HE_LOG_ERROR(Physics, "addJoint(%u, %u): one of the two entities does not exist",
                     entityA, entityB);
        return false;
    }
    if (entityA == entityB)
    {
        HE_LOG_ERROR(Physics, "addJoint(%u, %u): an entity cannot be jointed to itself",
                     entityA, entityB);
        return false;
    }

    // The COMPONENT is written, and then the joint is built from it — never the
    // other way round. A constraint that lived only inside Jolt would be gone
    // the next time the scene was saved and loaded, so a grapple hooked up at
    // runtime would silently stop existing on a checkpoint reload.
    JointComponent jc;
    jc.type     = desc.type;
    jc.target   = world.entityId(b);
    jc.anchorA  = desc.anchorA;
    jc.anchorB  = desc.anchorB;
    jc.axis     = desc.axis;
    jc.minLimit = desc.minLimit;
    jc.maxLimit = desc.maxLimit;
    jc.motorTarget      = desc.motorTarget;
    jc.motorMaxForce    = desc.motorMaxForce;
    jc.breakForce       = desc.breakForce;
    jc.collideConnected = desc.collideConnected;
    if (jc.target == HE::UUID{})
    {
        // Every entity gets an identity in createEntity, so this is a world
        // built by some path that bypassed it rather than an ordinary miss.
        HE_LOG_ERROR(Physics, "addJoint(%u, %u): entity %u has no stable identity, so nothing "
                              "could name it in a saved scene", entityA, entityB, entityB);
        return false;
    }

    // Idempotent, like addEntity: an existing joint is torn down first, so this
    // call is also how a joint's type or limits are changed. Only this entity's
    // OWN joint — a joint some other entity aimed at this one is that entity's,
    // and jointing A to B has never been a reason to cut C loose from A.
    m_impl->destroyOwnJoint(entityA);
    reg.emplace_or_replace<JointComponent>(a, jc);

    if (buildJointFor(world, entityA))
        return true;

    // Authored but not built. Queue it only when it can still succeed — a
    // missing body is a partner that may yet spawn, while every other refusal
    // has already logged its reason and dropped the entry, and putting it back
    // would repeat that same complaint on the next unrelated spawn.
    if (!m_impl->entityToBody.count(entityA) || !m_impl->entityToBody.count(entityB))
        m_impl->queueJoint(entityA);
    return false;
}

bool PhysicsWorld::removeJoint(HorizonWorld& world, uint32_t entityA)
{
    if (!m_impl)
        return false;

    const Entity a = static_cast<Entity>(entityA);
    auto&        reg = world.registry();
    const bool   had = m_impl->joints.count(entityA) != 0 ||
                       (reg.valid(a) && reg.all_of<JointComponent>(a));

    m_impl->destroyOwnJoint(entityA);
    // The component goes too. Leaving it would make the joint reappear on the
    // next scene load, which is the same "two sources of truth" the write side
    // of addJoint exists to avoid.
    if (reg.valid(a))
        reg.remove<JointComponent>(a);
    return had;
}

bool PhysicsWorld::hasJoint(uint32_t entityA) const
{
    if (!m_impl)
        return false;
    return m_impl->joints.count(entityA) != 0;
}

// The three live edits below share a shape: find the component, write it,
// then reach for the constraint if there is one. THE COMPONENT FIRST, always —
// an entity whose joint is still on the pending list has no constraint to touch
// yet, and the write has to survive until it is built. That is also why none of
// them fail when only the constraint is missing.
namespace {

// The component of the joint this entity AUTHORED, or null with a log saying
// which of the two possible misses it was. Shared by the three setters so the
// message is one message rather than three that drift.
JointComponent* jointComponentFor(HorizonWorld& world, uint32_t entityA, const char* what)
{
    const Entity a = static_cast<Entity>(entityA);
    if (!world.registry().valid(a))
    {
        HE_LOG_ERROR(Physics, "%s(%u): the entity does not exist", what, entityA);
        return nullptr;
    }
    auto* jc = world.registry().try_get<JointComponent>(a);
    if (!jc)
        HE_LOG_ERROR(Physics, "%s(%u): the entity has no joint — only the entity that AUTHORED "
                              "a joint carries it, not the one it points at", what, entityA);
    return jc;
}

} // namespace

bool PhysicsWorld::setJointMotor(HorizonWorld& world, uint32_t entityA,
                                 float targetSpeed, float maxForce)
{
    if (!m_impl)
        return false;
    m_impl->world = &world;

    JointComponent* jc = jointComponentFor(world, entityA, "setJointMotor");
    if (!jc)
        return false;
    if (jc->type != JointType::Hinge && jc->type != JointType::Slider)
    {
        HE_LOG_ERROR(Physics, "setJointMotor(%u): only a Hinge or a Slider has a motor — this "
                              "joint has no single axis to drive along", entityA);
        return false;
    }

    jc->motorTarget   = targetSpeed;
    jc->motorMaxForce = maxForce;

    const auto it = m_impl->joints.find(entityA);
    if (it == m_impl->joints.end())
        return true;   // authored, not built yet — the build applies it

    applyJointMotor(*it->second.constraint, targetSpeed, maxForce);
    // A motor cannot spin a sleeping body: Jolt stops solving a constraint the
    // moment both its bodies are asleep, so a door told to open while nothing
    // was moving would simply stay shut.
    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    if (bodyInterface.GetMotionType(it->second.bodyA) != JPH::EMotionType::Static
        && !m_impl->heldBodies.count(entityA))
        bodyInterface.ActivateBody(it->second.bodyA);
    if (bodyInterface.GetMotionType(it->second.bodyB) != JPH::EMotionType::Static
        && !m_impl->heldBodies.count(it->second.partner))
        bodyInterface.ActivateBody(it->second.bodyB);
    return true;
}

bool PhysicsWorld::setJointBreakForce(HorizonWorld& world, uint32_t entityA, float breakForce)
{
    if (!m_impl)
        return false;
    m_impl->world = &world;

    JointComponent* jc = jointComponentFor(world, entityA, "setJointBreakForce");
    if (!jc)
        return false;
    // Nothing to push into Jolt: the limit is read straight off the component in
    // step(), so there is no cached copy that could disagree with this one.
    jc->breakForce = std::max(breakForce, 0.0f);
    return true;
}

bool PhysicsWorld::setJointCollideConnected(HorizonWorld& world, uint32_t entityA, bool collide)
{
    if (!m_impl)
        return false;
    m_impl->world = &world;

    JointComponent* jc = jointComponentFor(world, entityA, "setJointCollideConnected");
    if (!jc)
        return false;
    jc->collideConnected = collide;

    const auto it = m_impl->joints.find(entityA);
    if (it != m_impl->joints.end())
        m_impl->setJointedPairCollides(it->second.bodyA, it->second.bodyB, collide);
    return true;
}

std::vector<PhysicsWorld::CollisionEvent> PhysicsWorld::pollJointBroken()
{
    if (!m_impl)
        return {};
    std::vector<CollisionEvent> result;
    result.swap(m_impl->brokenJoints);
    return result;
}

void PhysicsWorld::breakOverloadedJoints(HorizonWorld& world, float dt)
{
    if (m_impl->joints.empty())
        return;

    auto& reg = world.registry();

    // Two passes, because breaking erases from the map being read. The first is
    // the only one that touches Jolt's solver state, and it has to run before
    // anything else in step() disturbs it.
    std::vector<uint32_t> broken;
    for (const auto& [owner, record] : m_impl->joints)
    {
        const Entity e = static_cast<Entity>(owner);
        if (!reg.valid(e))
            continue;   // the reap in step() has it — a destroyed joint is not a broken one
        const auto* jc = reg.try_get<JointComponent>(e);
        if (!jc || jc->breakForce <= 0.0f)
            continue;
        if (jointForceMagnitude(*record.constraint, dt) > jc->breakForce)
            broken.push_back(owner);
    }

    for (const uint32_t owner : broken)
    {
        const auto it = m_impl->joints.find(owner);
        if (it == m_impl->joints.end())
            continue;
        const uint32_t partner = it->second.partner;
        HE_LOG_INFO(Physics, "Entity %u: its joint to entity %u broke", owner, partner);
        m_impl->detachJoint(it->second);
        m_impl->joints.erase(it);
        m_impl->unqueueJoint(owner);
        // The COMPONENT goes too, and that is the whole difference between a
        // broken joint and a removed one. Left behind it would be rebuilt the
        // next time the entity's body was — a door back on its hinges because
        // its collider changed — and it would come back on the next scene load
        // as well. A broken joint is gone the way removeJoint means gone.
        const Entity e = static_cast<Entity>(owner);
        if (reg.valid(e))
            reg.remove<JointComponent>(e);
        // Nobody drains this queue on their own: CollisionSystem::dispatch has a
        // callback to hand a contact to and none to hand a broken joint to, so
        // the only consumers are pollers. A session whose scripts never ask
        // would grow it forever — bound it, dropping the OLDEST, because a
        // caller that finally asks wants the news, not the archive.
        if (m_impl->brokenJoints.size() >= kMaxBrokenJoints)
        {
            m_impl->brokenJoints.erase(m_impl->brokenJoints.begin());
            HE_LOG_THROTTLE(Physics, Warning, 10.0,
                            "%zu broken joints are waiting and nothing is calling "
                            "pollJointBroken — the oldest are being dropped.",
                            kMaxBrokenJoints);
        }
        m_impl->brokenJoints.push_back(CollisionEvent{ owner, partner });
    }
}

void PhysicsWorld::destroyBodyFor(uint32_t entityId, JointFate fate)
{
    // FIRST, before the body goes anywhere. A Jolt constraint keeps raw Body
    // pointers, so a constraint left behind by a destroyed body reads freed
    // memory on the next step — and unlike a dangling BodyID there is no
    // assertion anywhere that catches it.
    //
    // Whether the affected joints come BACK is the caller's to say, and it used
    // to be hardcoded to "yes": right for addEntity's documented idempotence,
    // which tears a body down in order to put a new one up, and wrong for every
    // permanent removal, where a surviving partner's joint was requeued to wait
    // for a body nobody was going to build. It stayed on the list, was retried
    // by every unrelated spawn after it, and gave up eight passes later with a
    // warning about a joint that had nothing wrong with it.
    destroyJointsInvolving(entityId, fate);

    const auto it = m_impl->entityToBody.find(entityId);
    if (it == m_impl->entityToBody.end())
        return;

    // Remove THEN destroy — Jolt's own order, and the one clear() has always used.
    // A body the region hold already took out of the broad phase is not in it to be
    // removed: Jolt's RemoveBody checks and does nothing, and DestroyBody is the
    // same for a body that was never in.
    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    bodyInterface.RemoveBody(it->second);
    bodyInterface.DestroyBody(it->second);
    m_impl->entityToBody.erase(it);
    m_impl->dynamicBodies.erase(entityId);
    m_impl->heldBodies.erase(entityId);
    m_impl->writeBackMemo.erase(entityId);

    // And forget its contacts. Jolt fires OnContactRemoved for a destroyed body's
    // cached contacts during the NEXT Update(); without this the listener would
    // resolve them from its cache and hand game code an exit event for an entity
    // that is already gone. clear() does the same thing for the whole world.
    m_impl->contactListener.purgeEntity(entityId);
}

size_t PhysicsWorld::shiftOrigin(const glm::vec3& shift)
{
    if (!m_impl) return 0;
    const JPH::Vec3 d(shift.x, shift.y, shift.z);
    // All bodies, not only entityToBody: terrain height fields are bodies too.
    JPH::BodyIDVector ids;
    m_impl->physicsSystem.GetBodies(ids);
    JPH::BodyInterface& bodies = m_impl->physicsSystem.GetBodyInterface();
    for (const JPH::BodyID& id : ids)
        bodies.SetPosition(id, bodies.GetPosition(id) - d, JPH::EActivation::DontActivate);
    for (auto& [entityId, character] : m_impl->entityToCharacter)
        character->SetPosition(character->GetPosition() - d);
    return ids.size() + m_impl->entityToCharacter.size();
}

bool PhysicsWorld::addGroundField(uint64_t key, const float* heights, uint32_t samples, const glm::vec3& corner,
                                  float stepX, float stepZ, uint32_t reportAs)
{
    if (!m_impl || !heights || samples < 3 || !(stepX > 0.0f) || !(stepZ > 0.0f)) return false;
    if (m_impl->groundFields.count(key)) return false;
    JPH::HeightFieldShapeSettings settings(heights, JPH::Vec3(0.0f, 0.0f, 0.0f), JPH::Vec3(stepX, 1.0f, stepZ), samples);
    settings.mBlockSize = 2;   // finest culling granularity Jolt allows, as for the single landscape
    const JPH::ShapeSettings::ShapeResult shape = settings.Create();
    if (shape.HasError())
    {
        HE_LOG_WARN(Physics, "Ground field %llu could not be built (%s)", static_cast<unsigned long long>(key), shape.GetError().c_str());
        return false;
    }
    JPH::BodyCreationSettings bcs(shape.Get(), JPH::RVec3(corner.x, corner.y, corner.z), JPH::Quat::sIdentity(), JPH::EMotionType::Static,
                                  HELayers::encode(HE::CollisionLayerConfig::kTerrain, false));
    bcs.mFriction = 0.5f;   // as the implicit landscape: RigidBodyComponent's default
    bcs.mUserData = static_cast<uint64_t>(reportAs);
    const JPH::BodyID id = m_impl->physicsSystem.GetBodyInterface().CreateAndAddBody(bcs, JPH::EActivation::DontActivate);
    if (id.IsInvalid())
    {
        HE_LOG_ERROR(Physics, "Ground field %llu: body creation failed, the %u-body limit is most likely exhausted",
                     static_cast<unsigned long long>(key), Impl::kMaxBodies);
        return false;
    }
    m_impl->groundFields.emplace(key, id);
    return true;
}

bool PhysicsWorld::removeGroundField(uint64_t key)
{
    if (!m_impl) return false;
    const auto it = m_impl->groundFields.find(key);
    if (it == m_impl->groundFields.end()) return false;
    JPH::BodyInterface& bodies = m_impl->physicsSystem.GetBodyInterface();
    bodies.RemoveBody(it->second);
    bodies.DestroyBody(it->second);
    m_impl->groundFields.erase(it);
    return true;
}

bool PhysicsWorld::hasGroundField(uint64_t key) const { return m_impl && m_impl->groundFields.count(key) != 0; }

size_t PhysicsWorld::groundFieldCount() const { return m_impl ? m_impl->groundFields.size() : 0; }

bool PhysicsWorld::setPosition(uint32_t entityId, const glm::vec3& position, bool resetVelocity)
{
    if (!m_impl)
        return false;

    // Position ONLY, and written straight rather than routed through
    // setTransform with a rotation read back from Jolt. A CharacterVirtual's
    // rotation is never written by anything — step() writes its position back
    // and the proxy takes its orientation from the TransformComponent — so
    // GetRotation() still answers with the spawn pose for the rest of the
    // session. Feeding that back would spin the player round to face their
    // starting direction on every respawn.
    const JPH::RVec3 pos(position.x, position.y, position.z);

    const auto characterIt = m_impl->entityToCharacter.find(entityId);
    const auto bodyIt      = m_impl->entityToBody.find(entityId);
    if (characterIt == m_impl->entityToCharacter.end() && bodyIt == m_impl->entityToBody.end())
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0,
                        "Physics.Body.teleport on entity %u did nothing: %s",
                        entityId, kNoPhysicsReason);
        return false;
    }

    if (characterIt != m_impl->entityToCharacter.end())
    {
        JPH::CharacterVirtual& character = *characterIt->second;
        character.SetPosition(pos);
        if (resetVelocity)
            character.SetLinearVelocity(JPH::Vec3::sZero());

        // See setTransform: without this the character keeps the ground contacts
        // of the place it left.
        CharacterFilters filters(m_impl->ovbpFilter, m_impl->ooFilter,
                                 m_impl->characterLayerOf(entityId), m_impl->world, entityId);
        character.RefreshContacts(filters.bp, filters.ol, filters.body, filters.shape,
                                  m_impl->tempAllocator);
    }

    // Both, when the entity has both: the character is what moves, the kinematic
    // body is what everything else collides with, and a proxy left behind is the
    // invisible copy of the player this class already had to fix once.
    if (bodyIt != m_impl->entityToBody.end())
    {
        auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
        bodyInterface.SetPosition(bodyIt->second, pos, JPH::EActivation::Activate);
        if (resetVelocity && bodyInterface.GetMotionType(bodyIt->second) != JPH::EMotionType::Static)
            bodyInterface.SetLinearAndAngularVelocity(bodyIt->second,
                                                      JPH::Vec3::sZero(), JPH::Vec3::sZero());
    }

    if (m_impl->world)
    {
        auto&        reg    = m_impl->world->registry();
        const Entity entity = static_cast<Entity>(entityId);
        if (reg.valid(entity))
        {
            if (auto* transform = reg.try_get<TransformComponent>(entity))
            {
                // `position` is a WORLD position — that is the only kind Jolt
                // took above — and TransformComponent stores a local one.
                // Assigning it raw would teleport a parented entity to the world
                // point PLUS its parent's offset, and every subsequent read of
                // its position would disagree with where physics put it.
                transform->position =
                    HE::localPositionForWorld(*m_impl->world, entity, position);
                transform->dirty = true;
            }
            if (auto* cc = reg.try_get<CharacterControllerComponent>(entity))
                settleTeleported(*cc, resetVelocity);
        }
    }

    moveChildBodies(entityId);
    return true;
}

bool PhysicsWorld::setTransform(uint32_t entityId, const glm::vec3& position,
                                const glm::quat& rotation, bool resetVelocity)
{
    if (!m_impl)
        return false;

    const JPH::RVec3 pos(position.x, position.y, position.z);
    const JPH::Quat  rot(rotation.x, rotation.y, rotation.z, rotation.w);

    const auto characterIt = m_impl->entityToCharacter.find(entityId);
    const auto bodyIt      = m_impl->entityToBody.find(entityId);
    if (characterIt == m_impl->entityToCharacter.end() && bodyIt == m_impl->entityToBody.end())
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0,
                        "teleporting entity %u did nothing: %s",
                        entityId, kNoPhysicsReason);
        return false;
    }

    // Turning is a teleport to the place it already stands at (transform.
    // setRotation comes through here), and then the ground under it is the same:
    // no new contacts, and the coyote credit stays. A millimetre of slack for a
    // parented character, whose world position is composed anew each time.
    bool moved = true;
    if (characterIt != m_impl->entityToCharacter.end())
    {
        JPH::CharacterVirtual& character = *characterIt->second;
        moved = JPH::Vec3(character.GetPosition() - pos).LengthSq() > 1.0e-6f;
        character.SetPosition(pos);
        character.SetRotation(rot);
        if (resetVelocity)
            character.SetLinearVelocity(JPH::Vec3::sZero());

        // Mandatory after moving a character: its contact list still describes
        // the floor it was standing on. Without this, IsSupported() and
        // GetGroundState() answer for the OLD place — a player teleported off a
        // ledge would keep reporting solid ground and never start falling.
        if (moved)
        {
            CharacterFilters filters(m_impl->ovbpFilter, m_impl->ooFilter,
                                     m_impl->characterLayerOf(entityId), m_impl->world, entityId);
            character.RefreshContacts(filters.bp, filters.ol, filters.body, filters.shape,
                                      m_impl->tempAllocator);
        }
    }

    if (bodyIt != m_impl->entityToBody.end())
    {
        auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
        // SetPositionAndRotation, never MoveKinematic. MoveKinematic is what
        // step() uses to DRAG a character's collision proxy along, i.e. a
        // movement over the step that collides with everything on the way — over
        // a teleport's distance it would shove the whole level about. Activate is
        // not optional either: a sleeping dynamic body would otherwise hang
        // motionless at its new position until something touched it.
        bodyInterface.SetPositionAndRotation(bodyIt->second, pos, rot, JPH::EActivation::Activate);
        if (resetVelocity && bodyInterface.GetMotionType(bodyIt->second) != JPH::EMotionType::Static)
            bodyInterface.SetLinearAndAngularVelocity(bodyIt->second,
                                                      JPH::Vec3::sZero(), JPH::Vec3::sZero());
    }

    // And the ECS side, in the same call. Between a teleport and the next step
    // sit the camera update and render extraction in the game, and the whole
    // script phase in the editor — leaving the transform behind would draw the
    // respawned player at the place they just died for a frame, and hand any
    // script that reads its position the old one.
    //
    // Through writeBackWorldPose, because the pair above is a WORLD pose (Jolt
    // takes nothing else) and the transform holds a local one.
    if (m_impl->world)
    {
        auto&        reg    = m_impl->world->registry();
        const Entity entity = static_cast<Entity>(entityId);
        if (reg.valid(entity))
        {
            if (auto* transform = reg.try_get<TransformComponent>(entity))
                writeBackWorldPose(*m_impl->world, entity, *transform, position, rotation);
            if (auto* cc = reg.try_get<CharacterControllerComponent>(entity); cc && (moved || resetVelocity))
                settleTeleported(*cc, resetVelocity);
        }
    }

    moveChildBodies(entityId);
    return true;
}

int PhysicsWorld::moveChildBodies(uint32_t entityId)
{
    if (!m_impl || !m_impl->world || m_impl->entityToBody.empty())
        return 0;
    HorizonWorld& world = *m_impl->world;
    auto&         reg   = world.registry();
    const Entity  root  = static_cast<Entity>(entityId);
    const auto*   top   = reg.valid(root) ? reg.try_get<HierarchyComponent>(root) : nullptr;
    if (!top || top->children.empty())
        return 0;

    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    int   moved         = 0;
    std::vector<Entity> pending(top->children);
    while (!pending.empty())
    {
        const Entity child = pending.back();
        pending.pop_back();
        // A character is moved by its controller and a dynamic body by the
        // solver. Both keep their place in the world while the parent moves, and
        // what hangs below them keeps it with them.
        if (!reg.valid(child) || reg.all_of<CharacterControllerComponent>(child))
            continue;
        // The component first: it is the cheaper of the two lookups, and most of
        // what hangs below a moving part (meshes, lights, particles) has none.
        if (reg.all_of<RigidBodyComponent>(child))
            if (const auto it = m_impl->entityToBody.find(static_cast<uint32_t>(child));
                it != m_impl->entityToBody.end())
            {
                const JPH::EMotionType motion = bodyInterface.GetMotionType(it->second);
                if (motion == JPH::EMotionType::Dynamic)
                    continue;
                const WorldPose  pose = worldPoseOf(world, child);
                const glm::quat& q    = pose.rotation;
                bodyInterface.SetPositionAndRotation(
                    it->second, JPH::RVec3(pose.position.x, pose.position.y, pose.position.z),
                    JPH::Quat(q.x, q.y, q.z, q.w),
                    motion == JPH::EMotionType::Static ? JPH::EActivation::DontActivate
                                                       : JPH::EActivation::Activate);
                ++moved;
            }
        if (const auto* h = reg.try_get<HierarchyComponent>(child))
            pending.insert(pending.end(), h->children.begin(), h->children.end());
    }
    return moved;
}

void PhysicsWorld::step(HorizonWorld& world, float dt)
{
    if (!m_impl->initialized || dt <= 0.0f)
        return;

    // A physics step that overruns this badly stalls the whole frame; throttled so
    // a permanently overloaded scene reports once a second, not 60 times.
    HE_LOG_SLOW_SCOPE(Physics, 8.0, "PhysicsWorld::step");

    m_impl->world = &world;

    // Before the simulation, not after: a body whose floor is gone must be out of
    // the broad phase when Update runs, or it falls for one step before anything
    // notices, and a body whose floor is back must be in it.
    applyRegionHold();

    // The water: buoyancy, drag and current for the bodies in it, as an impulse for
    // the step that is about to run. Here and nowhere else — this is the window in
    // which no Jolt worker is inside a body (Update() has not started) and every
    // writer is this thread. A scene with no water leaves it after one test.
    // The rings on the water age first, by this step's dt: the ones applyWater raises
    // next start at age 0, so the frame that follows draws them at their full size.
    m_impl->ripples.advance(dt);
    const double buoyancyMs = applyWater(world, dt);
    // The waves' clock moves on after the water has used it: a step's impulse is for
    // the surface as it stood at the start of that step.
    m_impl->simTime += static_cast<double>(dt);

    // One collision step per 1/60 s at most, which Jolt asks for: the default 60 Hz
    // (and anything from 45 Hz up) is still ONE, a 30 Hz project gets two. See
    // PhysicsTuning::collisionStepsFor for why it rounds.
    const int collisionSteps = HE::PhysicsTuning::collisionStepsFor(dt);
    const JPH::EPhysicsUpdateError updateErrors = m_impl->physicsSystem.Update(
        dt, collisionSteps, &m_impl->tempAllocator, &m_impl->jobSystem);

    // The value Update() hands back used to be dropped on the floor. A non-zero one
    // is Jolt telling us it ran out of room and LEFT CONTACTS OUT of this step (bodies
    // sink into each other, stacks lean), and it does so again in the next step.
    {
        StepStats& stats = m_impl->stats;
        ++stats.steps;
        stats.collisionSteps = collisionSteps;
        stats.lastErrors     = static_cast<uint32_t>(updateErrors);
        if (updateErrors != JPH::EPhysicsUpdateError::None)
        {
            ++stats.saturatedSteps;
            HE_LOG_THROTTLE(Physics, Warning, 5.0,
                            "Jolt dropped contacts in this step (%s%s%s): a collision cache is full. "
                            "%zu bodies; limits %u body pairs / %u contact constraints; "
                            "%llu of %llu steps so far. Raise HE::PhysicsLimits for a scene this dense.",
                            (stats.lastErrors & 1u) ? "manifold cache " : "",
                            (stats.lastErrors & 2u) ? "body-pair cache " : "",
                            (stats.lastErrors & 4u) ? "contact constraints " : "",
                            m_impl->entityToBody.size(),
                            m_impl->limits.maxBodyPairs, m_impl->limits.maxContactConstraints,
                            static_cast<unsigned long long>(stats.saturatedSteps),
                            static_cast<unsigned long long>(stats.steps));
        }
    }

    // Immediately after Update and before anything else: a constraint's
    // accumulated impulse describes the step that just ran, and the next call
    // into Jolt is free to reset it.
    breakOverloadedJoints(world, dt);

    auto& reg           = world.registry();
    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    // What the write-back reads of a body (motion type, position, rotation) goes
    // through Jolt's no-lock lookup, once per body instead of three locked calls.
    // Update() has returned, so no Jolt worker is inside a body, and everything
    // that writes one is a call on this thread; the answers are the ones the
    // locking BodyInterface would give, minus a mutex round trip per read
    // (Thema 178: those were a fifth of a 20 000-body step).
    const JPH::BodyLockInterfaceNoLock& bodyLookup = m_impl->physicsSystem.GetBodyLockInterfaceNoLock();

    // Snapshot the ids before touching anything. The write-back below runs game
    // code's contact handlers indirectly and may itself remove entries (the reap),
    // and either would rehash the map out from under a range-for. The body id is
    // kept with the entity: a body removed since the snapshot fails the lookup
    // below (Jolt checks the id's sequence number), which is the same "removed
    // since the snapshot was taken" answer a second find() gave.
    m_impl->stepBodies.clear();
    m_impl->stepBodies.reserve(m_impl->entityToBody.size());
    for (const auto& entry : m_impl->entityToBody)
        m_impl->stepBodies.emplace_back(entry.first, entry.second);

    for (const auto& [entityId, bodyId] : m_impl->stepBodies)
    {
        // The reap, and it has to come BEFORE the static-body skip: nothing
        // notifies this class when an entity is deleted, and a static body whose
        // entity is gone would otherwise never be looked at again — an invisible
        // wall for the rest of the session, answering raycasts with a dead id.
        Entity entity = static_cast<Entity>(entityId);
        if (!reg.valid(entity))
        {
            removeEntity(entityId);
            continue;
        }

        // Removed since the snapshot was taken (or never valid): nothing to read.
        const JPH::Body* body = bodyLookup.TryGetBody(bodyId);
        if (!body)
            continue;

        // Only write back non-static bodies
        if (body->GetMotionType() == JPH::EMotionType::Static)
            continue;

        // A held body did not move: its pose in Jolt is the one the transform was
        // given last, and writing it back would only repeat that.
        if (!m_impl->heldBodies.empty() && m_impl->heldBodies.count(entityId))
            continue;

        // An entity that also has a character controller belongs to the character
        // loop below — this one must not touch its transform at all.
        //
        // Both components on one entity is the NORMAL case, not an edge case:
        // EntityHost::defaultComponents gives every PlayerCharacter a character
        // controller AND a kinematic rigid body (the body is the collision proxy
        // other bodies see; the controller is what moves). Nothing ever pushes the
        // transform back INTO that body, so it still sits in its spawn pose — and
        // writing that pose out here every step is how a character ends up unable
        // to turn. Position survived only by accident, because the character loop
        // runs after this one and overwrites it; rotation is written nowhere else,
        // so it was silently pinned to the spawn value. That is why game code could
        // not rotate a player: scripts run BEFORE the step, so their write was gone
        // the same frame.
        if (reg.all_of<CharacterControllerComponent>(entity))
            continue;

        auto* transform = reg.try_get<TransformComponent>(entity);
        if (!transform)
            continue;

        // GetPosition, not GetCenterOfMassPosition: a body is CREATED at the
        // entity's world position, so that is the value this has to read back. The
        // two agree for a box, a sphere and a capsule — every shape that existed
        // when this was written — but a convex hull's centre of mass sits
        // wherever the geometry puts it, and reading that would shift the mesh
        // by the offset on the very first step and every step after.
        JPH::RVec3 pos = body->GetPosition();
        JPH::Quat  rot = body->GetRotation();

        // A body that goes non-finite (degenerate shape, absurd mass, a huge
        // impulse from a script) writes NaN into the transform, and from there
        // into the render matrices — where it shows up as "the mesh vanished"
        // with nothing in the log. Catch it at the source.
        if (!std::isfinite(static_cast<float>(pos.GetX())) ||
            !std::isfinite(static_cast<float>(pos.GetY())) ||
            !std::isfinite(static_cast<float>(pos.GetZ())))
        {
            HE_LOG_THROTTLE(Physics, Error, 5.0,
                            "Entity %u: physics body position is not finite — "
                            "transform write-back skipped", entityId);
            continue;
        }

        // WORLD pose out of Jolt, LOCAL pose into the transform. Without the
        // conversion a parented body gains its parent's offset every step and
        // visibly drifts away from the thing it is attached to — which is why
        // this is the other half of building in world space, not a follow-up.
        //
        // NOT COVERED: stepBodies is an unordered snapshot, so a dynamic body
        // whose PARENT is also dynamic may be converted against the parent's
        // pose from the previous frame. The error is bounded by one frame of the
        // parent's movement and cannot accumulate — every frame re-derives the
        // local pose from Jolt's world pose, which was never wrong. Sorting the
        // snapshot by hierarchy depth would fix it and cost every scene a sort
        // per step for a case (rigid bodies parented to rigid bodies) the engine
        // does not otherwise support.
        const glm::vec3 worldPos(static_cast<float>(pos.GetX()),
                                 static_cast<float>(pos.GetY()),
                                 static_cast<float>(pos.GetZ()));
        const glm::quat worldRot(rot.GetW(), rot.GetX(), rot.GetY(), rot.GetZ());

        // Top level, the ordinary case: the pose written is a function of the
        // Jolt pose alone (writeBackWorldPose's own test for "nothing above it").
        // A child's local pose also depends on where its parent is now, so it
        // always takes the full path. Only a body Jolt has put to rest is worth
        // the lookup: an active one has almost always moved, and a memo per
        // moving body cost 7% of a step with 3000 falling bodies.
        const auto*  h      = reg.try_get<HierarchyComponent>(entity);
        const Entity parent = h ? h->parent : entt::null;
        const bool   resting = !body->IsActive() &&
                               (parent == entt::null || parent == world.rootEntity() || !reg.valid(parent));
        if (resting)
        {
            const auto memo = m_impl->writeBackMemo.find(entityId);
            if (memo != m_impl->writeBackMemo.end() &&
                memo->second.worldPos == worldPos && memo->second.worldRot == worldRot &&
                transform->position == memo->second.position &&
                transform->rotation == memo->second.rotation)
                continue;   // the same values again, and a dirty flag for nothing (SCN-601)
        }

        writeBackWorldPose(world, entity, *transform, worldPos, worldRot);

        if (resting)
            m_impl->writeBackMemo[entityId] = { worldPos, worldRot, transform->position, transform->rotation };
    }

    // ── Character controller update ────────────────────────────────────────────
    JPH::CharacterVirtual::ExtendedUpdateSettings euSettings;

    m_impl->stepCharacters.clear();
    m_impl->stepCharacters.reserve(m_impl->entityToCharacter.size());
    for (const auto& entry : m_impl->entityToCharacter)
        m_impl->stepCharacters.push_back(entry.first);

    // The time budget (HE::PhysicsBudgetConfig). Scene queries and the body work of
    // streaming have been charging since the previous step; what is left is the
    // characters'. With no budget (0) none of this runs and every character is
    // stepped exactly as before.
    const auto msSince = [](BudgetClock::time_point from)
    {
        return std::chrono::duration<double, std::milli>(BudgetClock::now() - from).count();
    };
    const double budgetMs   = m_impl->budget.frameMs;
    const bool   budgeted   = budgetMs > 0.0;
    const double queriesMs  = static_cast<double>(m_impl->queryNs.exchange(0)) * 1.0e-6;
    const double bodiesMs   = static_cast<double>(m_impl->bodyNs.exchange(0)) * 1.0e-6;
    const uint32_t queryCount = m_impl->queryCount.exchange(0);
    // The water's time counts against the budget like any other work around Update():
    // what it took this step comes off the characters' share.
    const double chargedMs  = queriesMs + bodiesMs + buoyancyMs;
    const auto   charactersFrom = BudgetClock::now();
    uint32_t     stepped = 0, deferred = 0;

    if (budgeted)
    {
        // The ones that were put off go first, longest wait first (entity id breaks a
        // tie, so the order never depends on the hash map): every character is stepped
        // within ceil(characters / stepped per step) steps whatever the budget.
        auto& owedOf = m_impl->characterOwed;
        std::stable_sort(m_impl->stepCharacters.begin(), m_impl->stepCharacters.end(),
                         [&owedOf](uint32_t a, uint32_t b)
                         {
                             const auto ia = owedOf.find(a), ib = owedOf.find(b);
                             const float oa = ia != owedOf.end() ? ia->second : 0.0f;
                             const float ob = ib != owedOf.end() ? ib->second : 0.0f;
                             if (oa != ob) return oa > ob;
                             return oa > 0.0f && a < b;
                         });
    }

    for (const uint32_t entityId : m_impl->stepCharacters)
    {
        const auto characterIt = m_impl->entityToCharacter.find(entityId);
        if (characterIt == m_impl->entityToCharacter.end())
            continue;   // removed since the snapshot was taken
        JPH::CharacterVirtual* character = characterIt->second.get();

        Entity entity = static_cast<Entity>(entityId);
        if (!reg.valid(entity))
        {
            removeEntity(entityId);   // the reap again — see the body loop
            continue;
        }

        auto* cc        = reg.try_get<CharacterControllerComponent>(entity);
        auto* transform = reg.try_get<TransformComponent>(entity);
        if (!cc || !transform)
            continue;

        // The region hold, for a character: it has no Jolt body to take out of the
        // broad phase, so it is simply not stepped. No gravity, no movement, the
        // transform and the proxy body stay where they are — standing at the spot
        // where the floor will be, instead of falling through the place it is not
        // yet. (A spawn or a teleport into a cell that is still loading is the case.)
        // Not asked at all while the probe says nothing can be held and nothing is.
        if (m_impl->holdNeeded())
        {
            const JPH::RVec3 at = character->GetPosition();
            if (m_impl->holdTest(glm::vec3(static_cast<float>(at.GetX()),
                                           static_cast<float>(at.GetY()),
                                           static_cast<float>(at.GetZ()))))
            {
                m_impl->heldCharacters.insert(entityId);
                continue;
            }
            m_impl->heldCharacters.erase(entityId);
        }

        // Over the budget: this character waits, and is stepped later with the time it
        // missed (cdt below), so it covers the same distance and falls the same way,
        // only later. The first kGuaranteedCharacters are always stepped, so a budget
        // smaller than one ExtendedUpdate still makes progress and a small scene never
        // sees a deferral; the ones that waited longest are first in the next step
        // (sorted above). What a character may owe is
        // capped (PhysicsBudgetRules::kMaxOwedSteps): a crowd the budget can never
        // keep up with slows down instead of stepping with an enormous dt.
        float cdt = dt;
        if (budgeted)
        {
            float& owed = m_impl->characterOwed[entityId];
            if (stepped >= HE::PhysicsBudgetRules::kGuaranteedCharacters &&
                chargedMs + msSince(charactersFrom) >= budgetMs)
            {
                owed = HE::PhysicsBudgetRules::carryOwed(owed, dt);
                ++deferred;
                continue;
            }
            cdt  = HE::PhysicsBudgetRules::steppedDt(dt, owed);
            owed = 0.0f;
        }
        ++stepped;

        // Jolt never writes the vertical velocity back: what a character hits
        // shortens its way, not its fall or its rise. So that one is settled here,
        // before and after the update, along the lines of Jolt's CharacterVirtual
        // sample.
        //
        // `vel` is the character's own velocity, read from Jolt so that
        // setCharacterVelocity() takes effect; `ride` is what the ground adds
        // (see the component for both).
        using Ground = JPH::CharacterBase::EGroundState;
        const float grav = cc->gravity;
        JPH::Vec3   vel  = character->GetLinearVelocity();
        JPH::Vec3   ride(cc->groundVelocity.x, cc->groundVelocity.y, cc->groundVelocity.z);
        const bool  stood = isOnGround(*character);
        if (stood)
        {
            ride = JPH::Vec3::sZero();
            if (isCarried(m_impl->physicsSystem, *character))
            {
                character->UpdateGroundVelocity();   // the platform may have been given a new one since
                ride = character->GetGroundVelocity();
            }
        }
        if (character->GetGroundState() == Ground::OnGround)
        {
            // Standing. No gravity either: pressed into a slope it would creep
            // down it. An upward speed is a jump and passes in full.
            vel.SetY(std::max(vel.GetY(), 0.0f));
        }
        else
        {
            // In the air, or on ground too steep to stand on: a fall, or a slide.
            vel.SetY(vel.GetY() - grav * cdt);
            ride.SetY(0.0f);
        }
        character->SetLinearVelocity(vel + ride);
        // What runs into a wall or a steep slope, ExtendedUpdate takes out of that
        // sum for good. Here out of each of the two: what is left of the sum minus
        // the ride would be a character walking away from the wall that stopped it.
        vel = character->CancelVelocityTowardsSteepSlopes(vel);
        // Jolt's rule does not ask how fast the wall itself moves. Out of the ride
        // goes only what the wall does not make way for: a crate that sails along
        // on the same deck stops nobody's ride.
        if (character->GetGroundState() == Ground::OnSteepGround || character->GetGroundState() == Ground::NotSupported)
            for (const JPH::CharacterVirtual::Contact& c : character->GetActiveContacts())
                if (c.mHadCollision && !c.mWasDiscarded && character->IsSlopeTooSteep(c.mSurfaceNormal))
                {
                    JPH::Vec3 n = c.mContactNormal;
                    n.SetY(0.0f);
                    n = n.NormalizedOr(JPH::Vec3::sZero());
                    const float over = std::max(-n.Dot(c.mLinearVelocity), 0.0f) + n.Dot(ride);
                    if (over < 0.0f)
                        ride -= over * n;
                }

        JPH::Vec3 gravity(0.0f, -grav, 0.0f);
        euSettings.mWalkStairsStepUp = JPH::Vec3(0, cc->stepHeight, 0);
        // Half a metre down to the floor in one step is for walking over an edge.
        // Not for a jump, which a fast sinking lift would still let look like a
        // way down, and not for who only brushed a wall or a ceiling, which Jolt
        // takes for ground just left.
        euSettings.mStickToFloorStepDown = JPH::Vec3(0.0f, stood && vel.GetY() <= 0.0f ? -0.5f : 0.0f, 0.0f);

        const auto bodyIt = m_impl->entityToBody.find(entityId);

        // Per character, not once for the loop: the collision channel is per
        // character, and it is what the matrix is consulted for. The filters are
        // four-word value objects, so building one per character per step costs
        // nothing next to the update itself — and it is the SAME construction
        // RefreshContacts uses after a teleport, which is the property that
        // matters: a character refreshed against different filters would resolve
        // its ground against a different world than it walks in.
        const CharacterFilters filters(m_impl->ovbpFilter, m_impl->ooFilter,
                                       m_impl->characterLayerOf(entityId), &world, entityId);

        character->ExtendedUpdate(cdt, gravity, euSettings,
            filters.bp, filters.ol, filters.body, filters.shape,
            m_impl->tempAllocator);

        // The other half: what the update ran into. `up` is the speed in the
        // world until the ground it ended on is known.
        float up = character->GetLinearVelocity().GetY();
        // A ceiling takes the part of the rise that points into it: all of it
        // when it is level, some of it when it is slanted, none for a wall. A loose
        // body takes (or, falling, gives) only what its mass is good for.
        for (const JPH::CharacterVirtual::Contact& c : character->GetActiveContacts())
            if (const float down = c.mContactNormal.GetY(); c.mHadCollision && down < 0.0f)
                up -= down * down * std::max(up - c.mLinearVelocity.GetY(), 0.0f)
                    * shareOfBlow(m_impl->physicsSystem, *character, c.mBodyB);
        if (isOnGround(*character))
        {
            // That body's velocity, not GetGroundVelocity(): Jolt averages it with
            // whatever else the round underside touches, a ball kicked along included.
            ride = JPH::Vec3::sZero();
            if (isCarried(m_impl->physicsSystem, *character))
                for (const JPH::CharacterVirtual::Contact& c : character->GetActiveContacts())
                    if (c.mBodyB == character->GetGroundBodyID())
                        ride = c.mLinearVelocity;
        }
        if (character->GetGroundState() == Ground::OnGround)
        {
            // Landed or still standing: the fall is over. Still rising here is a
            // jump that ran into a slope; gravity wears it down as it does in
            // the air. Ground never adds to it, however it moves.
            up = std::clamp(up - ride.GetY() - grav * cdt, 0.0f, std::max(vel.GetY(), 0.0f));
        }
        else
            ride.SetY(0.0f);   // it is in `up`: thrown off a lift, a character keeps the lift's speed
        vel.SetY(up);
        character->SetLinearVelocity(vel);
        cc->groundVelocity = { ride.GetX(), ride.GetY(), ride.GetZ() };

        // Sync position back to transform. POSITION ONLY, and not through
        // writeBackWorldPose: a CharacterVirtual's rotation is never written by
        // anything (the transform owns the character's facing — see setPosition),
        // so converting and storing it would pin the character to its spawn
        // heading. The position still needs converting, because Jolt's is a world
        // position and the transform's is local.
        JPH::RVec3      pos = character->GetPosition();
        const glm::vec3 worldPos(static_cast<float>(pos.GetX()),
                                 static_cast<float>(pos.GetY()),
                                 static_cast<float>(pos.GetZ()));
        transform->position = HE::localPositionForWorld(world, entity, worldPos);
        transform->dirty    = true;

        // Sync velocity and ground state back to component
        cc->velocity   = { vel.GetX(), vel.GetY(), vel.GetZ() };
        cc->isGrounded = (character->GetGroundState() == Ground::OnGround);

        // The coyote credit, in SIMULATED time: it accrues per fixed step, so it
        // measures the same grace whatever the frame rate. Landing restores it.
        cc->airTime = cc->isGrounded ? 0.0f : cc->airTime + cdt;

        // ── Drag the collision proxy along ───────────────────────────────────
        // A character usually carries BOTH a CharacterVirtual (what moves) and a
        // kinematic rigid body (what everything else collides with) — that is
        // what EntityHost::defaultComponents gives every PlayerCharacter. But
        // nothing ever moved that body: it was placed at initialize() and stayed
        // there. So the character walked away and left a ghost of itself at its
        // spawn point, which other bodies bumped into and which a camera boom
        // saw as a wall.
        //
        // MoveKinematic rather than SetPosition: it moves the body over the step
        // so contacts and velocities come out right, instead of teleporting it
        // through whatever is in between.
        //
        // The proxy is an ordinary Jolt body, so it takes the WORLD pose: the
        // position the character just reported (already world) and the facing the
        // transform holds composed with its parents'. Handing it the local fields
        // would leave a parented character's collision proxy behind at the
        // parent's offset — the ghost this block exists to prevent, moved rather
        // than removed.
        if (bodyIt != m_impl->entityToBody.end())
        {
            const glm::quat q = worldPoseOf(world, entity).rotation;
            bodyInterface.MoveKinematic(bodyIt->second,
                JPH::RVec3(worldPos.x, worldPos.y, worldPos.z),
                JPH::Quat(q.x, q.y, q.z, q.w), cdt);
        }
    }

    // ── What the budget did, for the profiler (PhysicsWorld::budgetStats) ───────
    {
        HE::PhysicsBudgetStats& bs = m_impl->budgetStats;
        const double charactersMs = msSince(charactersFrom);
        bs.budgetMs           = budgeted ? budgetMs : 0.0;
        bs.charactersMs       = charactersMs;
        bs.queriesMs          = queriesMs;
        bs.bodiesMs           = bodiesMs;
        bs.buoyancyMs         = buoyancyMs;
        bs.wetBodies          = m_impl->waterWet;
        bs.buoyancyDeferred   = m_impl->waterDeferred;
        bs.usedMs             = chargedMs + charactersMs;
        bs.queries            = queryCount;
        bs.characters         = static_cast<uint32_t>(m_impl->stepCharacters.size());
        bs.charactersStepped  = stepped;
        bs.charactersDeferred = deferred;
        bs.eventsBacklog      = m_impl->contactListener.backlog();
        bs.eventsDeferred     = m_impl->contactListener.deferredTotal();
        uint32_t waited = 0;
        for (const auto& [id, owed] : m_impl->characterOwed)
            waited = std::max(waited, HE::PhysicsBudgetRules::waitedSteps(owed, dt));
        bs.maxOwedSteps = waited;
        if (budgeted)
        {
            ++bs.steps;
            bs.deferredCharacterSteps += deferred;
            if (deferred > 0 || bs.usedMs >= budgetMs)
                ++bs.overBudgetSteps;
        }
        publishBudgetStats(bs);
    }
}

// ─── Region hold ──────────────────────────────────────────────────────────────

void PhysicsWorld::setRegionHold(HoldTest held, HoldProbe mayHold)
{
    if (!m_impl)
        return;
    m_impl->holdTest  = std::move(held);
    m_impl->holdProbe = m_impl->holdTest ? std::move(mayHold) : HoldProbe{};
    if (m_impl->holdTest)
        return;

    // No test any more: nothing is held. Every body that was out goes back in, the
    // way a hold that ends does it (applyRegionHold), so that taking the test away
    // is never what leaves a crate floating outside the world.
    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    const bool any = !m_impl->heldBodies.empty();
    for (const uint32_t entityId : m_impl->heldBodies)
        if (const auto it = m_impl->entityToBody.find(entityId); it != m_impl->entityToBody.end())
            bodyInterface.AddBody(it->second, JPH::EActivation::Activate);
    m_impl->heldBodies.clear();
    m_impl->heldCharacters.clear();
    if (any && m_impl->world)
        resolvePendingJoints(*m_impl->world);   // the joints that waited for them
}

std::size_t PhysicsWorld::heldCount() const
{
    return m_impl ? m_impl->heldBodies.size() + m_impl->heldCharacters.size() : 0;
}

void PhysicsWorld::applyRegionHold()
{
    // Nothing to ask while the probe says no position can be held and no body is
    // (a world that streams no cells: the test would answer "no" tens of thousands
    // of times a second for nothing).
    if (!m_impl->holdNeeded())
        return;

    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    // Position reads only, so the no-lock lookup (this runs on the stepping thread,
    // before Update, with no Jolt worker inside a body); taking a body in or out of
    // the broad phase below stays on the locking interface.
    const JPH::BodyLockInterfaceNoLock& bodyLookup = m_impl->physicsSystem.GetBodyLockInterfaceNoLock();
    const bool anyCharacter = !m_impl->entityToCharacter.empty();
    bool       released     = false;
    for (const auto& [entityId, bodyId] : m_impl->dynamicBodies)
    {
        // The proxy body of a character is kinematic and never here; a dynamic body
        // on an entity that also has a character is an odd authoring, and the
        // character loop is what decides about that entity.
        if (anyCharacter && m_impl->entityToCharacter.count(entityId))
            continue;
        // dynamicBodies is kept in step with entityToBody (the body id is recorded
        // with the entity and goes with it), so the entity lookup that used to be
        // here had nothing to find that the map does not already hold.
        const JPH::Body* body = bodyLookup.TryGetBody(bodyId);
        if (!body)
            continue;

        const JPH::RVec3 at = body->GetPosition();
        const bool wanted = m_impl->holdTest(glm::vec3(static_cast<float>(at.GetX()),
                                                       static_cast<float>(at.GetY()),
                                                       static_cast<float>(at.GetZ())));
        const bool held = m_impl->heldBodies.count(entityId) != 0;
        if (wanted == held)
            continue;

        if (wanted)
        {
            // Its joints go first, and wait for it. A constraint to a body that is
            // not in the broad phase is not harmless: when the other end is active,
            // Jolt activates this one in the middle of the step (TwoBodyConstraint::
            // BuildIslands, which does not ask whether it is in the tree), and a body
            // that is on the active list and not in the tree is a crash. The free end
            // is on its own meanwhile; the joint is built again when the hold ends.
            destroyJointsInvolving(entityId, JointFate::Wait);
            // Out of the broad phase, nothing else: the Body object keeps its pose,
            // its velocity and its shape, which is what lets it carry on as it was.
            // Jolt deactivates it on the way out.
            bodyInterface.RemoveBody(bodyId);
            m_impl->heldBodies.insert(entityId);
        }
        else
        {
            // Back in, awake: whatever it rested on may be a different floor now,
            // and a body that went to sleep before the hold will find out within a
            // few steps.
            bodyInterface.AddBody(bodyId, JPH::EActivation::Activate);
            m_impl->heldBodies.erase(entityId);
            released = true;
        }
    }

    // The joints that waited for a body to be let go come back now that it is in.
    if (released && m_impl->world)
        resolvePendingJoints(*m_impl->world);
}

// ─── Water ────────────────────────────────────────────────────────────────────
//
// WHEN: from step(), after applyRegionHold and before physicsSystem.Update, on the
// stepping thread. That is the one window in which no Jolt worker is inside a body and
// every writer is a call on this thread, so the bodies are read through Jolt's own
// locks (BodyLockWrite, uncontended) and nothing else touches them. Nothing outside
// step() can reach this function: it is private, and the public water calls
// (setWaterPhysics, simTime, submergedFraction) only touch this class's own state.
//
// WHO: the ACTIVE, DYNAMIC, non-sensor bodies whose centre of mass stands over water.
//   • active only: a body asleep on the lake bed would be woken by every impulse and
//     never rest again, and one that rests has nothing to do. (A body that sleeps
//     floating on perfectly calm water stays asleep until something touches it.)
//   • dynamic only: a kinematic body (a character's proxy, a platform) is moved by
//     code, not by the water; a sensor is a volume, not a thing.
//   • RigidBodyComponent::affectedByWater, and not a character (its own movement path).
//   • not a held body (the region hold took it out of the broad phase, so it is not
//     found).
//
// HOW MANY: not more than HE::PhysicsBudgetConfig::waterBodiesPerStep per step (a
// count, so the same on every machine). The others are served in a later step with
// the time they missed (steppedDt), the ones that waited longest first and entity id
// breaking a tie, so the order never depends on a hash or on the broad phase's tree.
// The impulse is linear in dt, so a body served late sinks and floats just as far,
// only later; what it owes is capped like a character's (kMaxOwedSteps).
//
// WHAT: Jolt's Body::ApplyBuoyancyImpulse with a plane through the centre of mass
// whose height and tilt are the water's there (WaterQuery), the factor from the
// densities (PhysicsTuning::buoyancyFactorFor), and the body of water's drags and
// current. ONE plane per body, taken at its centre of mass: a boat longer than a wave
// does not tilt with the wave. docs/water-physics-plan.md §3.5.
//
// WHAT IT KEEPS (step 5): per body the share under water and the lift (factor times
// share), for submergedFraction() and waterLift(), and an event each time the share
// crosses kWetShare (pollWaterEvents). A body the step no longer finds in the water
// (it left over the shore) exits without a speed.
double PhysicsWorld::applyWater(HorizonWorld& world, float dt)
{
    Impl& impl = *m_impl;
    impl.waterWet      = 0;
    impl.waterDeferred = 0;

    // Give a body its sleep back (it may be gone: Jolt's id carries a sequence number,
    // so a lock on a removed body fails instead of landing on whoever has its slot).
    const auto allowSleepAgain = [&impl](JPH::BodyID id)
    {
        JPH::BodyLockWrite lock(impl.physicsSystem.GetBodyLockInterface(), id);
        if (lock.Succeeded())
            lock.GetBody().SetAllowSleeping(true);
    };
    const auto forgetBodies = [&impl, &allowSleepAgain]
    {
        impl.waterOwed.clear();
        impl.waterTrack.clear();
        impl.waterTrailAt.clear();
        for (const auto& [entity, id] : impl.waterNoSleep)
            allowSleepAgain(id);
        impl.waterNoSleep.clear();
    };
    if (!impl.waterOn)
    {
        forgetBodies();
        return 0.0;
    }

    const auto from = BudgetClock::now();
    impl.waterIndex.refresh(world);
    if (impl.waterIndex.empty())
    {
        // No water anywhere: this is the whole price of a scene without it, and it is
        // not charged to the budget (a scene without water keeps its accounting).
        forgetBodies();
        return 0.0;
    }

    auto& reg = world.registry();
    const JPH::BodyLockInterfaceNoLock& lookup = impl.physicsSystem.GetBodyLockInterfaceNoLock();
    const JPH::SpecifiedBroadPhaseLayerFilter movingOnly(HEBPLayers::MOVING);

    // ── Who is in a body of water ───────────────────────────────────────────────
    std::vector<Impl::WaterCandidate>& candidates = impl.waterScratch;
    candidates.clear();
    impl.waterOwedNext.clear();
    impl.waterTrackNext.clear();
    impl.waterIndex.regions(impl.waterRegions);
    for (const HE::water::Region& region : impl.waterRegions)
    {
        JPH::AllHitCollisionCollector<JPH::CollideShapeBodyCollector> hits;
        impl.physicsSystem.GetBroadPhaseQuery().CollideAABox(
            JPH::AABox(JPH::Vec3(region.min.x, region.min.y, region.min.z),
                       JPH::Vec3(region.max.x, region.max.y, region.max.z)),
            hits, movingOnly);

        for (const JPH::BodyID& bodyId : hits.mHits)
        {
            const JPH::Body* body = lookup.TryGetBody(bodyId);
            if (!body || !body->IsDynamic() || body->IsSensor())
                continue;
            if (!body->IsActive())
            {
                // At rest: nothing to serve (see above), and it is still as far under
                // as it was when it came to rest — a stone on the bed is "fully under"
                // for as long as it lies there, not 0 from the moment it sleeps.
                const uint32_t asleep = static_cast<uint32_t>(body->GetUserData());
                if (const auto last = impl.waterTrack.find(asleep); last != impl.waterTrack.end())
                    impl.waterTrackNext[asleep] = last->second;
                continue;
            }
            const uint32_t entityId = static_cast<uint32_t>(body->GetUserData());
            const Entity   entity   = static_cast<Entity>(entityId);
            if (!reg.valid(entity))
                continue;   // gone: the reap in step() removes its body after Update
            if (!impl.entityToCharacter.empty() && impl.entityToCharacter.count(entityId))
                continue;
            const auto* rigid = reg.try_get<RigidBodyComponent>(entity);
            if (rigid && !rigid->affectedByWater)
                continue;

            const JPH::RVec3 centre = body->GetCenterOfMassPosition();
            Impl::WaterCandidate c;
            c.entity = entityId;
            c.id     = bodyId;
            if (!impl.waterIndex.surfaceAt(static_cast<float>(centre.GetX()), static_cast<float>(centre.GetZ()),
                                           impl.simTime, c.surface) ||
                !c.surface.physics.enabled)
                continue;
            const auto owedIt = impl.waterOwed.find(entityId);
            c.owed = owedIt != impl.waterOwed.end() ? owedIt->second : 0.0f;
            candidates.push_back(std::move(c));
        }
    }

    // Longest wait first, entity id on a tie; the same body found through two
    // landscapes' boxes is one.
    std::sort(candidates.begin(), candidates.end(),
              [](const Impl::WaterCandidate& a, const Impl::WaterCandidate& b)
              {
                  if (a.owed != b.owed) return a.owed > b.owed;
                  return a.entity < b.entity;
              });
    candidates.erase(std::unique(candidates.begin(), candidates.end(),
                                 [](const Impl::WaterCandidate& a, const Impl::WaterCandidate& b)
                                 { return a.entity == b.entity; }),
                     candidates.end());

    // A body that was afloat and is no longer among them (out of the water, off the
    // landscape, dried up) may sleep again.
    if (!impl.waterNoSleep.empty())
    {
        impl.waterSeen.clear();
        for (const Impl::WaterCandidate& c : candidates)
            impl.waterSeen.insert(c.entity);
        for (auto it = impl.waterNoSleep.begin(); it != impl.waterNoSleep.end();)
        {
            if (impl.waterSeen.count(it->first))
            {
                ++it;
                continue;
            }
            allowSleepAgain(it->second);
            it = impl.waterNoSleep.erase(it);
        }
    }

    // ── The rings ───────────────────────────────────────────────────────────────
    // What a body raises on the surface (HE::water::RippleField, display only): a ring where
    // it goes into the water fast enough (before = the share under water it had at its last
    // serving, 0 when it had none), a smaller one where it comes out fast, and a trail of small
    // ones while it cuts the surface at speed, one every kTrailInterval of simulation time.
    // `vel` is read BEFORE the buoyancy impulse (the impulse is the water's answer, and the
    // impact is what the body arrived with). Speeds are relative to the surface's normal and
    // the water's current, so a crate that drifts with the river leaves no wake. Bounded per
    // step (RippleTriggers) in the order the bodies are served, which is deterministic; the
    // list itself is bounded too (RippleField::kMax). The size of a ring follows the body's
    // horizontal half extent, its strength the speed, `splash` of the water scales both
    // ways (0 = this water makes no rings).
    using HE::water::RippleTriggers;
    int impactsRaised = 0, trailsRaised = 0;
    const auto raiseRings = [&](const Impl::WaterCandidate& c, const JPH::Body& body, const JPH::Vec3& vel,
                                float before, float share)
    {
        const HE::water::Surface& s = c.surface;
        if (!(s.physics.splash > 0.0f))
            return;
        const glm::vec3& n = s.normal;
        const JPH::RVec3 centre = body.GetCenterOfMassPosition();
        const JPH::Vec3  half   = body.GetWorldSpaceBounds().GetExtent();
        const float      size   = std::max(half.GetX(), half.GetZ());
        // Positive = going down into the surface, negative = coming up out of it.
        const float into = -(vel.GetX() * n.x + vel.GetY() * n.y + vel.GetZ() * n.z);

        HE::water::Ripple r;
        r.pos   = glm::vec2(static_cast<float>(centre.GetX()), static_cast<float>(centre.GetZ()));
        r.drift = glm::vec2(s.flow.x, s.flow.z);
        const bool wasIn = before >= RippleTriggers::kWetShare, isIn = share >= RippleTriggers::kWetShare;
        if (!wasIn && isIn)
        {
            if (into >= RippleTriggers::kImpactSpeed && impactsRaised < RippleTriggers::kMaxImpactsPerStep)
            {
                r.kind     = WaterRippleImpact;
                r.radius   = std::clamp(size, 0.15f, 3.0f);
                r.strength = std::clamp(into / 6.0f, 0.15f, 1.0f) * s.physics.splash;
                impl.ripples.add(r);
                ++impactsRaised;
                // The splash IS the ring here: the first trail comes one interval later, not
                // on top of it in the same step.
                impl.waterTrailAt[c.entity] = impl.simTime;
            }
        }
        else if (wasIn && !isIn)
        {
            if (-into >= RippleTriggers::kExitSpeed && impactsRaised < RippleTriggers::kMaxImpactsPerStep)
            {
                r.kind     = WaterRippleExit;
                r.radius   = std::clamp(0.8f * size, 0.15f, 3.0f);
                r.strength = std::clamp(-into / 8.0f, 0.1f, 0.6f) * s.physics.splash;
                impl.ripples.add(r);
                ++impactsRaised;
            }
        }

        // The trail: on the surface (part of the body in, part out) and moving through the water.
        const float relX = vel.GetX() - s.flow.x, relY = vel.GetY() - s.flow.y, relZ = vel.GetZ() - s.flow.z;
        const float speed = std::sqrt(relX * relX + relY * relY + relZ * relZ);
        const bool cutting = isIn && share <= RippleTriggers::kTrailMaxShare && speed >= RippleTriggers::kTrailSpeed;
        if (!cutting)
        {
            if (!impl.waterTrailAt.empty())
                impl.waterTrailAt.erase(c.entity);
            return;
        }
        const auto last = impl.waterTrailAt.find(c.entity);
        if (last != impl.waterTrailAt.end() &&
            impl.simTime - last->second < static_cast<double>(RippleTriggers::kTrailInterval))
            return;
        if (trailsRaised >= RippleTriggers::kMaxTrailsPerStep)
            return;
        r.kind     = WaterRippleTrail;
        r.radius   = std::clamp(0.5f * size, 0.12f, 1.0f);
        r.strength = std::clamp(speed / 8.0f, 0.0f, 0.5f) * s.physics.splash;
        impl.ripples.add(r);
        impl.waterTrailAt[c.entity] = impl.simTime;
        ++trailsRaised;
    };

    // ── The events ──────────────────────────────────────────────────────────────
    // A body that goes into the water or comes out of it, for pollWaterEvents (Thema 179
    // step 5). Not part of raiseRings: that is the display, it gives up when `splash` is 0
    // or the body is slow, and an event must depend on neither a visual knob nor a speed.
    // Bounded like the joints' queue: nobody drains it on their own, so past the bound the
    // OLDEST are dropped, because a caller that finally asks wants the news, not the archive.
    const auto pushEvent = [&impl](const PhysicsWorld::WaterEvent& ev)
    {
        if (impl.waterEvents.size() >= PhysicsWorld::kMaxWaterEvents)
        {
            impl.waterEvents.erase(impl.waterEvents.begin());
            HE_LOG_THROTTLE(Physics, Warning, 10.0,
                            "%zu water events are waiting and nothing is calling pollWaterEvents - "
                            "the oldest are being dropped.", PhysicsWorld::kMaxWaterEvents);
        }
        impl.waterEvents.push_back(ev);
    };

    // ── Serve them ──────────────────────────────────────────────────────────────
    const uint32_t cap     = impl.budget.waterBodiesPerStep;
    const JPH::Vec3 gravity = impl.physicsSystem.GetGravity();
    uint32_t processed = 0;
    for (const Impl::WaterCandidate& c : candidates)
    {
        if (cap != 0 && processed >= cap)
        {
            // Over the count: it waits, owing this step's time on top of what it owed,
            // and keeps the share it last had so the answer to "is it wet" does not
            // flicker to dry for a step.
            impl.waterOwedNext[c.entity] = HE::PhysicsBudgetRules::carryOwed(c.owed, dt);
            const auto last = impl.waterTrack.find(c.entity);
            if (last != impl.waterTrack.end())
                impl.waterTrackNext[c.entity] = last->second;
            ++impl.waterDeferred;
            continue;
        }
        ++processed;

        JPH::BodyLockWrite lock(impl.physicsSystem.GetBodyLockInterface(), c.id);
        if (!lock.Succeeded())
            continue;
        JPH::Body& body = lock.GetBody();
        const JPH::MotionProperties* motion = body.GetMotionProperties();
        if (!motion || !(motion->GetInverseMass() > 0.0f))
            continue;

        // The plane the water is at the body: through the column of its centre of
        // mass, at the height of the waves there, tilted like them.
        const JPH::RVec3 centre = body.GetCenterOfMassPosition();
        const glm::vec3& n = c.surface.normal;
        float total = 0.0f, submerged = 0.0f;
        JPH::Vec3 centreOfBuoyancy = JPH::Vec3::sZero();
        body.GetSubmergedVolume(JPH::RVec3(centre.GetX(), c.surface.height, centre.GetZ()),
                                JPH::Vec3(n.x, n.y, n.z), total, submerged, centreOfBuoyancy);
        // A shape without a volume (a degenerate one) has nothing to float; dividing
        // by it would send the body to infinity.
        if (!(total > 1.0e-6f) || !std::isfinite(total) || !std::isfinite(submerged))
            continue;

        const auto* rigid = reg.try_get<RigidBodyComponent>(static_cast<Entity>(c.entity));
        const float bodyDensity = (rigid && rigid->density > 0.0f)
            ? rigid->density
            : 1.0f / (motion->GetInverseMass() * total);   // mass / volume
        const float factor = HE::PhysicsTuning::buoyancyFactorFor(c.surface.physics.density, bodyDensity);
        const glm::vec3& flow = c.surface.flow;
        // What the body arrived with, before the water's impulse changes it (the rings).
        const JPH::Vec3 arrival = body.GetLinearVelocity();
        body.ApplyBuoyancyImpulse(total, submerged, centreOfBuoyancy, factor,
                                  c.surface.physics.linearDrag, c.surface.physics.angularDrag,
                                  JPH::Vec3(flow.x, flow.y, flow.z), gravity,
                                  HE::PhysicsBudgetRules::steppedDt(dt, c.owed));

        const float share = std::clamp(submerged / total, 0.0f, 1.0f);
        {
            const auto was = impl.waterTrack.find(c.entity);
            const float before = was != impl.waterTrack.end() ? was->second.share : 0.0f;
            raiseRings(c, body, arrival, before, share);

            // The same crossing the rings look at (the share passes kWetShare), as an event
            // with the speed it went through the surface: along the surface normal, relative
            // to the current, down for an entry and up for an exit.
            const bool wasIn = before >= RippleTriggers::kWetShare, isIn = share >= RippleTriggers::kWetShare;
            if (wasIn != isIn)
            {
                const glm::vec3& nrm = c.surface.normal;
                const float into = -((arrival.GetX() - flow.x) * nrm.x + (arrival.GetY() - flow.y) * nrm.y +
                                     (arrival.GetZ() - flow.z) * nrm.z);
                PhysicsWorld::WaterEvent ev;
                ev.entity   = c.entity;
                ev.entered  = isIn;
                ev.speed    = std::max(0.0f, isIn ? into : -into);
                ev.position = glm::vec3(static_cast<float>(centre.GetX()), static_cast<float>(centre.GetY()),
                                        static_cast<float>(centre.GetZ()));
                pushEvent(ev);
            }
        }
        impl.waterTrackNext[c.entity] = Impl::WaterTrack{ share, factor * share };
        if (submerged > 0.0f)
            ++impl.waterWet;

        // Afloat (part of it under, part of it out) = on the surface = never at rest.
        // Fully under or fully out, it may sleep like any body.
        if (share > 0.0f && share < 1.0f)
        {
            if (body.GetAllowSleeping())
                body.SetAllowSleeping(false);
            impl.waterNoSleep[c.entity] = c.id;
        }
        else if (const auto held = impl.waterNoSleep.find(c.entity); held != impl.waterNoSleep.end())
        {
            body.SetAllowSleeping(true);
            impl.waterNoSleep.erase(held);
        }
    }
    // A body that was in the water at its last serving and is not among the ones the water
    // knows now has left it altogether: over the shore, out of the box of the water, or into
    // a landscape that dried up. It did not pass the surface where the step could see it, so
    // its exit has no speed. A destroyed entity is not an exit (the reap has it), and a body
    // the region hold parked is where it was: it keeps what it had.
    if (!impl.waterTrack.empty())
    {
        std::vector<uint32_t> left;
        for (const auto& [entity, track] : impl.waterTrack)
        {
            if (track.share < RippleTriggers::kWetShare || impl.waterTrackNext.count(entity))
                continue;
            if (!impl.heldBodies.empty() && impl.heldBodies.count(entity))
            {
                impl.waterTrackNext[entity] = track;
                continue;
            }
            if (!reg.valid(static_cast<Entity>(entity)))
                continue;
            left.push_back(entity);
        }
        std::sort(left.begin(), left.end());   // the map's order is not ours to depend on
        for (const uint32_t entity : left)
        {
            PhysicsWorld::WaterEvent ev;
            ev.entity   = entity;
            ev.entered  = false;
            ev.speed    = 0.0f;
            ev.position = HE::worldPositionOf(world, static_cast<Entity>(entity));
            pushEvent(ev);
        }
    }
    impl.waterOwed.swap(impl.waterOwedNext);
    impl.waterTrack.swap(impl.waterTrackNext);

    return std::chrono::duration<double, std::milli>(BudgetClock::now() - from).count();
}

namespace {

// Skips one entity's body, and optionally every sensor.
//
// Both decisions are made in ShouldCollideLocked rather than the BodyID
// overload: the entity id lives in the body's user data and IsSensor is a body
// member, so this is the one callback that can see either. The extra lock is
// paid only for bodies the broad phase already accepted.
class HEQueryFilter final : public JPH::BodyFilter
{
public:
    // `excluded` is the public API's list (Physics::Query, owner answer 26): a
    // handful of entities, so a linear scan beats building a set per query.
    HEQueryFilter(uint32_t ignoreEntityId, bool skipSensors, std::span<const uint32_t> excluded = {})
        : m_ignore(ignoreEntityId), m_skipSensors(skipSensors), m_excluded(excluded) {}

    bool ShouldCollideLocked(const JPH::Body& inBody) const override
    {
        if (m_skipSensors && inBody.IsSensor())                       return false;
        const uint32_t id = static_cast<uint32_t>(inBody.GetUserData());
        if (id == m_ignore)                                            return false;
        return std::find(m_excluded.begin(), m_excluded.end(), id) == m_excluded.end();
    }

private:
    uint32_t                  m_ignore;
    bool                      m_skipSensors;
    std::span<const uint32_t> m_excluded;
};

// Which collision channels a QUERY may see at all.
//
// Deliberately an ObjectLayerFilter and not another test inside HEQueryFilter
// above: an ObjectLayerFilter is asked in the BROAD phase, before Jolt has
// walked a body's triangles, while a BodyFilter is only reached once the narrow
// phase already has a candidate. A ray that ignores fifteen of sixteen channels
// should not pay for their meshes and then throw the answers away.
//
// The mask names CHANNELS, so it is shifted by the channel, not by the raw
// ObjectLayer — the moving bit lives in bit 0 and would double every index.
// Bits above kCount are harmless: no encoded layer ever selects one.
class HELayerMaskFilter final : public JPH::ObjectLayerFilter
{
public:
    explicit HELayerMaskFilter(uint32_t mask) : m_mask(mask) {}

    bool ShouldCollide(JPH::ObjectLayer layer) const override
    {
        return ((m_mask >> HELayers::channelOf(layer)) & 1u) != 0u;
    }

private:
    uint32_t m_mask;
};

// Collects the ENTITIES an overlap test touched, rather than the hits.
//
// It has to be a custom collector: on the CollideShape path Jolt never fills
// CollideShapeResult::mBodyID2 (only the shape-cast path does), so the hit
// alone cannot say what was hit. The body is knowable exactly while it is being
// reported, and Jolt offers it as OnBody() right before the narrow-phase test —
// no body lock needed, unlike reading it back afterwards.
//
// Dedup lives here for the same reason it is needed at all: one body reports
// once per sub shape (compound and mesh shapes), and "the crate is in the
// blast" is true exactly once. Insertion order is the query's own.
class HEOverlapCollector final : public JPH::CollideShapeCollector
{
public:
    void OnBody(const JPH::Body& inBody) override
    {
        m_current = static_cast<uint32_t>(inBody.GetUserData());
    }

    void AddHit(const JPH::CollideShapeResult&) override
    {
        if (m_current == PhysicsWorld::kNoEntity)
            return;
        if (m_seen.insert(m_current).second)
            m_entities.push_back(m_current);
    }

    std::vector<uint32_t> take() { return std::move(m_entities); }

private:
    uint32_t                     m_current = PhysicsWorld::kNoEntity;
    std::unordered_set<uint32_t> m_seen;
    std::vector<uint32_t>        m_entities;
};

// Whose body was hit: its entity, its channel and what its collider says the
// surface is. The channel is read back out of the body rather than remembered
// per entity: that is the value the simulation is actually using, so it stays
// right through a rebuild that changed the component's.
//
// The registry is taken const, because a const try_get never creates a pool and
// a query may run while somebody iterates one.
void nameHit(HorizonWorld* world, const JPH::Body& body, PhysicsWorld::RaycastHit& out)
{
    out.entityId = static_cast<uint32_t>(body.GetUserData());
    out.layer    = static_cast<uint8_t>(HELayers::channelOf(body.GetObjectLayer()));
    if (!world)
        return;
    const entt::registry& reg    = world->registry();
    const Entity          entity = static_cast<Entity>(out.entityId);
    if (const auto* col = reg.valid(entity) ? reg.try_get<ColliderComponent>(entity) : nullptr)
        out.surface = col->surface;
}

// ── The one sweep and the one overlap ────────────────────────────────────────
// Every cast below differs from every other in exactly one thing: which shape
// it hands in. Everything else — the normalisation, the base offset, the
// back-face rule, where the distance comes from, how the normal is turned round
// — is the same, and each of those is a decision that was got wrong once and
// fixed once. Copying sixty lines per shape would be copying four chances to
// let one copy drift.
//
// Free functions rather than private members because their arguments are Jolt
// types and no Jolt type may appear in PhysicsWorld.h. The caller owns the
// shape's Ref for the duration — RShapeCast keeps a bare pointer to it.
PhysicsWorld::RaycastHit castShapeImpl(const JPH::PhysicsSystem& system,
                                       HorizonWorld*             world,
                                       const JPH::Shape*         shape,
                                       const glm::vec3&          origin,
                                       const JPH::Quat&          rotation,
                                       const glm::vec3&          direction,
                                       float                     maxDistance,
                                       uint32_t                  ignoreEntityId,
                                       uint32_t                  layerMask,
                                       std::span<const uint32_t> excluded)
{
    PhysicsWorld::RaycastHit result;
    if (shape == nullptr || maxDistance <= 0.0f)
        return result;

    const float len = std::sqrt(direction.x * direction.x +
                                direction.y * direction.y +
                                direction.z * direction.z);
    if (len < 1e-6f)
        return result;
    const glm::vec3 dir          = direction / len;
    const glm::vec3 displacement = dir * maxDistance;
    const JPH::RVec3 at(origin.x, origin.y, origin.z);

    // The cast is expressed relative to inBaseOffset (the origin here), which is
    // what keeps the numbers small and precise far from the world origin.
    const JPH::RShapeCast cast = JPH::RShapeCast::sFromWorldTransform(
        shape,
        JPH::Vec3::sReplicate(1.0f),
        JPH::RMat44::sRotationTranslation(rotation, at),
        JPH::Vec3(displacement.x, displacement.y, displacement.z));

    JPH::ShapeCastSettings settings;
    // A camera boom asks "how far can I go", so a surface it is already touching
    // must not read as a hit at fraction 0 for the back face it is leaving.
    settings.mBackFaceModeTriangles = JPH::EBackFaceMode::IgnoreBackFaces;

    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
    // A sweep asks "what would block me", and a trigger volume blocks nothing.
    const HEQueryFilter     bodyFilter(ignoreEntityId, /*skipSensors=*/true, excluded);
    const HELayerMaskFilter layerFilter(layerMask);

    system.GetNarrowPhaseQuery().CastShape(cast, settings, at, collector,
                                           {}, layerFilter, bodyFilter);

    if (!collector.HadHit())
        return result;

    // Distance comes from the FRACTION, not from the contact point: the fraction
    // is where the shape's ORIGIN stopped, which already sits clear of the
    // surface by whatever the shape's own extent is. Using the contact point
    // would put the camera in the wall.
    const float fraction = std::clamp(collector.mHit.mFraction, 0.0f, 1.0f);

    result.hit      = true;
    result.distance = fraction * maxDistance;
    result.point    = origin + dir * result.distance;
    result.normal   = { collector.mHit.mPenetrationAxis.GetX(),
                        collector.mHit.mPenetrationAxis.GetY(),
                        collector.mHit.mPenetrationAxis.GetZ() };
    if (const float n = glm::length(result.normal); n > 1e-6f)
        result.normal = -result.normal / n;   // penetration axis points INTO the hit surface
    const auto worldOf = [&](JPH::Vec3Arg p) { return origin + glm::vec3(p.GetX(), p.GetY(), p.GetZ()); };
    result.contact  = worldOf(collector.mHit.mContactPointOn2);

    JPH::TransformedShape hitShape;
    {
        JPH::BodyLockRead lock(system.GetBodyLockInterface(), collector.mHit.mBodyID2);
        if (lock.Succeeded())
        {
            nameHit(world, lock.GetBody(), result);
            hitShape = lock.GetBody().GetTransformedShape();
        }
    }

    // Inside the thing from the start: how deep, and where its surface is. A
    // second question to that one body rather than ShapeCastSettings::
    // mReturnDeepestPoint, which answers it in the cast but also replaces the
    // normal and can drop the hit altogether, so existing sweeps would change.
    if (collector.mHit.mFraction <= 0.0f)
    {
        JPH::ClosestHitCollisionCollector<JPH::CollideShapeCollector> deepest;
        hitShape.CollideShape(shape, JPH::Vec3::sReplicate(1.0f), cast.mCenterOfMassStart,
                              JPH::CollideShapeSettings(), at, deepest);
        if (deepest.HadHit())
        {
            result.depth   = std::max(deepest.mHit.mPenetrationDepth, 0.0f);
            result.contact = worldOf(deepest.mHit.mContactPointOn2);
        }
    }

    return result;
}

std::vector<uint32_t> overlapShapeImpl(const JPH::PhysicsSystem& system,
                                       const JPH::Shape*         shape,
                                       const JPH::RMat44&        transform,
                                       uint32_t                  ignoreEntityId,
                                       uint32_t                  layerMask,
                                       std::span<const uint32_t> excluded)
{
    if (shape == nullptr)
        return {};

    JPH::CollideShapeSettings settings;
    HEOverlapCollector        collector;
    // Sensors ARE reported: an overlap asks "what is here", and a trigger volume
    // is here.
    const HEQueryFilter       bodyFilter(ignoreEntityId, /*skipSensors=*/false, excluded);
    const HELayerMaskFilter   layerFilter(layerMask);

    // Results are expressed relative to the shape's own position rather than the
    // world origin, the same reason a cast passes its origin as the base offset:
    // it is what keeps the test itself precise far from the origin.
    const JPH::RVec3 at = transform.GetTranslation();
    system.GetNarrowPhaseQuery().CollideShape(
        shape, JPH::Vec3::sReplicate(1.0f), transform,
        settings, at, collector, {}, layerFilter, bodyFilter);

    return collector.take();
}

// Degrees to the quaternion Jolt wants, through the SAME expression
// TransformHierarchy uses to compose an entity's rotation
// (`glm::quat(glm::radians(euler))`). A second Euler convention would make a box
// cast at (0, 45, 0) disagree with a box body at (0, 45, 0), and nothing on
// screen would say which of the two was wrong.
JPH::Quat joltRotationOf(const glm::vec3& rotationEuler)
{
    const glm::quat q = glm::quat(glm::radians(rotationEuler));
    return JPH::Quat(q.x, q.y, q.z, q.w);
}

// The body a script's push should land on, plus why it cannot land when it
// does not. The verdict is separated from the LOGGING so every public call can
// name itself in its own throttled message — one shared log site would let
// whichever call fired first silence all the others for the whole cooldown.
struct BodyTarget
{
    JPH::BodyID id;
    bool        exists  = false;   // the entity has a body at all
    bool        dynamic = false;   // …and the solver will accept a force on it
    bool        movable = false;   // …or at least a velocity (kinematic counts)
};

BodyTarget bodyTarget(const std::unordered_map<uint32_t, JPH::BodyID>& bodies,
                      const JPH::BodyInterface&                        bodyInterface,
                      uint32_t                                         entityId)
{
    BodyTarget target;
    const auto it = bodies.find(entityId);
    if (it == bodies.end())
        return target;
    const JPH::EMotionType motion = bodyInterface.GetMotionType(it->second);
    target.id      = it->second;
    target.exists  = true;
    target.dynamic = motion == JPH::EMotionType::Dynamic;
    target.movable = motion != JPH::EMotionType::Static;
    return target;
}

// Both refusals, spelled once. They say what to DO about it, because whoever
// reads them wrote a game script, not the engine.
constexpr const char* kNoBodyReason =
    "the entity has no physics body — a body is built from a RigidBodyComponent, "
    "at scene start or when the entity is spawned, so an entity that has no such "
    "component has none";
constexpr const char* kNotDynamicReason =
    "its rigid body is not Dynamic — a Static or Kinematic body has no solver "
    "state to push";

} // namespace

PhysicsWorld::RaycastHit PhysicsWorld::raycast(
    const glm::vec3& origin,
    const glm::vec3& direction,
    float            maxDistance,
    uint32_t         ignoreEntityId,
    uint32_t         layerMask,
    std::span<const uint32_t> excluded) const
{
    QueryCharge budgetCharge(m_impl.get());
    RaycastHit result;
    if (!m_impl || !m_impl->initialized || maxDistance <= 0.0f)
        return result;

    // Normalise direction; bail on zero-length.
    float len = std::sqrt(direction.x * direction.x +
                          direction.y * direction.y +
                          direction.z * direction.z);
    if (len < 1e-6f)
        return result;
    glm::vec3 dir = direction / len;

    JPH::RRayCast ray{
        JPH::RVec3(origin.x, origin.y, origin.z),
        JPH::Vec3(dir.x, dir.y, dir.z) * maxDistance
    };
    // Sensors stay visible to raycast — that is what it has always reported, and
    // a script asking "what is in front of me" may well mean a trigger.
    const HEQueryFilter      bodyFilter(ignoreEntityId, /*skipSensors=*/false, excluded);
    const HELayerMaskFilter  layerFilter(layerMask);

    JPH::RayCastResult hit;
    if (!m_impl->physicsSystem.GetNarrowPhaseQuery().CastRay(ray, hit, {}, layerFilter, bodyFilter))
        return result;

    result.hit      = true;
    result.distance = hit.mFraction * maxDistance;

    // Hit position along the ray
    JPH::RVec3 hitPos = ray.GetPointOnRay(hit.mFraction);
    result.point = {
        static_cast<float>(hitPos.GetX()),
        static_cast<float>(hitPos.GetY()),
        static_cast<float>(hitPos.GetZ())
    };
    result.contact = result.point;

    // Surface normal via body lock
    {
        JPH::BodyLockRead lock(m_impl->physicsSystem.GetBodyLockInterface(), hit.mBodyID);
        if (lock.Succeeded())
        {
            const JPH::Body& body = lock.GetBody();
            JPH::Vec3 n = body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, hitPos);
            result.normal = { n.GetX(), n.GetY(), n.GetZ() };
            nameHit(m_impl->world, body, result);
        }
    }

    return result;
}

PhysicsWorld::RaycastHit PhysicsWorld::sphereCast(
    const glm::vec3& origin,
    const glm::vec3& direction,
    float            radius,
    float            maxDistance,
    uint32_t         ignoreEntityId,
    uint32_t         layerMask,
    std::span<const uint32_t> excluded) const
{
    QueryCharge budgetCharge(m_impl.get());
    if (!m_impl || !m_impl->initialized || radius <= 0.0f)
        return {};

    const JPH::Ref<JPH::Shape> sphere = new JPH::SphereShape(radius);
    return castShapeImpl(m_impl->physicsSystem, m_impl->world, sphere, origin, JPH::Quat::sIdentity(),
                         direction, maxDistance, ignoreEntityId, layerMask, excluded);
}

PhysicsWorld::RaycastHit PhysicsWorld::boxCast(
    const glm::vec3& origin,
    const glm::vec3& halfExtents,
    const glm::vec3& rotationEuler,
    const glm::vec3& direction,
    float            maxDistance,
    uint32_t         ignoreEntityId,
    uint32_t         layerMask,
    std::span<const uint32_t> excluded) const
{
    QueryCharge budgetCharge(m_impl.get());
    if (!m_impl || !m_impl->initialized ||
        halfExtents.x <= 0.0f || halfExtents.y <= 0.0f || halfExtents.z <= 0.0f)
        return {};

    // Jolt's own clamp (mConvexRadius = min(requested, smallest half extent))
    // makes the default safe for a box of any size, which is why nothing is
    // clamped here — and it is the same rounding a BOX COLLIDER on a body gets,
    // so a sweep with a body's extents behaves like that body.
    const JPH::Ref<JPH::Shape> box =
        new JPH::BoxShape(JPH::Vec3(halfExtents.x, halfExtents.y, halfExtents.z));
    return castShapeImpl(m_impl->physicsSystem, m_impl->world, box, origin, joltRotationOf(rotationEuler),
                         direction, maxDistance, ignoreEntityId, layerMask, excluded);
}

PhysicsWorld::RaycastHit PhysicsWorld::capsuleCast(
    const glm::vec3& origin,
    float            radius,
    float            height,
    const glm::vec3& rotationEuler,
    const glm::vec3& direction,
    float            maxDistance,
    uint32_t         ignoreEntityId,
    uint32_t         layerMask,
    std::span<const uint32_t> excluded) const
{
    QueryCharge budgetCharge(m_impl.get());
    if (!m_impl || !m_impl->initialized || radius <= 0.0f)
        return {};

    // Same arithmetic ColliderComponent's capsule is built with — full height
    // minus the two caps — except that Jolt asserts on a cylinder of zero
    // length, so a height that is all caps keeps a sliver rather than being
    // refused. What the caller drew is a sphere, and that is what they get.
    const float halfCylinder = std::max(1e-3f, height * 0.5f - radius);
    const JPH::Ref<JPH::Shape> capsule = new JPH::CapsuleShape(halfCylinder, radius);
    return castShapeImpl(m_impl->physicsSystem, m_impl->world, capsule, origin, joltRotationOf(rotationEuler),
                         direction, maxDistance, ignoreEntityId, layerMask, excluded);
}

std::vector<uint32_t> PhysicsWorld::overlapSphere(
    const glm::vec3& center,
    float            radius,
    uint32_t         ignoreEntityId,
    uint32_t         layerMask,
    std::span<const uint32_t> excluded) const
{
    QueryCharge budgetCharge(m_impl.get());
    if (!m_impl || !m_impl->initialized || radius <= 0.0f)
        return {};

    const JPH::Ref<JPH::Shape> sphere = new JPH::SphereShape(radius);
    return overlapShapeImpl(m_impl->physicsSystem, sphere,
                            JPH::RMat44::sTranslation(JPH::RVec3(center.x, center.y, center.z)),
                            ignoreEntityId, layerMask, excluded);
}

std::vector<uint32_t> PhysicsWorld::overlapBox(
    const glm::vec3& center,
    const glm::vec3& halfExtents,
    const glm::vec3& rotationEuler,
    uint32_t         ignoreEntityId,
    uint32_t         layerMask,
    std::span<const uint32_t> excluded) const
{
    QueryCharge budgetCharge(m_impl.get());
    if (!m_impl || !m_impl->initialized ||
        halfExtents.x <= 0.0f || halfExtents.y <= 0.0f || halfExtents.z <= 0.0f)
        return {};

    const JPH::Ref<JPH::Shape> box =
        new JPH::BoxShape(JPH::Vec3(halfExtents.x, halfExtents.y, halfExtents.z));
    return overlapShapeImpl(m_impl->physicsSystem, box,
                            JPH::RMat44::sRotationTranslation(
                                joltRotationOf(rotationEuler),
                                JPH::RVec3(center.x, center.y, center.z)),
                            ignoreEntityId, layerMask, excluded);
}

std::vector<uint32_t> PhysicsWorld::overlapCapsule(
    const glm::vec3& center,
    float            radius,
    float            height,
    const glm::vec3& rotationEuler,
    uint32_t         ignoreEntityId,
    uint32_t         layerMask,
    std::span<const uint32_t> excluded) const
{
    QueryCharge budgetCharge(m_impl.get());
    if (!m_impl || !m_impl->initialized || radius <= 0.0f)
        return {};

    const float halfCylinder = std::max(1e-3f, height * 0.5f - radius);
    const JPH::Ref<JPH::Shape> capsule = new JPH::CapsuleShape(halfCylinder, radius);
    return overlapShapeImpl(m_impl->physicsSystem, capsule,
                            JPH::RMat44::sRotationTranslation(
                                joltRotationOf(rotationEuler),
                                JPH::RVec3(center.x, center.y, center.z)),
                            ignoreEntityId, layerMask, excluded);
}

std::vector<PhysicsWorld::RaycastHit> PhysicsWorld::raycastAll(
    const glm::vec3& origin,
    const glm::vec3& direction,
    float            maxDistance,
    uint32_t         ignoreEntityId,
    uint32_t         layerMask,
    std::span<const uint32_t> excluded) const
{
    QueryCharge budgetCharge(m_impl.get());
    std::vector<RaycastHit> hits;
    if (!m_impl || !m_impl->initialized || maxDistance <= 0.0f)
        return hits;

    const float len = std::sqrt(direction.x * direction.x +
                                direction.y * direction.y +
                                direction.z * direction.z);
    if (len < 1e-6f)
        return hits;
    const glm::vec3 dir = direction / len;

    const JPH::RRayCast ray{
        JPH::RVec3(origin.x, origin.y, origin.z),
        JPH::Vec3(dir.x, dir.y, dir.z) * maxDistance
    };

    // Every default here is what the single-hit CastRay does implicitly (ignore
    // back faces, treat a convex shape as solid), so hits[0] is the hit raycast
    // would have returned for the same arguments — a promise the header makes.
    const JPH::RayCastSettings rayCastSettings;
    JPH::AllHitCollisionCollector<JPH::CastRayCollector> collector;
    const HEQueryFilter     bodyFilter(ignoreEntityId, /*skipSensors=*/false, excluded);
    const HELayerMaskFilter layerFilter(layerMask);

    m_impl->physicsSystem.GetNarrowPhaseQuery().CastRay(
        ray, rayCastSettings, collector, {}, layerFilter, bodyFilter);

    if (!collector.HadHit())
        return hits;

    // Jolt collects in whatever order the trees were walked. Nearest first is
    // the order every caller means by "what did the shot pass through".
    collector.Sort();

    std::unordered_set<uint32_t> seen;
    hits.reserve(collector.mHits.size());
    for (const JPH::RayCastResult& hit : collector.mHits)
    {
        RaycastHit out;
        out.hit      = true;
        out.distance = hit.mFraction * maxDistance;

        const JPH::RVec3 hitPos = ray.GetPointOnRay(hit.mFraction);
        out.point = {
            static_cast<float>(hitPos.GetX()),
            static_cast<float>(hitPos.GetY()),
            static_cast<float>(hitPos.GetZ())
        };
        out.contact = out.point;

        {
            JPH::BodyLockRead lock(m_impl->physicsSystem.GetBodyLockInterface(), hit.mBodyID);
            if (!lock.Succeeded())
                continue;   // the body went away between the query and the lock
            const JPH::Body& body = lock.GetBody();
            const JPH::Vec3  n = body.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, hitPos);
            out.normal = { n.GetX(), n.GetY(), n.GetZ() };
            nameHit(m_impl->world, body, out);
        }

        // One entry per entity, and the sort above means the one kept is the
        // nearest. A mesh reports its near face and its far face as two hits of
        // the same body, and "the bullet went through the house twice" is not an
        // answer anybody asked for.
        if (seen.insert(out.entityId).second)
            hits.push_back(out);
    }

    return hits;
}

bool PhysicsWorld::addForce(uint32_t entityId, const glm::vec3& force)
{
    if (!m_impl) return false;

    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    const BodyTarget target = bodyTarget(m_impl->entityToBody, bodyInterface, entityId);
    if (!target.dynamic)
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0, "addForce on entity %u did nothing: %s",
                        entityId, target.exists ? kNotDynamicReason : kNoBodyReason);
        return false;
    }
    bodyInterface.AddForce(target.id, JPH::Vec3(force.x, force.y, force.z));
    return true;
}

bool PhysicsWorld::addImpulse(uint32_t entityId, const glm::vec3& impulse)
{
    if (!m_impl) return false;

    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    const BodyTarget target = bodyTarget(m_impl->entityToBody, bodyInterface, entityId);
    if (!target.dynamic)
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0, "addImpulse on entity %u did nothing: %s",
                        entityId, target.exists ? kNotDynamicReason : kNoBodyReason);
        return false;
    }
    bodyInterface.AddImpulse(target.id, JPH::Vec3(impulse.x, impulse.y, impulse.z));
    return true;
}

bool PhysicsWorld::addTorque(uint32_t entityId, const glm::vec3& torque)
{
    if (!m_impl) return false;

    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    const BodyTarget target = bodyTarget(m_impl->entityToBody, bodyInterface, entityId);
    if (!target.dynamic)
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0, "addTorque on entity %u did nothing: %s",
                        entityId, target.exists ? kNotDynamicReason : kNoBodyReason);
        return false;
    }
    bodyInterface.AddTorque(target.id, JPH::Vec3(torque.x, torque.y, torque.z));
    return true;
}

bool PhysicsWorld::addForceAtPosition(uint32_t entityId, const glm::vec3& force,
                                      const glm::vec3& worldPosition)
{
    if (!m_impl) return false;

    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    const BodyTarget target = bodyTarget(m_impl->entityToBody, bodyInterface, entityId);
    if (!target.dynamic)
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0, "addForceAtPosition on entity %u did nothing: %s",
                        entityId, target.exists ? kNotDynamicReason : kNoBodyReason);
        return false;
    }
    bodyInterface.AddForce(target.id, JPH::Vec3(force.x, force.y, force.z),
                           JPH::RVec3(worldPosition.x, worldPosition.y, worldPosition.z));
    return true;
}

bool PhysicsWorld::addImpulseAtPosition(uint32_t entityId, const glm::vec3& impulse,
                                        const glm::vec3& worldPosition)
{
    if (!m_impl) return false;

    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    const BodyTarget target = bodyTarget(m_impl->entityToBody, bodyInterface, entityId);
    if (!target.dynamic)
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0, "addImpulseAtPosition on entity %u did nothing: %s",
                        entityId, target.exists ? kNotDynamicReason : kNoBodyReason);
        return false;
    }
    bodyInterface.AddImpulse(target.id, JPH::Vec3(impulse.x, impulse.y, impulse.z),
                             JPH::RVec3(worldPosition.x, worldPosition.y, worldPosition.z));
    return true;
}

bool PhysicsWorld::setVelocity(uint32_t entityId, const glm::vec3& velocity)
{
    if (!m_impl) return false;

    // The character first — see the header for why the two representations
    // share one call and why this order is the one that changes nothing.
    const auto character = m_impl->entityToCharacter.find(entityId);
    if (character != m_impl->entityToCharacter.end())
    {
        character->second->SetLinearVelocity(JPH::Vec3(velocity.x, velocity.y, velocity.z));
        return true;
    }

    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    const BodyTarget target = bodyTarget(m_impl->entityToBody, bodyInterface, entityId);
    if (!target.movable)
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0, "setVelocity on entity %u did nothing: %s",
                        entityId,
                        target.exists ? "its rigid body is Static, which never moves"
                                      : kNoBodyReason);
        return false;
    }
    // Jolt wakes the body here as long as the velocity is not near zero, which
    // is the rule we want: a body told to stand still may stay asleep, a
    // sleeping crate handed a real velocity starts moving.
    bodyInterface.SetLinearVelocity(target.id, JPH::Vec3(velocity.x, velocity.y, velocity.z));
    return true;
}

glm::vec3 PhysicsWorld::getVelocity(uint32_t entityId) const
{
    if (!m_impl) return glm::vec3(0.0f);

    const auto character = m_impl->entityToCharacter.find(entityId);
    if (character != m_impl->entityToCharacter.end())
    {
        const JPH::Vec3 v = character->second->GetLinearVelocity();
        return { v.GetX(), v.GetY(), v.GetZ() };
    }

    const auto body = m_impl->entityToBody.find(entityId);
    if (body == m_impl->entityToBody.end())
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0, "getVelocity on entity %u reads zero: %s",
                        entityId, kNoBodyReason);
        return glm::vec3(0.0f);
    }
    // A static body answers zero without complaint: that is its true velocity,
    // not a lookup that failed.
    const JPH::Vec3 v = m_impl->physicsSystem.GetBodyInterface().GetLinearVelocity(body->second);
    return { v.GetX(), v.GetY(), v.GetZ() };
}

bool PhysicsWorld::setAngularVelocity(uint32_t entityId, const glm::vec3& angularVelocity)
{
    if (!m_impl) return false;

    // No character branch, unlike setVelocity: a CharacterVirtual has no spin to
    // set. An entity that carries both a controller and a kinematic proxy body
    // gets the spin on the body, which is the only thing that can hold one.
    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    const BodyTarget target = bodyTarget(m_impl->entityToBody, bodyInterface, entityId);
    if (!target.movable)
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0, "setAngularVelocity on entity %u did nothing: %s",
                        entityId,
                        target.exists ? "its rigid body is Static, which never turns"
                                      : kNoBodyReason);
        return false;
    }
    bodyInterface.SetAngularVelocity(
        target.id, JPH::Vec3(angularVelocity.x, angularVelocity.y, angularVelocity.z));
    return true;
}

glm::vec3 PhysicsWorld::getAngularVelocity(uint32_t entityId) const
{
    if (!m_impl) return glm::vec3(0.0f);

    const auto body = m_impl->entityToBody.find(entityId);
    if (body == m_impl->entityToBody.end())
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0, "getAngularVelocity on entity %u reads zero: %s",
                        entityId, kNoBodyReason);
        return glm::vec3(0.0f);
    }
    const JPH::Vec3 v = m_impl->physicsSystem.GetBodyInterface().GetAngularVelocity(body->second);
    return { v.GetX(), v.GetY(), v.GetZ() };
}

void PhysicsWorld::setCharacterVelocity(uint32_t entityId, const glm::vec3& velocity)
{
    if (!m_impl) return;
    auto it = m_impl->entityToCharacter.find(entityId);
    if (it != m_impl->entityToCharacter.end())
        it->second->SetLinearVelocity(JPH::Vec3(velocity.x, velocity.y, velocity.z));
}

bool PhysicsWorld::isCharacterGrounded(uint32_t entityId) const
{
    if (!m_impl) return false;
    auto it = m_impl->entityToCharacter.find(entityId);
    if (it == m_impl->entityToCharacter.end()) return false;
    return it->second->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
}

PhysicsWorld::RaycastHit PhysicsWorld::characterGround(uint32_t entityId) const
{
    RaycastHit ground;
    if (!m_impl) return ground;
    const auto it = m_impl->entityToCharacter.find(entityId);
    if (it == m_impl->entityToCharacter.end() || !isOnGround(*it->second)) return ground;

    // Removed since the step that found it: there is no ground there any more.
    JPH::BodyLockRead lock(m_impl->physicsSystem.GetBodyLockInterface(), it->second->GetGroundBodyID());
    if (!lock.Succeeded()) return ground;

    const JPH::RVec3 p = it->second->GetGroundPosition();
    const JPH::Vec3  n = it->second->GetGroundNormal();
    ground.hit    = true;
    ground.point  = { static_cast<float>(p.GetX()), static_cast<float>(p.GetY()), static_cast<float>(p.GetZ()) };
    ground.normal = { n.GetX(), n.GetY(), n.GetZ() };
    ground.contact = ground.point;
    nameHit(m_impl->world, lock.GetBody(), ground);
    return ground;
}

bool PhysicsWorld::jumpCharacter(uint32_t entityId)
{
    if (!m_impl)
        return false;

    // The authored speed, read at the moment of the jump: retuning jumpSpeed
    // during play then lands on the next jump instead of on the next scene load.
    const CharacterControllerComponent* cc = characterComponentOf(m_impl->world, entityId);
    if (!cc)
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0,
                        "Gameplay.Locomotion.jump on entity %u did nothing: %s",
                        entityId, kNoCharacterReason);
        return false;
    }
    return jumpCharacter(entityId, cc->jumpSpeed);
}

bool PhysicsWorld::jumpCharacter(uint32_t entityId, float speed)
{
    if (!m_impl)
        return false;

    const auto characterIt = m_impl->entityToCharacter.find(entityId);
    if (characterIt == m_impl->entityToCharacter.end())
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0,
                        "Gameplay.Locomotion.jump on entity %u did nothing: %s",
                        entityId, kNoCharacterReason);
        return false;
    }

    // The component is where the ground answer and the velocity mirror live, so
    // without it there is no jump to speak of — see the header.
    CharacterControllerComponent* cc = characterComponentOf(m_impl->world, entityId);
    if (!cc)
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0,
                        "Gameplay.Locomotion.jump on entity %u did nothing: %s",
                        entityId, kNoCharacterReason);
        return false;
    }

    // Written as !(> 0) so a NaN speed is refused here rather than poisoning the
    // character's velocity for the rest of the session.
    if (!(speed > 0.0f))
    {
        HE_LOG_THROTTLE(Physics, Warning, 5.0,
                        "Gameplay.Locomotion.jump on entity %u did nothing: a jump speed of %.2f m/s "
                        "is not upward — give CharacterControllerComponent::jumpSpeed (or "
                        "the speed passed to Gameplay.Locomotion.jump) a positive value",
                        entityId, static_cast<double>(speed));
        return false;
    }

    // The gate, from the component rather than from Jolt's live ground state, so
    // that the answer a script gets from Gameplay.Movement.isGrounded is literally the one
    // used here. Plus the coyote grace, which is only reachable while airborne.
    //
    // A refusal in mid-air is NOT logged: it is the normal answer to a jump
    // button pressed while falling, and a held button would ask sixty times a
    // second.
    if (!cc->isGrounded && cc->airTime >= kCoyoteWindow)
        return false;

    // REPLACE the vertical velocity, never add to it: a jump has one height, and
    // adding would make it depend on whether the character happened to be rising
    // off a ramp or already sinking. Horizontal motion is untouched, so a running
    // jump keeps its run.
    //
    // The speed is relative to the ground it leaves, like all of a character's
    // velocity: step() adds the ground's own, so a jump from a rising lift is as
    // high above the lift as one from the floor is above the floor.
    //
    // Nothing here undoes the jump before it is simulated: step() clears only a
    // DOWNWARD speed from a character that stands, and subtracts no gravity from
    // it, so the first step gets the full speed.
    JPH::CharacterVirtual& character = *characterIt->second;
    JPH::Vec3              vel       = character.GetLinearVelocity();
    vel.SetY(speed);
    character.SetLinearVelocity(vel);

    // The mirror, and the credit. isGrounded goes false a step early on purpose:
    // it is about to be true anyway, it lets the same frame's animation react,
    // and it closes the double-fire a frame that owes no physics step would
    // otherwise open (jump twice, hear the sound twice, rise once). The one cost
    // is a frame of "airborne" for a jump into a low ceiling, which the next step
    // corrects.
    cc->velocity   = { vel.GetX(), vel.GetY(), vel.GetZ() };
    cc->isGrounded = false;
    cc->airTime    = kCoyoteWindow;

    // The kinematic collision proxy needs nothing from here: step() drags it to
    // wherever the character ends up, so it follows the jump by construction.
    return true;
}

void PhysicsWorld::setGravity(const glm::vec3& gravity)
{
    if (!m_impl) return;
    m_impl->physicsSystem.SetGravity(JPH::Vec3(gravity.x, gravity.y, gravity.z));

    // Wake everything that had settled. Gravity is read per step from the
    // system, but a sleeping body is not stepped at all — so without this,
    // flipping gravity leaves every crate that had come to rest hanging in the
    // air until something else happens to touch it.
    //
    // Except a body the region hold has out of the broad phase: it is woken when
    // the hold lets it back in.
    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    for (const auto& entry : m_impl->entityToBody)
        if (bodyInterface.GetMotionType(entry.second) != JPH::EMotionType::Static
            && !m_impl->heldBodies.count(entry.first))
            bodyInterface.ActivateBody(entry.second);
}

glm::vec3 PhysicsWorld::gravity() const
{
    if (!m_impl) return glm::vec3(0.0f);
    const JPH::Vec3 g = m_impl->physicsSystem.GetGravity();
    return { g.GetX(), g.GetY(), g.GetZ() };
}

std::vector<PhysicsWorld::CollisionEvent> PhysicsWorld::pollCollisionEnter()
{
    if (!m_impl) return {};
    return m_impl->contactListener.pollEntered();
}

std::vector<PhysicsWorld::CollisionEvent> PhysicsWorld::pollCollisionExit()
{
    if (!m_impl) return {};
    return m_impl->contactListener.pollExited();
}

std::vector<PhysicsWorld::CollisionEvent> PhysicsWorld::pollOverlapEnter()
{
    if (!m_impl) return {};
    return m_impl->contactListener.pollOverlapEntered();
}

std::vector<PhysicsWorld::CollisionEvent> PhysicsWorld::pollOverlapExit()
{
    if (!m_impl) return {};
    return m_impl->contactListener.pollOverlapExited();
}

void PhysicsWorld::clear()
{
    if (!m_impl)
        return;

    if (!m_impl->entityToBody.empty() || !m_impl->entityToCharacter.empty())
        HE_LOG_DEBUG(Physics, "Clearing physics world: %zu body/-ies, %zu character(s)",
                     m_impl->entityToBody.size(), m_impl->entityToCharacter.size());

    // Every constraint before every body, and not one body earlier: a constraint
    // holds Body pointers, so destroying the bodies out from under the solver
    // and only then removing the constraints is a use-after-free with nothing to
    // announce it.
    for (auto& [owner, record] : m_impl->joints)
        m_impl->physicsSystem.RemoveConstraint(record.constraint);
    m_impl->joints.clear();
    m_impl->pendingJoints.clear();
    // The contact exemptions go with them; contactListener.reset() below drops
    // the whole set in one go, which is why the per-joint detachJoint is not
    // used here. The queue of broken joints goes too: an event nobody drained is
    // about a scene that no longer exists.
    m_impl->brokenJoints.clear();

    // Same Remove-then-Destroy pair removeEntity() uses, in bulk. The per-entity
    // contact purge is skipped because reset() below drops the whole table at
    // once — one pass instead of one scan per body.
    auto& bodyInterface = m_impl->physicsSystem.GetBodyInterface();
    for (auto& [entityId, bodyId] : m_impl->entityToBody)
    {
        bodyInterface.RemoveBody(bodyId);
        bodyInterface.DestroyBody(bodyId);
    }
    for (auto& [key, bodyId] : m_impl->groundFields)
    {
        bodyInterface.RemoveBody(bodyId);
        bodyInterface.DestroyBody(bodyId);
    }
    m_impl->groundFields.clear();
    m_impl->entityToBody.clear();
    m_impl->writeBackMemo.clear();
    m_impl->entityToCharacter.clear();
    m_impl->characterLayer.clear();
    // What the hold knew about those bodies goes with them. The TEST stays: it is
    // set up once for the world, like the collision matrix, and a world that is
    // initialised again keeps asking it.
    m_impl->dynamicBodies.clear();
    m_impl->heldBodies.clear();
    m_impl->heldCharacters.clear();
    // The water's clock starts over with the world, and what it knew of the bodies
    // (and of the landscapes: their components may be gone) goes with them.
    m_impl->simTime = 0.0;
    m_impl->waterIndex = HE::water::WaterIndex{};
    m_impl->waterOwed.clear();
    m_impl->waterTrack.clear();
    m_impl->waterEvents.clear();    // about a scene that no longer exists
    m_impl->waterNoSleep.clear();   // the bodies they belonged to were just destroyed
    m_impl->waterScratch.clear();
    // The rings belong to the world that raised them: a scene swapped or stopped must not
    // leave them standing on the next one's lake.
    m_impl->ripples.clear();
    m_impl->waterTrailAt.clear();
    // After the bodies are gone: drop the contact bookkeeping, otherwise the
    // OnContactRemoved callbacks Jolt fires for them would emit exit events
    // referring to entities that no longer exist.
    m_impl->contactListener.reset();
    m_impl->initialized = false;
    // The world pointer goes too: clear() is what runs when a scene is torn down
    // or swapped, and a stale HorizonWorld* is the classic dangling read.
    m_impl->world = nullptr;
}
