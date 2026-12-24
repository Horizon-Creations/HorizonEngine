#include "doctest.h"

#include "../src/HE_Editor/CollabController.h"
#include "../src/HE_Editor/CollabDocSync.h"
#include "../src/HE_Editor/EditorAssetTypeCache.h"
#include "../src/HE_Editor/NotificationStore.h"
#include "../src/HE_Editor/StructuralSync.h"

#include <ContentManager/HAsset.h>
#include <Types/UUID.h>

#include <HorizonCode/HorizonCode.h>
#include <Platform/PathSafety.h>
#include <UIWidget/UIWidgetTree.h>

#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/HorizonScene.h>

#include "TestFsUtil.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <thread>

// ─── Editor ↔ network integration ────────────────────────────────────────────
// The unit tests in test_net_collab.cpp exercise the protocol against a fake
// state provider. These drive the REAL path the editor uses: two CollabControllers
// over actual TCP, with SceneSerializer moving genuine HorizonWorld content
// between them. That is the seam a fake can never cover — a scene that
// serializes but fails to reload, or a snapshot merged into the joiner's world
// instead of replacing it, would pass every protocol test and still be broken.

namespace fs = std::filesystem;

namespace {

// Drive both ends until `done` or the deadline. Sockets are asynchronous, so
// nothing here may be assumed to have happened without pumping.
template <typename Fn>
bool pumpUntil(CollabController& host, CollabController& client, Fn done,
               std::chrono::milliseconds timeout = std::chrono::seconds(10)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::uint64_t now = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        host.update(now);
        client.update(now);
        if (done()) return true;
        now += 16;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    host.update(now);
    client.update(now);
    return done();
}

std::size_t countEntities(HorizonWorld& world) {
    std::size_t n = 0;
    world.registry().view<entt::entity>().each([&](auto) { ++n; });
    return n;
}

} // namespace

TEST_CASE("CollabController: hosting opens a port and produces a join code")
{
    CollabController host;
    HorizonWorld world;
    host.setWorld(&world);

    REQUIRE(host.startHosting(0, "Anna"));   // 0 = OS picks a free port
    CHECK(host.status() == CollabController::Status::Hosting);
    CHECK(host.isHost());
    CHECK(host.port() != 0);
    CHECK_FALSE(host.localAddress().empty());

    // Machine-generated, not user-chosen: a weak passphrase would be
    // brute-forceable offline from a captured handshake.
    CHECK(host.joinCode().size() >= 16);

    host.leave();
    CHECK(host.status() == CollabController::Status::Idle);
    CHECK_FALSE(host.active());
}

TEST_CASE("CollabController: a joiner receives the host's actual scene")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");
    hostWorld.createEntity("Camera");
    hostWorld.createEntity("Sun");
    const std::size_t hostCount = countEntities(hostWorld);
    REQUIRE(hostCount >= 3);

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);

    bool worldReplaced = false;
    client.onWorldReplaced([&] { worldReplaced = true; });
    // The "about to clear" hook runs first, while the joiner's old content still
    // stands (RvtLandscape detaches there, before clear() recycles entity ids).
    clientWorld.createEntity("LocalOnly");
    const std::size_t localCount = countEntities(clientWorld);
    int replacingCalls = 0;
    std::size_t countAtReplacing = 0;
    bool replacedAlreadyDone = true;
    client.onWorldReplacing([&] {
        ++replacingCalls;
        countAtReplacing = countEntities(clientWorld);
        replacedAlreadyDone = worldReplaced;
    });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));

    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    CHECK(replacingCalls == 1);
    CHECK(countAtReplacing == localCount);
    CHECK_FALSE(replacedAlreadyDone);

    // The scene really crossed the wire and deserialized.
    CHECK(countEntities(clientWorld) == hostCount);

    // The editor must be told, or its selection and undo stack would still refer
    // to entities from the world that was just thrown away.
    CHECK(worldReplaced);

    // Both sides agree on who is present.
    CHECK(host.participants().size() == 2);
    CHECK(client.participants().size() == 2);
}

TEST_CASE("CollabController: joining replaces the local scene rather than merging into it")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("HostOnly");
    const std::size_t hostCount = countEntities(hostWorld);

    // The joiner already has unrelated content open.
    HorizonWorld clientWorld;
    clientWorld.createEntity("ClientA");
    clientWorld.createEntity("ClientB");
    clientWorld.createEntity("ClientC");
    REQUIRE(countEntities(clientWorld) > hostCount);

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    CollabController client;
    client.setWorld(&clientWorld);
    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));

    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    // SceneSerializer::loadFromMemory merges by design, so the controller has to
    // clear first. Without that the joiner would silently end up with both
    // scenes stacked on top of each other.
    CHECK(countEntities(clientWorld) == hostCount);
}

TEST_CASE("CollabController: a wrong join code never establishes a session")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Secret");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    // A fresh world is not empty — it already carries its root entity — so the
    // meaningful assertion is that the count does not change, not that it is 0.
    const std::size_t before = countEntities(clientWorld);

    CollabController client;
    client.setWorld(&clientWorld);
    REQUIRE(client.joinSession("127.0.0.1", host.port(), "WRONG-CODE-ENTIRELY", "Intruder"));

    // Give it ample time to fail rather than merely be slow.
    pumpUntil(host, client, [] { return false; }, std::chrono::seconds(3));

    CHECK(client.status() != CollabController::Status::Joined);
    CHECK(countEntities(clientWorld) == before);   // the scene never transferred
    CHECK(host.participants().size() == 1);        // nobody was admitted
}

TEST_CASE("CollabController: an empty host scene still completes the join")
{
    HorizonWorld hostWorld;            // brand-new project, nothing in it
    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    clientWorld.createEntity("Leftover");
    CollabController client;
    client.setWorld(&clientWorld);
    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));

    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    // An empty snapshot is a legitimate state, and clearing is then the whole job.
    CHECK(countEntities(clientWorld) == countEntities(hostWorld));
}

TEST_CASE("CollabController: leaving tears the session down on both sides")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");
    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    client.leave();
    CHECK_FALSE(client.active());

    // The host notices the peer is gone and drops it from the roster.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::uint64_t now = 0;
    while (std::chrono::steady_clock::now() < deadline && host.participants().size() > 1) {
        host.update(now);
        now += 16;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(host.participants().size() == 1);
}

TEST_CASE("CollabController: hosting without a world refuses joins instead of sharing nothing")
{
    CollabController host;   // deliberately no world set
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    clientWorld.createEntity("Existing");
    const std::size_t before = countEntities(clientWorld);

    CollabController client;
    client.setWorld(&clientWorld);
    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));

    pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Failed;
    }, std::chrono::seconds(5));

    // Admitting the peer would leave it believing it shares a scene it never got.
    CHECK(client.status() != CollabController::Status::Joined);
    CHECK(countEntities(clientWorld) == before);   // local scene untouched
}

// ─── Component replication through the real serializer ───────────────────────
// The protocol tests use opaque blobs; these check the part a fake can never
// cover — that arbitrary component state survives serialize → wire → apply on a
// genuine HorizonWorld.

TEST_CASE("CollabController: recycled host handles still address the right entity")
{
    // The field bug this pins down: the host edits its scene BEFORE hosting —
    // deletions leave recycled, version-bearing entt handles — and the client's
    // fresh deserialize numbers the same entities differently. Handle-keyed
    // subjects then miss silently ("changes only partly sync"). Uuid-derived
    // subjects must keep addressing the right entity regardless of either
    // side's allocator history.
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");
    const Entity doomed = hostWorld.createEntity("Doomed");
    hostWorld.destroyEntity(doomed);
    const Entity target = hostWorld.createEntity("Target");   // recycles the slot
    // entt encodes a version in the handle, so this is now a handle a fresh
    // deserialize can never produce for this entity.

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);

    // Wire the client the way the editor does.
    std::uint32_t gotTransformFor = 0;
    float gotX = 0.0f;
    client.onRemoteTransform([&](std::uint64_t handle, const float pos[3],
                                 const float[3], const float[3]) {
        gotTransformFor = static_cast<std::uint32_t>(handle);
        gotX = pos[0];
    });
    std::uint32_t gotComponentsFor = 0;
    client.onRemoteComponents([&](std::uint32_t handle, const std::vector<std::uint8_t>& blob) {
        gotComponentsFor = handle;
        SceneSerializer s;
        s.applyEntityComponents(clientWorld, static_cast<Entity>(handle), blob);
    });
    client.onWorldReplaced([&] { client.seedNetIds(); });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    // The host edits "Target": take the lock (selection), move it, rename it.
    const auto targetHandle = static_cast<std::uint32_t>(entt::to_integral(target));
    const std::uint64_t subject = host.subjectFor(targetHandle);
    host.followSelection(subject);
    REQUIRE(pumpUntil(host, client, [&] { return host.ownsLock(subject); }));

    const float p[3] = { 42.0f, 0.0f, 0.0f };
    const float r[3] = { 0.0f, 0.0f, 0.0f };
    const float sc[3] = { 1.0f, 1.0f, 1.0f };
    std::uint64_t now = 1;
    REQUIRE(pumpUntil(host, client, [&] {
        host.publishTransform(subject, p, r, sc, now); now += 200;
        return gotTransformFor != 0;
    }));
    CHECK(gotX == doctest::Approx(42.0f));

    // The client applied it to the entity that IS "Target" over there — found
    // by identity, not by trusting the host's handle bits.
    auto& creg = clientWorld.registry();
    const auto clientEntity = static_cast<Entity>(static_cast<entt::id_type>(gotTransformFor));
    REQUIRE(creg.valid(clientEntity));
    REQUIRE(creg.all_of<NameComponent>(clientEntity));
    CHECK(creg.get<NameComponent>(clientEntity).name == "Target");

    // Components too — the path that previously required a structural
    // announcement no pre-session entity ever got.
    hostWorld.registry().get<NameComponent>(target).name = "Renamed";
    SceneSerializer ser;
    const auto blob = ser.serializeEntityComponents(hostWorld, target);
    REQUIRE_FALSE(blob.empty());
    REQUIRE(pumpUntil(host, client, [&] {
        host.publishComponents(targetHandle, blob);
        return gotComponentsFor != 0;
    }));
    CHECK(creg.get<NameComponent>(clientEntity).name == "Renamed");
}

TEST_CASE("CollabController: a replicated create keeps its identity on every peer")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Existing");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });
    client.onRemoteCreate([&](std::uint32_t parentHandle,
                              const std::vector<std::uint8_t>& blob) -> std::uint32_t {
        SceneSerializer s;
        const Entity parent = parentHandle
            ? static_cast<Entity>(static_cast<entt::id_type>(parentHandle)) : entt::null;
        const Entity created = s.instantiatePrefab(clientWorld, blob, parent,
                                                   /*preserveIds=*/true);
        return created == entt::null
            ? 0u : static_cast<std::uint32_t>(entt::to_integral(created));
    });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    // Host creates a fresh entity mid-session and announces it.
    const Entity fresh = hostWorld.createEntity("Fresh");
    SceneSerializer ser;
    const auto blob = ser.serializeSubtree(hostWorld, fresh);
    REQUIRE_FALSE(blob.empty());
    const auto freshHandle = static_cast<std::uint32_t>(entt::to_integral(fresh));

    const std::size_t before = countEntities(clientWorld);
    REQUIRE(pumpUntil(host, client, [&] {
        host.publishCreate(freshHandle, 0, blob);
        return countEntities(clientWorld) > before;
    }));

    // Same wire identity on both sides: the subject the HOST derives for the
    // entity resolves on the CLIENT — which only holds if instantiation kept
    // the uuid instead of minting a new one.
    const std::uint64_t subject = host.subjectFor(freshHandle);
    CHECK(client.entityForNetId(subject) != 0);
}

TEST_CASE("CollabController: asset locks are lazy, visible to peers, and releasable")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    const std::string asset = "Content/Graphs/Door.hcode";

    // Nothing is locked by merely being open — locks come from edits.
    CHECK_FALSE(host.assetLockedByOther(asset));
    CHECK_FALSE(client.assetLockedByOther(asset));

    // The host starts editing: lock requested, granted, and REPLICATED — the
    // client's editor must know before its user tries to type into the same
    // graph, that is the entire point of the table.
    host.requestAssetLock(asset);
    REQUIRE(pumpUntil(host, client, [&] { return host.ownsAssetLock(asset); }));
    REQUIRE(pumpUntil(host, client, [&] { return client.assetLockedByOther(asset); }));

    const HE::Net::LockInfo* info = client.assetLockInfo(asset);
    REQUIRE(info != nullptr);
    CHECK(info->ownerName == "Anna");

    // While the table already SHOWS the other holder, a request is not even
    // sent — the short-circuit is the synchronous common case.
    client.requestAssetLock(asset);
    CHECK_FALSE(client.ownsAssetLock(asset));

    // Tab closed on the host: released, and the client may edit.
    host.releaseAssetLock(asset);
    REQUIRE(pumpUntil(host, client, [&] { return !client.assetLockedByOther(asset); }));
    client.requestAssetLock(asset);
    REQUIRE(pumpUntil(host, client, [&] { return client.ownsAssetLock(asset); }));
    client.releaseAssetLock(asset);
    REQUIRE(pumpUntil(host, client, [&] { return !host.assetLockedByOther(asset); }));
}

TEST_CASE("CollabController: losing the asset-lock race fires the deny handler")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    const std::string asset = "Content/Graphs/Door.hcode";

    bool denied = false;
    client.onAssetLockDenied([&](const std::string& p) { denied = p == asset; });

    // Both sides start editing within one round trip of each other — neither
    // lock table shows anything yet, so both requests go out. The host is the
    // authority and wins; the client's optimistic edits must be rolled back,
    // which is exactly what the deny handler is for.
    host.requestAssetLock(asset);
    client.requestAssetLock(asset);

    REQUIRE(pumpUntil(host, client, [&] { return denied; }));
    CHECK(host.ownsAssetLock(asset));
    CHECK_FALSE(client.ownsAssetLock(asset));
    // The denied path is no longer tracked as held-or-pending.
    CHECK(client.heldAssetLocks().empty());
}

TEST_CASE("CollabController: opening an editor asks the host, and waits for the answer")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    using EditState = CollabController::AssetEditState;
    const std::string asset = "Content/Graphs/Door.hcode";

    // Nothing asked yet: the tab must NOT assume it may edit.
    CHECK(client.assetEditState(asset) == EditState::Unknown);
    CHECK_FALSE(client.beginAssetEdit(asset));

    // Opening the tab asks the host. Until it answers the tab stays read-only —
    // that window is precisely the race this replaces.
    client.beginAssetEditSession(asset);
    REQUIRE(pumpUntil(host, client, [&] {
        return client.assetEditState(asset) == EditState::Editable;
    }));

    // The first edit claims it, and now it is a confirmation rather than a race.
    CHECK(client.beginAssetEdit(asset));
    REQUIRE(pumpUntil(host, client, [&] { return client.ownsAssetLock(asset); }));
    CHECK(client.assetEditState(asset) == EditState::Owned);
}

TEST_CASE("CollabController: a tab opened on a locked asset is told so by the host")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    using EditState = CollabController::AssetEditState;
    const std::string asset = "Content/Graphs/Door.hcode";

    host.requestAssetLock(asset);
    REQUIRE(pumpUntil(host, client, [&] { return host.ownsAssetLock(asset); }));

    client.beginAssetEditSession(asset);
    REQUIRE(pumpUntil(host, client, [&] {
        return client.assetEditState(asset) == EditState::HeldByOther;
    }));
    CHECK_FALSE(client.beginAssetEdit(asset));

    // The live table wins while it still shows a holder: it is the most recent
    // thing this peer knows, and it is what flips an already-open tab to
    // read-only the moment someone else claims the asset.
    host.releaseAssetLock(asset);
    REQUIRE(pumpUntil(host, client, [&] { return !client.assetLockedByOther(asset); }));

    // Closing and reopening asks the host again rather than trusting an answer
    // from whenever the tab happened to be opened.
    client.forgetAssetEditSession(asset);
    CHECK(client.assetEditState(asset) == EditState::Unknown);
    client.beginAssetEditSession(asset);
    REQUIRE(pumpUntil(host, client, [&] {
        return client.assetEditState(asset) == EditState::Editable;
    }));
}

TEST_CASE("CollabController: the host answers its own open without a round trip")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    using EditState = CollabController::AssetEditState;
    const std::string asset = "Content/Graphs/Door.hcode";

    // No pump: the host IS the lock table, so a tab opening there must not sit
    // read-only waiting for a message it would be sending to itself.
    host.beginAssetEditSession(asset);
    CHECK(host.assetEditState(asset) == EditState::Editable);
    CHECK(host.beginAssetEdit(asset));
}

TEST_CASE("CollabController: document deltas need the lock and reach the peer")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    const std::string asset = "Content/Graphs/Door.hcode";

    std::string gotPath;
    std::vector<HE::Net::CollabSession::DocDelta> gotBatch;
    client.onRemoteDocDeltas([&](const std::string& p,
                                 const std::vector<HE::Net::CollabSession::DocDelta>& b) {
        gotPath = p; gotBatch = b;
    });

    HE::Net::CollabSession::DocDelta d;
    d.kind = 0; d.op = 0; d.itemId = 5; d.json = R"({"id":5,"type":"Print"})";
    const std::vector<HE::Net::CollabSession::DocDelta> batch{ d };

    // Without the lock nothing goes out — an editor that skipped its own gate
    // must not be able to rewrite a document someone else owns.
    CHECK_FALSE(host.publishDocDeltas(asset, batch));

    host.requestAssetLock(asset);
    REQUIRE(pumpUntil(host, client, [&] { return host.ownsAssetLock(asset); }));

    CHECK(host.publishDocDeltas(asset, batch));
    REQUIRE(pumpUntil(host, client, [&] { return !gotBatch.empty(); }));
    CHECK(gotPath == asset);
    REQUIRE(gotBatch.size() == 1);
    CHECK(gotBatch[0].itemId == 5);
}

// ─── The whole live-editing pipeline, end to end ─────────────────────────────
// Two editors over a real socket, driving REAL documents through every stage the
// running editor uses: open → host lock query → first edit claims → diff →
// publish → receive → apply. The unit tests cover each stage; this is the one
// that would catch them being wired together wrongly.

namespace {

// What EditorApplication does per frame for one open tab, without the ImGui.
struct FakeTab {
    std::string                path;
    CollabDocSync::DocMirror   mirror;
    CollabController*          peer = nullptr;

    void open() { peer->beginAssetEditSession(path); }

    // Diff whatever the adapter sees and publish it, exactly as
    // EditorApplication::publishDocDeltas does.
    bool publish(CollabDocSync::IDocAdapter& doc, CollabDocSync::Scope scope) {
        if (!peer->ownsAssetLock(path)) {
            CollabDocSync::seed(doc, mirror, scope);   // watching, not editing
            return false;
        }
        std::vector<HE::Net::CollabSession::DocDelta> batch;
        CollabDocSync::diffInto(doc, mirror, scope, batch);
        if (batch.empty()) return false;
        return peer->publishDocDeltas(path, batch);
    }
};

} // namespace

TEST_CASE("Live sync: a HorizonCode graph edit reaches the peer node by node")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    const std::string asset = "Content/Scripts/Door.hasset";

    // Both open the same graph, starting from the same content.
    HorizonCode::Graph hostGraph, clientGraph;
    FakeTab hostTab{ asset, {}, &host };
    FakeTab clientTab{ asset, {}, &client };
    hostTab.open();
    clientTab.open();

    // The receiving side applies into its own live document.
    client.onRemoteDocDeltas([&](const std::string& p,
                                 const std::vector<HE::Net::CollabSession::DocDelta>& b) {
        REQUIRE(p == asset);
        auto doc = CollabDocSync::forHorizonCodeGraph(clientGraph);
        CollabDocSync::applyDeltas(*doc, clientTab.mirror,
                                   CollabDocSync::Scope::Primary, b);
    });

    using EditState = CollabController::AssetEditState;
    REQUIRE(pumpUntil(host, client, [&] {
        return host.assetEditState(asset)   == EditState::Editable &&
               client.assetEditState(asset) == EditState::Editable;
    }));

    // Anna types first: her first edit claims the lock...
    CHECK(host.beginAssetEdit(asset));
    REQUIRE(pumpUntil(host, client, [&] { return host.ownsAssetLock(asset); }));

    // ...and Bob's open tab goes read-only, without either of them having lost
    // an edit to a race.
    REQUIRE(pumpUntil(host, client, [&] {
        return client.assetEditState(asset) == EditState::HeldByOther;
    }));
    CHECK_FALSE(client.beginAssetEdit(asset));

    {
        auto doc = CollabDocSync::forHorizonCodeGraph(hostGraph);
        CollabDocSync::seed(*doc, hostTab.mirror, CollabDocSync::Scope::Primary);
    }

    HorizonCode::Node ev; ev.type = HorizonCode::NodeType::Event; ev.s = "OnUse";
    const int evId = hostGraph.addNode(ev);
    HorizonCode::Node pr; pr.type = HorizonCode::NodeType::Print;
    const int prId = hostGraph.addNode(pr);
    hostGraph.links.push_back({ evId, 0, prId, 0 });

    {
        auto doc = CollabDocSync::forHorizonCodeGraph(hostGraph);
        CHECK(hostTab.publish(*doc, CollabDocSync::Scope::Primary));
    }
    REQUIRE(pumpUntil(host, client, [&] { return clientGraph.nodes.size() == 2; }));
    CHECK(HorizonCode::toJson(clientGraph) == HorizonCode::toJson(hostGraph));

    // Dragging one node sends one node, and the peer's graph tracks it.
    hostGraph.findNode(prId)->x = 320.0f;
    {
        auto doc = CollabDocSync::forHorizonCodeGraph(hostGraph);
        CHECK(hostTab.publish(*doc, CollabDocSync::Scope::Primary));
    }
    REQUIRE(pumpUntil(host, client, [&] {
        return clientGraph.findNode(prId) && clientGraph.findNode(prId)->x == 320.0f;
    }));
    CHECK(HorizonCode::toJson(clientGraph) == HorizonCode::toJson(hostGraph));

    // Deleting takes the link with it on both sides.
    hostGraph.removeNode(prId);
    {
        auto doc = CollabDocSync::forHorizonCodeGraph(hostGraph);
        CHECK(hostTab.publish(*doc, CollabDocSync::Scope::Primary));
    }
    REQUIRE(pumpUntil(host, client, [&] { return clientGraph.nodes.size() == 1; }));
    CHECK(clientGraph.links.empty());
    CHECK(HorizonCode::toJson(clientGraph) == HorizonCode::toJson(hostGraph));

    // Anna closes her tab; Bob may now edit the same asset.
    host.releaseAssetLock(asset);
    REQUIRE(pumpUntil(host, client, [&] {
        return client.assetEditState(asset) == EditState::Editable;
    }));
    CHECK(client.beginAssetEdit(asset));
}

// EditorApplication::updateAssetCollabSync's content-asset branch (the one for
// a class/widget HorizonCode graph, not the Level Script / GameInstance one)
// runs, per open tab, in this order every frame: diff-and-maybe-send, then (if
// the tab is dirty) claim the lock, then — once owned — the collab autosave,
// which clears the tab's dirty flag. CollabSession::requestLock self-grants on
// the HOST with no round trip, so the claim can land in the SAME frame as the
// edit that asked for it, after the diff above already ran with owned still
// false. Without a second diff right after the claim, the autosave clears
// dirty before the NEXT frame's diff ever sees owned==true and dirty==true
// together, and the edit that claimed the lock never goes out as a delta — on
// the host only: a client's grant is always at least one round trip (a frame)
// later, so its dirty flag is still set the first time its own diff sees
// owned==true.
//
// EditorApplication.cpp is not linked into he_tests (see its own audit,
// docs/collab-sync-audit-horizoncode-2026-10-14.md), so `frame()` below
// reproduces its exact per-tab order by hand instead of calling it.
TEST_CASE("Live sync: the host's edit on a freshly claimed lock reaches the client")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    const std::string asset = "Content/Scripts/Door.hasset";

    HorizonCode::Graph hostGraph, clientGraph;
    CollabDocSync::DocMirror hostMirror, clientMirror;

    client.onRemoteDocDeltas([&](const std::string& p,
                                 const std::vector<HE::Net::CollabSession::DocDelta>& b) {
        REQUIRE(p == asset);
        auto doc = CollabDocSync::forHorizonCodeGraph(clientGraph);
        CollabDocSync::applyDeltas(*doc, clientMirror, CollabDocSync::Scope::Primary, b);
    });

    host.beginAssetEditSession(asset);
    client.beginAssetEditSession(asset);
    using EditState = CollabController::AssetEditState;
    REQUIRE(pumpUntil(host, client, [&] {
        return host.assetEditState(asset)   == EditState::Editable &&
               client.assetEditState(asset) == EditState::Editable;
    }));

    // Both tabs are open and watching before either edits — the "already open
    // graph tab" the step asks for — seeded from the same (empty) content,
    // same as EditorApplication's watching branch.
    CollabDocSync::seed(*CollabDocSync::forHorizonCodeGraph(hostGraph),   hostMirror,
                        CollabDocSync::Scope::Primary);
    CollabDocSync::seed(*CollabDocSync::forHorizonCodeGraph(clientGraph), clientMirror,
                        CollabDocSync::Scope::Primary);

    // One frame of the content-asset branch for the host's tab, in its real
    // order: diff while maybe not yet owning the lock, claim if the tab is
    // dirty, diff AGAIN if the claim landed just now (the fix), then the
    // autosave that clears dirty.
    auto diffAndMaybeSend = [&](bool owned, bool dirty) {
        if (owned && !dirty) return;
        auto doc = CollabDocSync::forHorizonCodeGraph(hostGraph);
        std::vector<HE::Net::CollabSession::DocDelta> batch;
        if (owned) CollabDocSync::diffInto(*doc, hostMirror, CollabDocSync::Scope::Primary, batch);
        else if (!hostMirror.seeded) CollabDocSync::seed(*doc, hostMirror, CollabDocSync::Scope::Primary);
        if (batch.empty()) return;
        host.publishDocDeltas(asset, batch);
    };

    // Anna (the host) makes ONE edit on her already-open, still-unclaimed tab.
    HorizonCode::Node ev; ev.type = HorizonCode::NodeType::Event; ev.s = "OnUse";
    hostGraph.addNode(ev);
    bool dirty = true;

    const bool ownedBefore = host.ownsAssetLock(asset);
    diffAndMaybeSend(ownedBefore, dirty);
    REQUIRE(dirty);
    REQUIRE(host.beginAssetEdit(asset));
    REQUIRE(host.ownsAssetLock(asset));
    if (!ownedBefore) diffAndMaybeSend(true, dirty);   // the fix
    dirty = false;                                     // the collab autosave, same frame

    REQUIRE(pumpUntil(host, client, [&] { return clientGraph.nodes.size() == 1; }));
    CHECK(HorizonCode::toJson(clientGraph) == HorizonCode::toJson(hostGraph));
}

TEST_CASE("Live sync: the level script and the GameInstance graph travel like any document")
{
    // Neither is a file under Content: the level script lives in the world (it
    // reached peers only in the JOIN SNAPSHOT before), and the GameInstance graph
    // sits at <project>/GameInstance.hcode, outside the content root, so the
    // content-relative key could never name it. Both now sync under their
    // reserved tab path — one string per session, because every peer is in the
    // same scene and the same project.
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    // The two reserved keys, exactly as EditorApplication::collabSyncKey produces
    // them (the panels' kTabPath constants).
    const std::string kLevelScript  = "::LevelScript::";
    const std::string kGameInstance = "::GameInstance::";

    // Distinct subjects, or one lock would arbitrate both documents.
    CHECK(CollabController::assetSubject(kLevelScript) !=
          CollabController::assetSubject(kGameInstance));

    HorizonCode::Graph hostLevel, clientLevel, hostGI, clientGI;
    CollabDocSync::DocMirror hLevelM, cLevelM, hGiM, cGiM;
    for (auto* pair : { &hLevelM, &cLevelM }) (void)pair;
    CollabDocSync::seed(*CollabDocSync::forHorizonCodeGraph(hostLevel),   hLevelM,
                        CollabDocSync::Scope::Primary);
    CollabDocSync::seed(*CollabDocSync::forHorizonCodeGraph(clientLevel), cLevelM,
                        CollabDocSync::Scope::Primary);
    CollabDocSync::seed(*CollabDocSync::forHorizonCodeGraph(hostGI),      hGiM,
                        CollabDocSync::Scope::Primary);
    CollabDocSync::seed(*CollabDocSync::forHorizonCodeGraph(clientGI),    cGiM,
                        CollabDocSync::Scope::Primary);

    client.onRemoteDocDeltas([&](const std::string& key,
                                 const std::vector<HE::Net::CollabSession::DocDelta>& b) {
        // The key is what routes a batch to the right document — the two graphs
        // are otherwise indistinguishable.
        if (key == kLevelScript)
            CollabDocSync::applyDeltas(*CollabDocSync::forHorizonCodeGraph(clientLevel),
                                       cLevelM, CollabDocSync::Scope::Primary, b);
        else if (key == kGameInstance)
            CollabDocSync::applyDeltas(*CollabDocSync::forHorizonCodeGraph(clientGI),
                                       cGiM, CollabDocSync::Scope::Primary, b);
    });

    for (const std::string& key : { kLevelScript, kGameInstance })
    {
        host.beginAssetEditSession(key);
        REQUIRE(pumpUntil(host, client, [&] {
            return host.assetEditState(key) ==
                   CollabController::AssetEditState::Editable;
        }));
        REQUIRE(host.beginAssetEdit(key));
        REQUIRE(pumpUntil(host, client, [&] { return host.ownsAssetLock(key); }));
    }

    HorizonCode::Node onLoaded;
    onLoaded.type = HorizonCode::NodeType::Event;
    onLoaded.s    = "OnLevelLoaded";
    hostLevel.addNode(onLoaded);

    HorizonCode::Node onInit;
    onInit.type = HorizonCode::NodeType::Event;
    onInit.s    = "OnInit";
    hostGI.addNode(onInit);

    std::vector<HE::Net::CollabSession::DocDelta> lvl, gi;
    CollabDocSync::diffInto(*CollabDocSync::forHorizonCodeGraph(hostLevel), hLevelM,
                            CollabDocSync::Scope::Primary, lvl);
    CollabDocSync::diffInto(*CollabDocSync::forHorizonCodeGraph(hostGI), hGiM,
                            CollabDocSync::Scope::Primary, gi);
    REQUIRE(host.publishDocDeltas(kLevelScript,  lvl));
    REQUIRE(host.publishDocDeltas(kGameInstance, gi));

    REQUIRE(pumpUntil(host, client, [&] {
        return clientLevel.nodes.size() == 1 && clientGI.nodes.size() == 1;
    }));
    CHECK(HorizonCode::toJson(clientLevel) == HorizonCode::toJson(hostLevel));
    CHECK(HorizonCode::toJson(clientGI)    == HorizonCode::toJson(hostGI));
    // Each landed in its OWN document — the routing key is doing real work.
    CHECK(clientLevel.nodes[0].s == "OnLevelLoaded");
    CHECK(clientGI.nodes[0].s    == "OnInit");
}

TEST_CASE("Live sync: a C++ class reaches the peer as a whole file")
{
    // Raw .h/.cpp text has no item structure to diff, so it takes the whole-file
    // path — but under the reserved Source key, because it lives outside Content
    // and resolving it against the content root would drop the peer's file into
    // the wrong tree.
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    const std::string key = "::Source::PlayerPawn.h";

    std::string gotPath;
    std::vector<std::uint8_t> gotBytes;
    client.onRemoteAsset([&](const std::string& p, const std::vector<std::uint8_t>& b) {
        gotPath = p; gotBytes = b;
    });

    // Write a real file for publishAsset to read. BINARY, deliberately: an
    // ofstream in text mode translates \n to \r\n on Windows, so the bytes on
    // disk would not be the bytes compared against below — and publishAsset
    // reads binary, exactly as it must to transfer a file verbatim. (This is
    // what broke the Windows CI run: the two strings printed identically and
    // differed by a carriage return.)
    const fs::path tmp = fs::temp_directory_path() / "he_collab_src.h";
    const std::string contents = "#pragma once\nclass PlayerPawn { int hp = 100; };\n";
    { std::ofstream f(tmp, std::ios::binary); f << contents; }

    host.requestAssetLock(key);
    REQUIRE(pumpUntil(host, client, [&] { return host.ownsAssetLock(key); }));

    host.publishAsset(key, tmp.string());
    REQUIRE(pumpUntil(host, client, [&] { return !gotBytes.empty(); }));

    CHECK(gotPath == key);
    CHECK(std::string(gotBytes.begin(), gotBytes.end()) == contents);

    he_test::removeQuiet(tmp);
}

TEST_CASE("Live sync: the designer and the logic graph of one widget travel separately")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    const std::string asset = "Content/UI/Menu.hasset";

    HE::UIWidgetTree     hostTree,  clientTree;
    HorizonCode::Graph   hostGraph, clientGraph;
    CollabDocSync::DocMirror hTreeM, hGraphM, cTreeM, cGraphM;

    host.beginAssetEditSession(asset);
    using EditState = CollabController::AssetEditState;
    REQUIRE(pumpUntil(host, client, [&] {
        return host.assetEditState(asset) == EditState::Editable;
    }));
    REQUIRE(host.beginAssetEdit(asset));
    REQUIRE(pumpUntil(host, client, [&] { return host.ownsAssetLock(asset); }));

    client.onRemoteDocDeltas([&](const std::string&,
                                 const std::vector<HE::Net::CollabSession::DocDelta>& b) {
        auto tree  = CollabDocSync::forUIWidgetTree(clientTree);
        auto graph = CollabDocSync::forHorizonCodeGraph(clientGraph);
        CollabDocSync::applyDeltas(*tree,  cTreeM,  CollabDocSync::Scope::Primary,    b);
        CollabDocSync::applyDeltas(*graph, cGraphM, CollabDocSync::Scope::LogicGraph, b);
    });

    {
        auto t = CollabDocSync::forUIWidgetTree(hostTree);
        auto g = CollabDocSync::forHorizonCodeGraph(hostGraph);
        CollabDocSync::seed(*t, hTreeM, CollabDocSync::Scope::Primary);
        CollabDocSync::seed(*g, hGraphM, CollabDocSync::Scope::LogicGraph);
        CollabDocSync::seed(*CollabDocSync::forUIWidgetTree(clientTree), cTreeM,
                            CollabDocSync::Scope::Primary);
        CollabDocSync::seed(*CollabDocSync::forHorizonCodeGraph(clientGraph), cGraphM,
                            CollabDocSync::Scope::LogicGraph);
    }

    // One edit in each document, published as ONE batch — the asset has a single
    // lock, so the two documents are always in step over the wire.
    const int btn = hostTree.add(HE::UIWidgetType::Button);
    hostTree.find(btn)->name = "Start";
    HorizonCode::Node ev; ev.type = HorizonCode::NodeType::Event; ev.s = "OnClick";
    ev.elem = btn;
    hostGraph.addNode(ev);

    std::vector<HE::Net::CollabSession::DocDelta> batch;
    {
        auto t = CollabDocSync::forUIWidgetTree(hostTree);
        auto g = CollabDocSync::forHorizonCodeGraph(hostGraph);
        CollabDocSync::diffInto(*t, hTreeM, CollabDocSync::Scope::Primary,    batch);
        CollabDocSync::diffInto(*g, hGraphM, CollabDocSync::Scope::LogicGraph, batch);
    }
    REQUIRE(batch.size() == 2);
    CHECK(host.publishDocDeltas(asset, batch));

    REQUIRE(pumpUntil(host, client, [&] {
        return clientTree.elements.size() == 1 && clientGraph.nodes.size() == 1;
    }));
    CHECK(HE::uiWidgetTreeToJson(clientTree) == HE::uiWidgetTreeToJson(hostTree));
    CHECK(HorizonCode::toJson(clientGraph)   == HorizonCode::toJson(hostGraph));
    // The element id and the node id are both small integers; the scopes are
    // what keep one from landing in the other's document.
    CHECK(clientTree.find(btn) != nullptr);
    CHECK(clientGraph.nodes[0].elem == btn);
}

// ─── One user action, one bundle ─────────────────────────────────────────────
// A multi-select delete of twenty assets used to reach the host as twenty
// unrelated rows: the same decision, twenty clicks, and nothing on screen
// saying they came from one keystroke. These drive the real thing — a client
// opening a batch around its loop, a host answering the bundle — over TCP.

namespace {

// Three-way pump, for the tests that need two clients. The two-argument version
// above cannot be reused: every session in the exchange has to be given a turn,
// and a client nobody pumps never even completes its join.
template <typename Fn>
bool pumpUntil3(CollabController& host, CollabController& c1, CollabController& c2,
                Fn done, std::chrono::milliseconds timeout = std::chrono::seconds(10)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::uint64_t now = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        host.update(now); c1.update(now); c2.update(now);
        if (done()) return true;
        now += 16;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    host.update(now); c1.update(now); c2.update(now);
    return done();
}

} // namespace

TEST_CASE("Collab: a multi-select delete reaches the host as ONE bundle")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    // What the content browser's multi-delete loop does, unchanged except for
    // the two calls around it.
    const std::vector<std::string> sel = {
        "Content/A.hasset", "Content/B.hasset", "Content/C.hasset"
    };
    const std::uint32_t batch = client.beginAssetOpBatch();
    CHECK(batch != 0);
    CHECK(client.openAssetOpBatch() == batch);
    for (const std::string& rel : sel) CHECK(client.requestAssetDelete(rel));
    client.endAssetOpBatch();
    CHECK(client.openAssetOpBatch() == 0);

    REQUIRE(pumpUntil(host, client, [&] {
        return host.pendingAssetOps().size() == 3;
    }));

    // Three rows, ONE decision: same batch, same owner, and the owner is the
    // participant that asked rather than whatever the host calls itself.
    const auto& ops = host.pendingAssetOps();
    const HE::Net::ParticipantId asker = ops[0].batchOwner;
    CHECK(asker != 0);
    CHECK(asker != host.localParticipant());
    for (const auto& op : ops) {
        CHECK(op.inBatch());
        CHECK(op.batchId == ops[0].batchId);
        CHECK(op.batchOwner == asker);
    }

    // A request made outside the batch is its own row and joins no bundle —
    // otherwise every later delete would be swallowed by the last selection.
    CHECK(client.requestAssetDelete("Content/Lonely.hasset"));
    REQUIRE(pumpUntil(host, client, [&] {
        return host.pendingAssetOps().size() == 4;
    }));
    CHECK_FALSE(host.pendingAssetOps()[3].inBatch());

    // ── One approved, one denied, the rest as a bundle ──
    std::vector<std::string> appliedOnClient;
    client.onRemoteAssetOp([&](HE::Net::CollabSession::AssetOp op,
                               const std::string& path, const std::string&, bool) {
        if (op == HE::Net::CollabSession::AssetOp::Delete)
            appliedOnClient.push_back(path);
    });

    host.approveAssetOp(0);                    // A: yes
    REQUIRE(pumpUntil(host, client, [&] { return appliedOnClient.size() == 1; }));
    CHECK(appliedOnClient[0] == "Content/A.hasset");

    host.denyAssetOp(0);                       // B: no — index 0 again, A has gone
    REQUIRE(pumpUntil(host, client, [&] {
        return host.pendingAssetOps().size() == 2;
    }));

    // What is left of the bundle is answered as the bundle: C goes, and the
    // stray row that was never part of it stays.
    CHECK(host.approveAssetOpBatch(asker, batch) == 1);
    REQUIRE(pumpUntil(host, client, [&] { return appliedOnClient.size() == 2; }));
    CHECK(appliedOnClient[1] == "Content/C.hasset");
    REQUIRE(host.pendingAssetOps().size() == 1);
    CHECK(host.pendingAssetOps()[0].path == "Content/Lonely.hasset");

    // Every verdict got home, the denial included — three of the four asks are
    // settled, and the one still waiting is the row nobody answered rather than
    // an answer that went missing.
    REQUIRE(pumpUntil(host, client, [&] {
        return client.pendingRequestsOfOurs() == 1;
    }));
    CHECK(host.pendingAssetOps().size() == 1);
}

TEST_CASE("Collab: a bundle survives the requester walking out mid-batch")
{
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    client.beginAssetOpBatch();
    CHECK(client.requestAssetDelete("Content/A.hasset"));
    CHECK(client.requestAssetDelete("Content/B.hasset"));
    REQUIRE(pumpUntil(host, client, [&] {
        return host.pendingAssetOps().size() == 2;
    }));
    const HE::Net::ParticipantId asker = host.pendingAssetOps()[0].batchOwner;
    const std::uint32_t          batch = host.pendingAssetOps()[0].batchId;

    // They leave with the batch still open and both rows unanswered.
    client.leave();
    REQUIRE(pumpUntil(host, client, [&] { return host.participants().size() == 1; }));

    // The rows stay: the host was asked, and the decision is still the host's
    // to make — the panel already draws an absent asker as "Someone". Answering
    // them must reach the verdict for a connection that is gone without going
    // anywhere near it.
    REQUIRE(host.pendingAssetOps().size() == 2);
    CHECK(host.approveAssetOpBatch(asker, batch) == 2);
    CHECK(host.pendingAssetOps().empty());

    // And the batch is not answerable twice.
    CHECK(host.approveAssetOpBatch(asker, batch) == 0);

    host.leave();
}

TEST_CASE("Collab: two batches wanting the same asset stay ONE row")
{
    // The per-asset coalescing predates batches — "three people wanting the
    // same file gone is one decision" — and a bundle must not break it: the
    // file that both selections contain has to keep being one row with two
    // requesters, or approving one bundle would leave the other's requester
    // waiting for a verdict about a file that is already gone.
    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld w1, w2;
    CollabController bob, cara;
    bob.setWorld(&w1);   bob.onWorldReplaced([&]  { bob.seedNetIds(); });
    cara.setWorld(&w2);  cara.onWorldReplaced([&] { cara.seedNetIds(); });

    REQUIRE(bob.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(cara.joinSession("127.0.0.1", host.port(), host.joinCode(), "Cara"));
    REQUIRE(pumpUntil3(host, bob, cara, [&] {
        return bob.status()  == CollabController::Status::Joined &&
               cara.status() == CollabController::Status::Joined;
    }));

    // Bob selects A and Shared; Cara selects Shared and C.
    bob.beginAssetOpBatch();
    CHECK(bob.requestAssetDelete("Content/A.hasset"));
    CHECK(bob.requestAssetDelete("Content/Shared.hasset"));
    bob.endAssetOpBatch();
    REQUIRE(pumpUntil3(host, bob, cara, [&] {
        return host.pendingAssetOps().size() == 2;
    }));

    cara.beginAssetOpBatch();
    CHECK(cara.requestAssetDelete("Content/Shared.hasset"));
    CHECK(cara.requestAssetDelete("Content/C.hasset"));
    cara.endAssetOpBatch();
    REQUIRE(pumpUntil3(host, bob, cara, [&] {
        return host.pendingAssetOps().size() == 3;
    }));

    // Three rows, not four: Shared folded, and it belongs to the batch that
    // named it first — the second batch does not steal a row it shares.
    const auto& ops = host.pendingAssetOps();
    const HE::Net::ParticipantId bobId = ops[0].batchOwner;
    std::size_t sharedRows = 0;
    for (const auto& op : ops) {
        if (op.path != "Content/Shared.hasset") continue;
        ++sharedRows;
        CHECK(op.requesters.size() == 2);          // both, one decision
        CHECK(op.batchOwner == bobId);
    }
    CHECK(sharedRows == 1);

    // Approving Bob's bundle settles A and Shared and leaves Cara's C — and
    // Cara hears yes about Shared, because her request was answered by the same
    // decision rather than left hanging.
    std::vector<std::string> caraApplied;
    cara.onRemoteAssetOp([&](HE::Net::CollabSession::AssetOp,
                             const std::string& path, const std::string&, bool) {
        caraApplied.push_back(path);
    });
    CHECK(host.approveAssetOpBatch(bobId, ops[0].batchId) == 2);
    REQUIRE(pumpUntil3(host, bob, cara, [&] { return caraApplied.size() == 2; }));
    // Cara asked for two files and one of them was in Bob's bundle: that one is
    // answered, and only her own unbundled C is still waiting.
    REQUIRE(pumpUntil3(host, bob, cara, [&] {
        return cara.pendingRequestsOfOurs() == 1;
    }));

    REQUIRE(host.pendingAssetOps().size() == 1);
    CHECK(host.pendingAssetOps()[0].path == "Content/C.hasset");

    bob.leave();
    cara.leave();
    host.leave();
}

// ─── Reimport, and the things that used to happen in silence ─────────────────

namespace {

// A minimal but REAL .hasset of a given kind, because the syncable/not decision
// is made by sniffing the file header — a made-up file would answer Unknown and
// the test would pass for the wrong reason.
std::filesystem::path writeHAsset(const std::string& filename, HE::AssetType type,
                                  const std::string& body) {
    std::vector<std::uint8_t> meta(body.begin(), body.end());
    HAsset::Writer w;
    w.addChunk(HAsset::CHUNK_META, meta.data(), meta.size());
    const std::vector<std::uint8_t> bytes = w.toBytes(static_cast<std::uint16_t>(type));
    const std::filesystem::path p = fs::temp_directory_path() / filename;
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
    f.close();
    EditorAssetTypeCache::invalidate(p.string());   // the sniff is cached per path
    return p;
}

// A host and a joined client, for the tests below that all need one.
struct Session {
    HorizonWorld     hostWorld, clientWorld;
    CollabController host, client;
};

bool openSession(Session& s) {
    s.hostWorld.createEntity("Cube");
    s.host.setWorld(&s.hostWorld);
    if (!s.host.startHosting(0, "Anna")) return false;
    s.client.setWorld(&s.clientWorld);
    s.client.onWorldReplaced([&s] { s.client.seedNetIds(); });
    if (!s.client.joinSession("127.0.0.1", s.host.port(), s.host.joinCode(), "Bob"))
        return false;
    return pumpUntil(s.host, s.client, [&s] {
        return s.client.status() == CollabController::Status::Joined;
    });
}

// The one notification whose text contains `needle`, or an empty one.
HE::Ed::Notification findNote(const HE::Ed::NotificationStore& store,
                              const std::string& needle) {
    for (const HE::Ed::Notification& n : store.snapshot()) {
        if (n.text.find(needle) != std::string::npos) return n;
    }
    return {};
}

} // namespace

TEST_CASE("Reimport: refused while somebody else is holding the asset")
{
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore notes;
    s.client.setNotifications(&notes);

    const std::string asset = "Content/Meshes/Rock.hasset";

    // Free: a background write may go ahead, and asking does not post anything —
    // a menu item asks this every frame to decide whether to grey itself out.
    CHECK(s.client.assetWritableNow(asset));
    {
        // The gate hands back a lease now, and the lease IS the claim: it lives
        // for as long as the write does and gives the lock back at the closing
        // brace.
        const CollabController::AssetWriteLease write = s.client.beginBackgroundWrite(asset);
        CHECK(write.allowed());
    }
    // Bob's claim was still in flight when the lease gave it back — a client
    // cannot release what it has not been granted yet. Let the round trip finish
    // so the lock Anna takes below is uncontested; that it comes back at all is
    // the subject of its own case further down.
    bool sawBobsClaim = false;
    REQUIRE(pumpUntil(s.host, s.client, [&] {
        const HE::Net::LockInfo* l = s.host.assetLockInfo(asset);
        if (l) sawBobsClaim = true;
        return sawBobsClaim && l == nullptr;
    }));
    CHECK(notes.snapshot().empty());

    // Anna starts editing it. The lock reaches Bob's replicated table, which is
    // what makes this answerable without a round trip.
    s.host.requestAssetLock(asset);
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.host.ownsAssetLock(asset); }));
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.client.assetLockedByOther(asset); }));

    CHECK_FALSE(s.client.assetWritableNow(asset));
    // The gate refuses BEFORE the local write. Rewriting it here would fork the
    // file with nothing to tell anyone — the bytes of a mesh never travel.
    const CollabController::AssetWriteLease refused = s.client.beginBackgroundWrite(asset);
    CHECK_FALSE(refused.allowed());
    // And a refusal claims NOTHING. A gate that took the lock on its way to
    // saying no would leave Bob holding a claim behind Anna's back.
    CHECK_FALSE(refused.holdsLock());
    CHECK(s.host.ownsAssetLock(asset));

    const HE::Ed::Notification n = findNote(notes, "Rock.hasset");
    CHECK(n.level == HE::Ed::NoteLevel::Important);
    // Naming the holder is what makes it actionable: the fix is to go and ask
    // Anna, not to click the menu item again.
    CHECK(n.text.find("Anna") != std::string::npos);

    s.client.leave();
    s.host.leave();
}

TEST_CASE("Reimport: a mesh does not travel — everyone is told to pull it instead")
{
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore clientNotes;
    s.client.setNotifications(&clientNotes);

    bool bytesArrived = false;
    s.client.onRemoteAsset([&](const std::string&, const std::vector<std::uint8_t>&) {
        bytesArrived = true;
    });

    const std::string key  = "Content/Meshes/Rock.hasset";
    const fs::path    file = writeHAsset("he_collab_rock.hasset",
                                         HE::AssetType::StaticMesh, "rock-v2");
    s.host.setLocalPathResolver([&](const std::string& k) {
        return k == key ? file.string() : std::string{};
    });

    s.host.publishReimport(key, file.string());
    REQUIRE(pumpUntil(s.host, s.client, [&] {
        return !clientNotes.snapshot().empty();
    }));

    const HE::Ed::Notification n = findNote(clientNotes, "Rock.hasset");
    CHECK(n.level == HE::Ed::NoteLevel::Info);
    CHECK(n.text.find("Anna") != std::string::npos);
    CHECK(n.text.find("source control") != std::string::npos);
    // The whole point: forty megabytes of mesh did NOT go down a link built for
    // graphs just because somebody re-read it from disk.
    CHECK_FALSE(bytesArrived);

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(file);
}

TEST_CASE("Reimport: an authored asset re-transmits like any other save")
{
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore clientNotes;
    s.client.setNotifications(&clientNotes);

    std::vector<std::uint8_t> got;
    std::string               gotPath;
    s.client.onRemoteAsset([&](const std::string& p, const std::vector<std::uint8_t>& b) {
        gotPath = p; got = b;
    });

    const std::string key  = "Content/Materials/Brick.hasset";
    const fs::path    file = writeHAsset("he_collab_brick.hasset",
                                         HE::AssetType::Material, "brick-v2");

    s.host.requestAssetLock(key);
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.host.ownsAssetLock(key); }));

    s.host.publishReimport(key, file.string());
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !got.empty(); }));

    CHECK(gotPath == key);
    // A kind that travels sends its BYTES — telling a peer to go and pull a
    // material it could simply have been handed would be the wrong half.
    CHECK(std::string(got.begin(), got.end()).find("brick-v2") != std::string::npos);
    CHECK(clientNotes.snapshot().empty());

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(file);
}

TEST_CASE("Reimport: a client holding no lock still tells everyone something")
{
    // The half that used to vanish. publishAsset claims a free lock and then
    // returns empty-handed on a client, because the grant is a round trip away
    // and it has nothing to wait on — harmless for a save, which the next save
    // repeats, and silence for a reimport, which happens once. Either the bytes
    // arrive or the notice does; never neither.
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore hostNotes;
    s.host.setNotifications(&hostNotes);

    bool bytesArrived = false;
    s.host.onRemoteAsset([&](const std::string&, const std::vector<std::uint8_t>&) {
        bytesArrived = true;
    });

    const std::string key  = "Content/Materials/Tile.hasset";
    const fs::path    file = writeHAsset("he_collab_tile.hasset",
                                         HE::AssetType::Material, "tile-v2");

    // Bob reimports something he never opened, so he holds no lock — the
    // ordinary case for a context-menu action in the content browser.
    REQUIRE_FALSE(s.client.ownsAssetLock(key));
    s.client.publishReimport(key, file.string());

    REQUIRE(pumpUntil(s.host, s.client, [&] {
        return bytesArrived || !hostNotes.snapshot().empty();
    }));
    if (!bytesArrived) {
        const HE::Ed::Notification n = findNote(hostNotes, "Tile.hasset");
        CHECK(n.level == HE::Ed::NoteLevel::Info);
        CHECK(n.text.find("Bob") != std::string::npos);
    }

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(file);
}

TEST_CASE("Collab: a denied request and an unanswered one both reach the user")
{
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore notes;
    s.client.setNotifications(&notes);

    CHECK(s.client.requestAssetDelete("Content/Doomed.hasset"));
    REQUIRE(pumpUntil(s.host, s.client, [&] {
        return s.host.pendingAssetOps().size() == 1;
    }));
    s.host.denyAssetOp(0);
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !notes.snapshot().empty(); }));

    const HE::Ed::Notification denied = findNote(notes, "Doomed.hasset");
    CHECK(denied.level == HE::Ed::NoteLevel::Important);
    CHECK(denied.text.find("did not approve") != std::string::npos);

    // And the other silence: an ask that was never answered at all. The session
    // ending is the moment that stops being a wait and becomes a refusal.
    CHECK(s.client.requestAssetDelete("Content/Forgotten.hasset"));
    REQUIRE(pumpUntil(s.host, s.client, [&] {
        return s.host.pendingAssetOps().size() == 1;
    }));

    HE::Ed::NotificationStore hostNotes;
    s.host.setNotifications(&hostNotes);

    s.client.leave();
    const HE::Ed::Notification stranded = findNote(notes, "Forgotten.hasset");
    CHECK(stranded.level == HE::Ed::NoteLevel::Important);
    CHECK(stranded.text.find("Nobody answered") != std::string::npos);

    // The host had a decision in front of it that it never made, and its queue
    // has just emptied itself — said once, with a count.
    s.host.leave();
    const HE::Ed::Notification unmade = findNote(hostNotes, "still waiting");
    CHECK(unmade.level == HE::Ed::NoteLevel::Important);
}

TEST_CASE("Collab: a delete that did not happen here stops being silent")
{
    // The apply handler takes a std::error_code from every filesystem call it
    // makes and looks at none of them, so a delete that removed nothing and one
    // that worked were the same event: silence, and two peers that disagree
    // about what exists until source control contradicts them.
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore notes;
    s.client.setNotifications(&notes);

    const std::string key  = "Content/Stubborn.hasset";
    const fs::path    file = writeHAsset("he_collab_stubborn.hasset",
                                         HE::AssetType::Material, "still-here");
    s.client.setLocalPathResolver([&](const std::string& k) {
        return k == key ? file.string() : std::string{};
    });
    // An apply handler that does nothing at all — which is what a delete that
    // hits nothing amounts to, and what the editor's own handler does when it
    // refuses the operation and returns early without ever setting an ec.
    s.client.onRemoteAssetOp([](HE::Net::CollabSession::AssetOp, const std::string&,
                                const std::string&, bool) {});

    CHECK(s.host.requestAssetDelete(key));   // host: applied straight away
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !notes.snapshot().empty(); }));

    const HE::Ed::Notification n = findNote(notes, "Stubborn.hasset");
    CHECK(n.level == HE::Ed::NoteLevel::Important);
    CHECK(n.text.find("still here") != std::string::npos);
    // The row points at something the user can actually open.
    CHECK(n.assetPath == file.string());

    // And the ordinary case stays quiet: the file gone means the peers agree,
    // which is the whole condition being tested.
    notes.clear();
    he_test::removeQuiet(file);
    CHECK(s.host.requestAssetDelete(key));
    REQUIRE(pumpUntil(s.host, s.client, [&] { return false; },
                      std::chrono::milliseconds(400)) == false);
    CHECK(notes.snapshot().empty());

    // ── A rename that only changed the case of the name ──
    // On APFS and on Windows the OLD path still resolves after such a rename —
    // to the very file that was just moved. A bare existence test calls the one
    // rename that certainly worked a divergence, on every peer at once, which
    // is worse than the silence it replaced: a channel that cries wolf is one
    // people switch off.
    const fs::path lower = fs::temp_directory_path() / "he_collab_case.hasset";
    const fs::path upper = fs::temp_directory_path() / "he_collab_CASE.hasset";
    he_test::removeQuiet(lower);
    he_test::removeQuiet(upper);
    const fs::path made = writeHAsset("he_collab_case.hasset",
                                      HE::AssetType::Material, "same-file");
    const std::string fromKey = "Content/case.hasset";
    const std::string toKey   = "Content/CASE.hasset";
    s.client.setLocalPathResolver([&](const std::string& k) {
        if (k == fromKey) return lower.string();
        if (k == toKey)   return upper.string();
        return std::string{};
    });
    s.client.onRemoteAssetOp([&](HE::Net::CollabSession::AssetOp,
                                 const std::string&, const std::string&, bool) {
        // What the editor's handler does, minus everything that is not the move.
        std::error_code rc;
        fs::rename(lower, upper, rc);
    });
    notes.clear();
    CHECK(s.host.requestAssetRename(fromKey, toKey));
    REQUIRE(pumpUntil(s.host, s.client, [&] { return false; },
                      std::chrono::milliseconds(400)) == false);
    CHECK(notes.snapshot().empty());

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(made);
    he_test::removeQuiet(upper);
}

TEST_CASE("projectRelativeAssetPath: normalises separators and rejects outsiders")
{
    CHECK(CollabController::projectRelativeAssetPath(
              "/proj/Content/Graphs/A.hcode", "/proj") == "Content/Graphs/A.hcode");
    CHECK(CollabController::projectRelativeAssetPath(
              "C:\\proj\\Content\\A.hmat", "C:/proj") == "Content/A.hmat");
    CHECK(CollabController::projectRelativeAssetPath(
              "/elsewhere/Content/A.hmat", "/proj").empty());
    CHECK(CollabController::projectRelativeAssetPath("/proj", "/proj").empty());
}

TEST_CASE("SceneSerializer: entity components round-trip onto an existing entity")
{
    HorizonWorld world;
    const Entity e = world.createEntity("Prop");
    auto& reg = world.registry();

    auto& tc = reg.emplace_or_replace<TransformComponent>(e);
    tc.position = glm::vec3(1.0f, 2.0f, 3.0f);
    tc.scale    = glm::vec3(4.0f, 5.0f, 6.0f);

    SceneSerializer serializer;
    const auto blob = serializer.serializeEntityComponents(world, e);
    REQUIRE_FALSE(blob.empty());

    // Change it, then apply the captured state back — the entity must survive,
    // not be replaced, because peers reference it by handle.
    tc.position = glm::vec3(99.0f, 99.0f, 99.0f);
    REQUIRE(serializer.applyEntityComponents(world, e, blob));

    CHECK(reg.valid(e));   // same entity, not a new one
    auto* after = reg.try_get<TransformComponent>(e);
    REQUIRE(after != nullptr);
    CHECK(after->position.x == doctest::Approx(1.0f));
    CHECK(after->scale.y == doctest::Approx(5.0f));
}

TEST_CASE("SceneSerializer: a non-transform component replicates too")
{
    HorizonWorld world;
    const Entity e = world.createEntity("Lamp");
    auto& reg = world.registry();

    // A light is exactly the kind of edit a transform delta cannot carry.
    auto& lc = reg.emplace_or_replace<LightComponent>(e);
    lc.intensity = 7.5f;

    SceneSerializer serializer;
    const auto blob = serializer.serializeEntityComponents(world, e);
    REQUIRE_FALSE(blob.empty());

    lc.intensity = 0.1f;
    REQUIRE(serializer.applyEntityComponents(world, e, blob));

    auto* after = reg.try_get<LightComponent>(e);
    REQUIRE(after != nullptr);
    CHECK(after->intensity == doctest::Approx(7.5f));
}

TEST_CASE("SceneSerializer: applying to an invalid entity fails instead of creating one")
{
    HorizonWorld world;
    const Entity e = world.createEntity("Temp");
    SceneSerializer serializer;
    const auto blob = serializer.serializeEntityComponents(world, e);
    world.destroyEntity(e);

    // A peer may reference an entity we already deleted; silently resurrecting
    // it would diverge the scenes.
    CHECK_FALSE(serializer.applyEntityComponents(world, e, blob));
    CHECK_FALSE(serializer.applyEntityComponents(world, e, {}));
}

// ─── Which assets a live session carries ─────────────────────────────────────

TEST_CASE("isSyncableAsset accepts the extensions the engine actually writes")
{
    // THE ENGINE WRITES ONE EXTENSION. Every authored asset — material, UI
    // widget, HorizonCode graph, particle graph, animator state machine, input
    // asset — is a `.hasset` container with the type in its header; the
    // ContentManager's own registry scan keys on exactly that. This list used to
    // name .hmat/.huiw/.hcode/.hpart/.hasm/.hinput, none of which the engine
    // produces, so it matched NOTHING in a real project and asset collaboration
    // was dead for every type but scenes and loose scripts.
    //
    // The test that was here asserted on those invented extensions, so it passed
    // while the feature did not work. It now asserts against the files the engine
    // really writes.
    CHECK(CollabController::isSyncableAsset("Content/Materials/Rock.hasset"));
    CHECK(CollabController::isSyncableAsset("Content/UI/Main.hasset"));
    CHECK(CollabController::isSyncableAsset("Content/Scripts/Door.hasset"));
    CHECK(CollabController::isSyncableAsset("Content/StartupScene.hescene"));
    CHECK(CollabController::isSyncableAsset("Content/Scripts/Player.lua"));
    CHECK(CollabController::isSyncableAsset("Content/Scripts/Ai.py"));

    // Case-insensitive: the extension is lowercased before comparison, and
    // Windows users do produce mixed-case names.
    CHECK(CollabController::isSyncableAsset("Content/Scenes/Level.HEScene"));
    CHECK(CollabController::isSyncableAsset("Content/UI/Main.HAsset"));

    // The big binaries stay out — not because they matter less, but because they
    // are the largest files in a project and belong on the source-control path.
    CHECK_FALSE(CollabController::isSyncableAsset("Content/Models/Hero.fbx"));
    CHECK_FALSE(CollabController::isSyncableAsset("Content/Textures/Rock.png"));
}

TEST_CASE("isSyncableAsset admits the C++ tree under its reserved key prefix")
{
    // C++ classes are raw .h/.cpp under <project>/Source — no HAsset header to
    // sniff, and outside the content root, so they travel under a reserved key
    // (EditorApplication::collabSyncKey). The extension gate has to let those
    // through, and the TYPE gate must not be applied to them: it would read a
    // header-less text file as Unknown and drop it.
    CHECK(CollabController::isSyncableAsset("::Source::GameLogicRuntime.h"));
    CHECK(CollabController::isSyncableAsset("::Source::Player/PlayerPawn.cpp"));

    // A bare Source-looking path is NOT the same thing — the prefix is what
    // keeps the two key spaces from colliding with a Content/Source folder.
    CHECK_FALSE(CollabController::isSyncableAsset("Source/Player.h"));
}

TEST_CASE("isSyncableAssetType is what actually keeps the big binaries out")
{
    // Since every authored asset shares the `.hasset` extension, so does an
    // IMPORTED one — a 40 MB mesh and a material are the same container. The
    // extension filter cannot tell them apart, so this is the gate that matters,
    // and it is applied wherever the caller has the file to sniff.
    using T = HE::AssetType;
    CHECK(CollabController::isSyncableAssetType(T::Material));
    CHECK(CollabController::isSyncableAssetType(T::MaterialFunction));
    CHECK(CollabController::isSyncableAssetType(T::Widget));
    CHECK(CollabController::isSyncableAssetType(T::HorizonCodeClass));
    CHECK(CollabController::isSyncableAssetType(T::ParticleSystem));
    CHECK(CollabController::isSyncableAssetType(T::AnimatorStateMachine));
    CHECK(CollabController::isSyncableAssetType(T::InputAction));
    CHECK(CollabController::isSyncableAssetType(T::InputMappingContext));
    CHECK(CollabController::isSyncableAssetType(T::Script));

    // The three project-type assets. They were added to AssetType after this
    // switch was first written, fell through to false, and therefore never
    // replicated — not even on an ordinary save. The compiler had been saying so
    // all along (-Wswitch on the editor's copy); the answer now lives beside the
    // enum with no default label, so the next addition cannot repeat it.
    CHECK(CollabController::isSyncableAssetType(T::StructType));
    CHECK(CollabController::isSyncableAssetType(T::EnumType));
    CHECK(CollabController::isSyncableAssetType(T::SaveGameTemplate));

    CHECK_FALSE(CollabController::isSyncableAssetType(T::StaticMesh));
    CHECK_FALSE(CollabController::isSyncableAssetType(T::SkeletalMesh));
    CHECK_FALSE(CollabController::isSyncableAssetType(T::Texture));
    CHECK_FALSE(CollabController::isSyncableAssetType(T::Audio));
    CHECK_FALSE(CollabController::isSyncableAssetType(T::Font));
    CHECK_FALSE(CollabController::isSyncableAssetType(T::Unknown));
    CHECK_FALSE(CollabController::isSyncableAsset("Content/Audio/Music.wav"));

    // The editor's entry point and the shared one are the same answer, which is
    // the whole reason the shared one exists.
    CHECK(CollabController::isSyncableAssetType(T::Material) ==
          HE::isCollabSyncableAssetType(T::Material));
    CHECK(CollabController::isSyncableAssetType(T::StaticMesh) ==
          HE::isCollabSyncableAssetType(T::StaticMesh));

    // Degenerate input must not be treated as a match.
    CHECK_FALSE(CollabController::isSyncableAsset("Content/NoExtension"));
    CHECK_FALSE(CollabController::isSyncableAsset(""));
}

TEST_CASE("A path off the wire cannot point outside the tree it claims to be in")
{
    namespace fs = std::filesystem;

    // The traversal this exists to stop. Every one of these concatenates onto a
    // root perfectly well and lands somewhere it must not.
    CHECK_FALSE(HE::isRelativePathContained("../secrets.txt"));
    CHECK_FALSE(HE::isRelativePathContained("Materials/../../../.ssh/authorized_keys"));
    CHECK_FALSE(HE::isRelativePathContained("a/b/../../.."));
#ifdef _WIN32
    CHECK_FALSE(HE::isRelativePathContained("C:/Windows/System32/drivers/etc/hosts"));
    CHECK_FALSE(HE::isRelativePathContained("C:foo"));       // relative, but to another drive
#else
    CHECK_FALSE(HE::isRelativePathContained("/etc/passwd"));
#endif
    CHECK_FALSE(HE::isRelativePathContained(""));

    // Ordinary paths, including ".." that stays inside — refusing those would
    // break legitimate names for no gain.
    CHECK(HE::isRelativePathContained("Materials/Stone.hasset"));
    CHECK(HE::isRelativePathContained("a/b/../c.hasset"));
    CHECK(HE::isRelativePathContained("./Widgets/HUD.hasset"));

    // Component-wise, not string-prefix: a sibling directory whose name merely
    // begins with the root's is NOT inside it. A prefix comparison passes this
    // and is the classic way to get the check wrong.
    CHECK(HE::isPathWithin("/proj/Content", "/proj/Content/Materials/Stone.hasset"));
    CHECK(HE::isPathWithin("/proj/Content", "/proj/Content"));
    CHECK_FALSE(HE::isPathWithin("/proj/Content", "/proj/Content-backup/Stone.hasset"));
    CHECK_FALSE(HE::isPathWithin("/proj/Content", "/proj"));
    CHECK_FALSE(HE::isPathWithin("/proj/Content", "/proj/Other/Stone.hasset"));

    // Normalised before comparing, so a path that wanders back in is accepted
    // and one that wanders out is not — whatever it looks like textually.
    CHECK(HE::isPathWithin("/proj/Content", "/proj/Content/x/../y.hasset"));
    CHECK_FALSE(HE::isPathWithin("/proj/Content", "/proj/Content/../../etc/passwd"));
}

// ─── Profile pictures ────────────────────────────────────────────────────────
// The crop-and-scale step, which is the only part of the picture path with real
// arithmetic in it. Everything around it (the file dialog, stb_image, the
// settings directory) is either the OS's or would mean writing into the
// developer's own editor configuration to observe.

namespace {

// A w×h RGBA image whose red channel is the column index and green channel the
// row, so a resampled result says exactly which source pixels it came from.
std::vector<std::uint8_t> gradientRgba(int w, int h)
{
    std::vector<std::uint8_t> px(static_cast<std::size_t>(w) * h * 4u);
    for (int y = 0; y < h; ++y)
    {
        for (int x = 0; x < w; ++x)
        {
            std::uint8_t* p = px.data() + (static_cast<std::size_t>(y) * w + x) * 4u;
            p[0] = static_cast<std::uint8_t>(x);
            p[1] = static_cast<std::uint8_t>(y);
            p[2] = 0;
            p[3] = 255;
        }
    }
    return px;
}

} // namespace

TEST_CASE("CollabController: a picture is cropped to a square from the centre")
{
    // 4 wide, 2 tall → the 2×2 centre, i.e. columns 1 and 2. Cropping from the
    // corner instead would take columns 0 and 1 and behead every portrait that
    // is not already square.
    const auto src = gradientRgba(4, 2);
    const auto out = CollabController::resampleSquareRgba(src.data(), 4, 2, 2);

    // Row stride is dst * 4 bytes, so the second output row starts at byte 8.
    REQUIRE(out.size() == 2u * 2u * 4u);
    CHECK(out[0] == 1);        // top-left came from column 1
    CHECK(out[4] == 2);        // top-right from column 2
    CHECK(out[1] == 0);        // …both of row 0
    CHECK(out[8 + 1] == 1);    // and the second output row is source row 1
}

TEST_CASE("CollabController: a flat colour survives any rescale")
{
    // Averaging must not tint or darken. A portrait that comes back a shade off
    // is the kind of thing nobody reports and everybody notices.
    std::vector<std::uint8_t> src(64 * 64 * 4);
    for (std::size_t i = 0; i < src.size(); i += 4)
    {
        src[i + 0] = 200; src[i + 1] = 100; src[i + 2] = 50; src[i + 3] = 255;
    }

    for (const int size : { 1, 7, 16, 64, 128 })
    {
        const auto out = CollabController::resampleSquareRgba(src.data(), 64, 64, size);
        REQUIRE(out.size() == static_cast<std::size_t>(size) * size * 4u);
        for (std::size_t i = 0; i < out.size(); i += 4)
        {
            CHECK(out[i + 0] == 200);
            CHECK(out[i + 1] == 100);
            CHECK(out[i + 2] == 50);
            CHECK(out[i + 3] == 255);
        }
    }
}

TEST_CASE("CollabController: upscaling a one-pixel image fills the whole square")
{
    // The degenerate case: every destination box collapses onto the single
    // source pixel. Without the box floor it would collapse to nothing and the
    // result would be transparent black.
    const std::uint8_t one[4] = { 10, 20, 30, 40 };
    const auto out = CollabController::resampleSquareRgba(one, 1, 1, 4);

    REQUIRE(out.size() == 4u * 4u * 4u);
    for (std::size_t i = 0; i < out.size(); i += 4)
    {
        CHECK(out[i + 0] == 10);
        CHECK(out[i + 1] == 20);
        CHECK(out[i + 2] == 30);
        CHECK(out[i + 3] == 40);
    }
}

TEST_CASE("CollabController: a tall picture keeps its width, not its height")
{
    // 2 wide, 6 tall → the square side is 2, taken from rows 2 and 3.
    const auto src = gradientRgba(2, 6);
    const auto out = CollabController::resampleSquareRgba(src.data(), 2, 6, 2);

    REQUIRE(out.size() == 2u * 2u * 4u);
    CHECK(out[1] == 2);        // first output row is source row 2
    CHECK(out[8 + 1] == 3);    // second is row 3
}

TEST_CASE("CollabController: degenerate picture input yields nothing, not a crash")
{
    const std::uint8_t one[4] = { 1, 2, 3, 4 };
    CHECK(CollabController::resampleSquareRgba(nullptr, 8, 8, 4).empty());
    CHECK(CollabController::resampleSquareRgba(one, 0, 8, 4).empty());
    CHECK(CollabController::resampleSquareRgba(one, 8, 0, 4).empty());
    CHECK(CollabController::resampleSquareRgba(one, 1, 1, 0).empty());
}

// ─── Viewport markers ────────────────────────────────────────────────────────
// Where a participant's name tag lands on screen. The drawing is ImGui's and
// cannot be asserted here; the projection can, and it is the part that goes
// silently wrong — an inverted Y puts every tag on the wrong side of the image,
// and a mishandled behind-the-camera case puts somebody standing behind you in
// front of you, which is worse than not drawing them at all.

#include "../src/HE_Editor/CollabPresenceBar.h"

#include <glm/gtc/matrix_transform.hpp>

namespace {

// A camera at the origin looking down -Z, glm's convention throughout the
// engine, with a 640×480 image at screen origin (100, 50).
struct Cam
{
    glm::mat4 view = glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f),
                                 glm::vec3(0.0f, 1.0f, 0.0f));
    glm::mat4 proj = glm::perspective(glm::radians(60.0f), 640.0f / 480.0f, 0.1f, 1000.0f);
    float minX = 100.0f, minY = 50.0f, maxX = 740.0f, maxY = 530.0f;
    float centreX() const { return (minX + maxX) * 0.5f; }
    float centreY() const { return (minY + maxY) * 0.5f; }

    CollabPresenceBar::MarkerPlacement place(const glm::vec3& p, float inset = 22.0f) const
    {
        return CollabPresenceBar::PlaceMarker(view, proj, p, minX, minY, maxX, maxY, inset);
    }
};

} // namespace

TEST_CASE("CollabPresenceBar: a point straight ahead lands in the middle")
{
    const Cam cam;
    const auto m = cam.place({ 0.0f, 0.0f, -10.0f });

    CHECK(m.onScreen);
    CHECK(m.x == doctest::Approx(cam.centreX()).epsilon(0.001));
    CHECK(m.y == doctest::Approx(cam.centreY()).epsilon(0.001));
}

TEST_CASE("CollabPresenceBar: up is up and right is right")
{
    // The Y flip in one assertion: a participant floating ABOVE the camera must
    // draw in the upper half of the image, where screen y is SMALLER.
    const Cam cam;

    const auto above = cam.place({ 0.0f, 2.0f, -10.0f });
    REQUIRE(above.onScreen);
    CHECK(above.y < cam.centreY());
    CHECK(above.x == doctest::Approx(cam.centreX()).epsilon(0.001));

    const auto below = cam.place({ 0.0f, -2.0f, -10.0f });
    REQUIRE(below.onScreen);
    CHECK(below.y > cam.centreY());

    const auto right = cam.place({ 2.0f, 0.0f, -10.0f });
    REQUIRE(right.onScreen);
    CHECK(right.x > cam.centreX());

    const auto left = cam.place({ -2.0f, 0.0f, -10.0f });
    REQUIRE(left.onScreen);
    CHECK(left.x < cam.centreX());
}

TEST_CASE("CollabPresenceBar: someone behind you is pinned, never drawn in front")
{
    // The failure this rules out: the projection mirrors a point behind the eye
    // through the origin, so somebody standing behind and to the LEFT would be
    // drawn in front and to the right — confidently, and wrongly.
    const Cam cam;
    const auto m = cam.place({ -3.0f, 0.0f, 10.0f });   // behind, to the left

    CHECK_FALSE(m.onScreen);
    // Pinned to the left edge…
    CHECK(m.x < cam.centreX());
    // …with the arrow pointing left (π radians, allowing for the wrap).
    CHECK(std::abs(std::cos(m.arrowAngle) + 1.0f) < 0.001f);
}

TEST_CASE("CollabPresenceBar: a pinned marker stays inside the image")
{
    const Cam cam;
    constexpr float inset = 22.0f;

    const glm::vec3 offscreen[] = {
        {  0.0f,  0.0f,  10.0f },   // directly behind
        { 60.0f,  0.0f, -10.0f },   // far right, in front
        {-60.0f,  0.0f, -10.0f },
        {  0.0f, 60.0f, -10.0f },
        {  0.0f,-60.0f, -10.0f },
        { 40.0f, 40.0f,  10.0f },   // behind and off to a corner
    };
    for (const glm::vec3& p : offscreen)
    {
        const auto m = cam.place(p, inset);
        CHECK_FALSE(m.onScreen);
        CHECK(m.x >= cam.minX + inset - 0.5f);
        CHECK(m.x <= cam.maxX - inset + 0.5f);
        CHECK(m.y >= cam.minY + inset - 0.5f);
        CHECK(m.y <= cam.maxY - inset + 0.5f);
    }
}

TEST_CASE("CollabPresenceBar: the arrow points the way you have to turn")
{
    const Cam cam;

    // In front but far off to the right: pinned right, arrow right.
    const auto right = cam.place({ 60.0f, 0.0f, -10.0f });
    REQUIRE_FALSE(right.onScreen);
    CHECK(std::cos(right.arrowAngle) > 0.9f);

    // Above: pinned up, arrow up — which in screen space is NEGATIVE y, so the
    // sine is negative. Getting this backwards sends people the wrong way.
    const auto up = cam.place({ 0.0f, 60.0f, -10.0f });
    REQUIRE_FALSE(up.onScreen);
    CHECK(std::sin(up.arrowAngle) < -0.9f);
}

TEST_CASE("CollabPresenceBar: directly behind and dead centre picks a direction")
{
    // Degenerate: no direction is more correct than any other. What matters is
    // that it does not produce a NaN and does not land outside the image.
    const Cam cam;
    const auto m = cam.place({ 0.0f, 0.0f, 10.0f });

    CHECK_FALSE(m.onScreen);
    CHECK(std::isfinite(m.x));
    CHECK(std::isfinite(m.y));
    CHECK(m.x >= cam.minX);
    CHECK(m.x <= cam.maxX);
    CHECK(m.y >= cam.minY);
    CHECK(m.y <= cam.maxY);
}

TEST_CASE("CollabPresenceBar: a degenerate viewport rectangle draws nothing")
{
    Cam cam;
    cam.maxX = cam.minX;
    const auto m = cam.place({ 0.0f, 0.0f, -10.0f });
    CHECK_FALSE(m.onScreen);
}

// ─── Larger assets over the session ──────────────────────────────────────────
// A session normally leaves meshes, textures and audio to source control. A
// HOST may decide otherwise, and then everything below changes at once: who is
// allowed in, what a save publishes, and what a reimport does. These drive the
// real two-controller path, because the interesting part is precisely that the
// two sides end up agreeing.

namespace {

// A host with the flag as given, and a client that has NOT joined yet — the
// tests below care about the join itself, so they start it themselves.
bool openHostOnly(Session& s, bool hostSyncsLarge) {
    s.hostWorld.createEntity("Cube");
    s.host.setWorld(&s.hostWorld);
    s.host.setSyncLargeAssets(hostSyncsLarge);
    s.client.setWorld(&s.clientWorld);
    s.client.onWorldReplaced([&s] { s.client.seedNetIds(); });
    return s.host.startHosting(0, "Anna");
}

} // namespace

TEST_CASE("Larger assets: a host that carries them turns away an editor that has not agreed")
{
    Session s;
    REQUIRE(openHostOnly(s, /*hostSyncsLarge=*/true));
    REQUIRE_FALSE(s.client.syncLargeAssetsSetting());   // the default, and the point

    REQUIRE(s.client.joinSession("127.0.0.1", s.host.port(), s.host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.client.largeAssetsPrompt(); }));

    // Refused, but as a QUESTION — the flag is what the panel turns into a
    // dialog. Reported as a plain failure it would be a dead end for someone who
    // would have agreed in a second.
    CHECK(s.client.status() == CollabController::Status::Failed);
    CHECK_FALSE(s.client.inSession());
    // The cost is what the user is deciding on, so it has to be in the sentence.
    CHECK(s.client.lastError().find("considerably more data") != std::string::npos);
    // And the host really did not admit them.
    CHECK(s.host.participants().size() == 1);

    s.client.leave();
    s.host.leave();
}

TEST_CASE("Larger assets: agreeing re-dials the same host and gets in")
{
    Session s;
    REQUIRE(openHostOnly(s, /*hostSyncsLarge=*/true));

    REQUIRE(s.client.joinSession("127.0.0.1", s.host.port(), s.host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.client.largeAssetsPrompt(); }));

    // What the panel's "Enable and join" does. The address, port, code and name
    // all come from what the controller remembered, which is the whole reason it
    // remembers them: the user answered a dialog, not a connection form.
    REQUIRE(s.client.retryJoinWithLargeAssets());
    REQUIRE(pumpUntil(s.host, s.client, [&] {
        return s.client.status() == CollabController::Status::Joined;
    }));

    CHECK_FALSE(s.client.largeAssetsPrompt());   // answered, so no longer asked
    CHECK(s.client.syncLargeAssetsSetting());
    // Both sides agree on what the session is. That agreement is what every
    // publishing decision on either machine is about to be made against.
    CHECK(s.host.sessionSyncsLargeAssets());
    CHECK(s.client.sessionSyncsLargeAssets());

    s.client.leave();
    s.host.leave();
}

TEST_CASE("Larger assets: a guest willing to send them still follows a host that will not")
{
    // The reverse is not an error and must not be treated as one: the host
    // decides what the session carries, so the guest simply joins and holds its
    // meshes back. Refusing here would deny a join over a difference that costs
    // nobody anything.
    Session s;
    REQUIRE(openHostOnly(s, /*hostSyncsLarge=*/false));
    s.client.setSyncLargeAssets(true);

    REQUIRE(s.client.joinSession("127.0.0.1", s.host.port(), s.host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(s.host, s.client, [&] {
        return s.client.status() == CollabController::Status::Joined;
    }));
    CHECK_FALSE(s.client.largeAssetsPrompt());

    // It kept its own SETTING — that is a persisted preference and no session
    // gets to rewrite it — but it obeys the SESSION.
    CHECK(s.client.syncLargeAssetsSetting());
    CHECK_FALSE(s.client.sessionSyncsLargeAssets());
    CHECK_FALSE(s.client.assetTypeTravels(HE::AssetType::StaticMesh));
    CHECK(s.client.assetTypeTravels(HE::AssetType::Material));

    // And it holds back in practice, not just in the predicate. Bob reimports a
    // mesh he holds the lock on: with the setting alone deciding, the bytes
    // would go out; with the session deciding, the fact does instead.
    HE::Ed::NotificationStore hostNotes;
    s.host.setNotifications(&hostNotes);

    bool bytesArrived = false;
    s.host.onRemoteAsset([&](const std::string&, const std::vector<std::uint8_t>&) {
        bytesArrived = true;
    });

    const std::string key  = "Content/Meshes/Crate.hasset";
    const fs::path    file = writeHAsset("he_collab_crate.hasset",
                                         HE::AssetType::StaticMesh, "crate-v2");
    s.client.requestAssetLock(key);
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.client.ownsAssetLock(key); }));

    s.client.publishReimport(key, file.string());
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !hostNotes.snapshot().empty(); }));

    CHECK_FALSE(bytesArrived);
    const HE::Ed::Notification n = findNote(hostNotes, "Crate.hasset");
    CHECK(n.text.find("source control") != std::string::npos);

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(file);
}

TEST_CASE("Larger assets: with the session carrying them, a reimported mesh travels")
{
    // The exact behaviour the previous commit left type-gated, and the reason
    // the setting is worth having: the peers no longer have to go to source
    // control for a file one of them just rebuilt.
    Session s;
    REQUIRE(openHostOnly(s, /*hostSyncsLarge=*/true));
    s.client.setSyncLargeAssets(true);

    REQUIRE(s.client.joinSession("127.0.0.1", s.host.port(), s.host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(s.host, s.client, [&] {
        return s.client.status() == CollabController::Status::Joined;
    }));

    HE::Ed::NotificationStore clientNotes;
    s.client.setNotifications(&clientNotes);

    std::string               gotPath;
    std::vector<std::uint8_t> got;
    s.client.onRemoteAsset([&](const std::string& p, const std::vector<std::uint8_t>& b) {
        gotPath = p; got = b;
    });

    const std::string key  = "Content/Meshes/Boulder.hasset";
    const fs::path    file = writeHAsset("he_collab_boulder.hasset",
                                         HE::AssetType::StaticMesh, "boulder-v2");

    s.host.requestAssetLock(key);
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.host.ownsAssetLock(key); }));

    s.host.publishReimport(key, file.string());
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !got.empty(); }));

    CHECK(gotPath == key);
    CHECK(std::string(got.begin(), got.end()).find("boulder-v2") != std::string::npos);
    // The bytes went, so nobody is told to go and fetch them — being sent a file
    // AND told to pull it is the contradiction this replaces.
    CHECK(clientNotes.snapshot().empty());

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(file);
}

TEST_CASE("Larger assets: an ordinary save of a mesh travels too once the session carries them")
{
    Session s;
    REQUIRE(openHostOnly(s, /*hostSyncsLarge=*/true));
    s.client.setSyncLargeAssets(true);

    REQUIRE(s.client.joinSession("127.0.0.1", s.host.port(), s.host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(s.host, s.client, [&] {
        return s.client.status() == CollabController::Status::Joined;
    }));

    std::vector<std::uint8_t> got;
    s.client.onRemoteAsset([&](const std::string&, const std::vector<std::uint8_t>& b) {
        got = b;
    });

    const std::string key  = "Content/Textures/Wall.hasset";
    const fs::path    file = writeHAsset("he_collab_wall.hasset",
                                         HE::AssetType::Texture, "wall-v2");

    // publishAsset, not publishReimport: the two used to make the same decision
    // through two copies of it, which is exactly how they drift apart.
    s.host.publishAsset(key, file.string());
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !got.empty(); }));
    CHECK(std::string(got.begin(), got.end()).find("wall-v2") != std::string::npos);

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(file);
}

TEST_CASE("Larger assets: the rule cannot be changed while a session is running")
{
    // Half a session running one rule and half the other is a group that quietly
    // holds different files — which is why the setting is locked rather than
    // merely discouraged, and why the lock lives here and not only in the UI
    // that greys the checkbox out.
    Session s;
    REQUIRE(openHostOnly(s, /*hostSyncsLarge=*/false));

    CHECK(s.host.largeAssetSyncLocked());
    s.host.setSyncLargeAssets(true);
    CHECK_FALSE(s.host.syncLargeAssetsSetting());
    CHECK_FALSE(s.host.sessionSyncsLargeAssets());

    // Connecting counts as running for this: the join request that is already in
    // flight carries the answer, so the window closed when the connect started
    // and not when the snapshot landed.
    REQUIRE(s.client.joinSession("127.0.0.1", s.host.port(), s.host.joinCode(), "Bob"));
    CHECK(s.client.largeAssetSyncLocked());
    s.client.setSyncLargeAssets(true);
    CHECK_FALSE(s.client.syncLargeAssetsSetting());

    s.client.leave();
    s.host.leave();

    // And out of a session it is an ordinary setting again.
    CHECK_FALSE(s.host.largeAssetSyncLocked());
    s.host.setSyncLargeAssets(true);
    CHECK(s.host.syncLargeAssetsSetting());
}

TEST_CASE("Larger assets: outside a session the local setting is the answer")
{
    // assetTypeTravels is asked by code that also runs with no session at all.
    // Answering a hard "no" there would make the same question have two answers
    // depending only on when it was asked.
    CollabController c;
    CHECK(c.assetTypeTravels(HE::AssetType::Material));
    CHECK_FALSE(c.assetTypeTravels(HE::AssetType::StaticMesh));

    c.setSyncLargeAssets(true);
    CHECK(c.assetTypeTravels(HE::AssetType::StaticMesh));
    CHECK(c.assetTypeTravels(HE::AssetType::Audio));
    // The static type rule is untouched by any of this — it is HE_Core's answer
    // about the asset kind, and it has callers outside the editor.
    CHECK_FALSE(CollabController::isSyncableAssetType(HE::AssetType::StaticMesh));
}

// ─── How big a file may travel ───────────────────────────────────────────────
// The ceiling is the user's to set, and the two ends set it separately. What
// these check is the half a user never sees coming: whose limit refused a file,
// and whether anybody was told.

TEST_CASE("Transfer ceiling: a hand-edited config cannot ask for more than the cap")
{
    // This value comes out of config.json, which is a text file somebody can put
    // a 4000 in. Clamped rather than refused, because a refusal would leave the
    // editor running on a number it had already rejected.
    CollabController c;
    CHECK(c.maxAssetMB() == 64);   // the default, and what an untouched config says

    c.setMaxAssetMB(4000);
    CHECK(c.maxAssetMB() == CollabController::kMaxAssetMB);
    c.setMaxAssetMB(0);
    CHECK(c.maxAssetMB() == CollabController::kMinAssetMB);
    c.setMaxAssetMB(-1);
    CHECK(c.maxAssetMB() == CollabController::kMinAssetMB);

    c.setMaxAssetMB(128);
    CHECK(c.maxAssetMB() == 128);
}

TEST_CASE("Transfer ceiling: a file over this machine's limit is not sent, and the notice says where the limit is")
{
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore hostNotes;
    s.host.setNotifications(&hostNotes);

    bool bytesArrived = false;
    s.client.onRemoteAsset([&](const std::string&, const std::vector<std::uint8_t>&) {
        bytesArrived = true;
    });

    // A material, so nothing about the large-asset rule is involved: this is
    // purely the size ceiling refusing a file of a kind that always travels.
    s.host.setMaxAssetMB(1);
    const std::string key  = "Content/Materials/Marble.hasset";
    // Half a megabyte over the ceiling, so the rounded-up "2 MB" in the sentence
    // is the file and not the header that HAsset::Writer puts in front of it.
    const fs::path    file = writeHAsset("he_collab_marble.hasset",
                                         HE::AssetType::Material,
                                         std::string(3u * 512u * 1024u, 'm'));

    s.host.publishAsset(key, file.string());
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !hostNotes.snapshot().empty(); }));

    CHECK_FALSE(bytesArrived);
    const HE::Ed::Notification n = findNote(hostNotes, "Marble.hasset");
    CHECK(n.level == HE::Ed::NoteLevel::Important);
    CHECK(n.text.find("was not sent") != std::string::npos);
    // The three things a reader needs and cannot work out: how big it was, what
    // the limit is, and where that limit is changed. Without the last one this is
    // a complaint rather than something anyone can act on.
    CHECK(n.detail.find("2 MB") != std::string::npos);
    CHECK(n.detail.find("1 MB") != std::string::npos);
    CHECK(n.detail.find("Preferences") != std::string::npos);

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(file);
}

TEST_CASE("Transfer ceiling: the receiving machine refuses a file its sender was happy to send")
{
    // The asymmetry that makes this worth a notification at all. Anna's ceiling
    // let the file go, so on her machine the save simply worked and nothing will
    // ever say otherwise. Bob's is the lower one, and his editor is the only
    // place in the session that knows the file is not coming.
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore clientNotes;
    s.client.setNotifications(&clientNotes);

    bool bytesArrived = false;
    s.client.onRemoteAsset([&](const std::string&, const std::vector<std::uint8_t>&) {
        bytesArrived = true;
    });

    // Set INSIDE the session, which is also the test that it reaches the live
    // one: the notice tells people to raise this and try again, and that advice
    // is a lie if the new number only takes effect on the next join.
    s.client.setMaxAssetMB(1);

    const std::string key  = "Content/Materials/Granite.hasset";
    const fs::path    file = writeHAsset("he_collab_granite.hasset",
                                         HE::AssetType::Material,
                                         std::string(3u * 512u * 1024u, 'g'));

    s.host.publishAsset(key, file.string());
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !clientNotes.snapshot().empty(); }));

    // Nothing was written here, so what is on this disk is still the old file —
    // and the notice has to say so, or the reader assumes a partial one landed.
    CHECK_FALSE(bytesArrived);
    const HE::Ed::Notification n = findNote(clientNotes, "Granite.hasset");
    CHECK(n.level == HE::Ed::NoteLevel::Important);
    CHECK(n.text.find("Anna") != std::string::npos);          // who sent it
    CHECK(n.text.find("refused") != std::string::npos);
    CHECK(n.detail.find("their limit is higher") != std::string::npos);
    CHECK(n.detail.find("Preferences") != std::string::npos);

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(file);
}

TEST_CASE("Transfer ceiling: the sender is told when the far end would not take the file")
{
    // The half that used to be missing entirely. Bob's ceiling let the file go,
    // so nothing on Bob's machine failed and nothing on Bob's machine would ever
    // have said a word; Anna's is the lower one and hers was the only editor that
    // knew. Two people then held different files, and the one who could act — the
    // one still looking at the file — was the one nobody told.
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore clientNotes;
    s.client.setNotifications(&clientNotes);

    bool bytesArrived = false;
    s.host.onRemoteAsset([&](const std::string&, const std::vector<std::uint8_t>&) {
        bytesArrived = true;
    });

    // Anna (the host) will not take more than a megabyte; Bob is at the default
    // and has no reason to think anything is wrong.
    s.host.setMaxAssetMB(1);

    const std::string key  = "Content/Materials/Basalt.hasset";
    const fs::path    file = writeHAsset("he_collab_basalt.hasset",
                                         HE::AssetType::Material,
                                         std::string(3u * 512u * 1024u, 'b'));

    s.client.requestAssetLock(key);
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.client.ownsAssetLock(key); }));

    s.client.publishAsset(key, file.string());
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !clientNotes.snapshot().empty(); }));

    CHECK_FALSE(bytesArrived);
    const HE::Ed::Notification n = findNote(clientNotes, "Basalt.hasset");
    CHECK(n.level == HE::Ed::NoteLevel::Important);
    CHECK(n.text.find("Anna") != std::string::npos);           // who refused it
    CHECK(n.text.find("could not accept") != std::string::npos);
    CHECK(n.detail.find("2 MB") != std::string::npos);          // how big it was
    // THEIR ceiling, which this machine has no other way of learning — and the
    // direction of the asymmetry, because the reader's own limit is fine and
    // raising it would achieve precisely nothing.
    CHECK(n.detail.find("1 MB") != std::string::npos);
    CHECK(n.detail.find("their limit is lower") != std::string::npos);
    // A save, so they still hold the older file — and the one channel that does
    // carry a file this size.
    CHECK(n.detail.find("older version") != std::string::npos);
    CHECK(n.detail.find("source control") != std::string::npos);

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(file);
}

TEST_CASE("Transfer ceiling: a third editor's refusal is carried back through the host to the sender")
{
    // The route two participants cannot exercise. Bob saves, Anna (host) takes it
    // happily, and Cara will not — and Cara cannot say so to Bob, because clients
    // never address one another. The refusal goes to Anna, who is the only peer
    // that can reach Bob, and Anna forwards it. Bob is left with a file that
    // reached one collaborator and not the other, which is precisely the state
    // nobody was being told about.
    HorizonWorld annaWorld, bobWorld, caraWorld;
    annaWorld.createEntity("Cube");

    CollabController anna, bob, cara;
    anna.setWorld(&annaWorld);
    REQUIRE(anna.startHosting(0, "Anna"));

    bob.setWorld(&bobWorld);
    bob.onWorldReplaced([&bob] { bob.seedNetIds(); });
    cara.setWorld(&caraWorld);
    cara.onWorldReplaced([&cara] { cara.seedNetIds(); });

    REQUIRE(bob.joinSession("127.0.0.1", anna.port(), anna.joinCode(), "Bob"));
    REQUIRE(cara.joinSession("127.0.0.1", anna.port(), anna.joinCode(), "Cara"));
    REQUIRE(pumpUntil3(anna, bob, cara, [&] {
        return bob.status()  == CollabController::Status::Joined &&
               cara.status() == CollabController::Status::Joined &&
               anna.participants().size() == 3;
    }));

    HE::Ed::NotificationStore bobNotes, annaNotes, caraNotes;
    bob.setNotifications(&bobNotes);
    anna.setNotifications(&annaNotes);
    cara.setNotifications(&caraNotes);

    int annaGot = 0, caraGot = 0;
    anna.onRemoteAsset([&](const std::string&, const std::vector<std::uint8_t>&) { ++annaGot; });
    cara.onRemoteAsset([&](const std::string&, const std::vector<std::uint8_t>&) { ++caraGot; });

    // Only Cara is tight. Bob and Anna are at the default, so from both of their
    // points of view this save is entirely ordinary.
    cara.setMaxAssetMB(1);

    const std::string key  = "Content/Materials/Slate.hasset";
    const fs::path    file = writeHAsset("he_collab_slate.hasset",
                                         HE::AssetType::Material,
                                         std::string(3u * 512u * 1024u, 's'));

    bob.requestAssetLock(key);
    REQUIRE(pumpUntil3(anna, bob, cara, [&] { return bob.ownsAssetLock(key); }));

    bob.publishAsset(key, file.string());
    REQUIRE(pumpUntil3(anna, bob, cara, [&] { return !bobNotes.snapshot().empty(); }));

    // It really did reach one of them and not the other — the split this notice
    // exists to describe.
    CHECK(annaGot == 1);
    CHECK(caraGot == 0);

    const HE::Ed::Notification n = findNote(bobNotes, "Slate.hasset");
    CHECK(n.level == HE::Ed::NoteLevel::Important);
    // Named, and named correctly: the refusal came from Cara and was merely
    // carried by Anna. A message that blamed the messenger would send Bob to ask
    // the wrong person to change a setting.
    CHECK(n.text.find("Cara") != std::string::npos);
    CHECK(n.text.find("Anna") == std::string::npos);
    CHECK(n.detail.find("2 MB") != std::string::npos);
    CHECK(n.detail.find("1 MB") != std::string::npos);

    // Anna forwarded it and was not herself refused anything, so she has nothing
    // to be told. A refusal that fanned out like an asset would have landed here.
    CHECK(annaNotes.snapshot().empty());

    // Cara still gets her own side of it: her machine refused a file, and that is
    // a different sentence with a different fix from the one Bob is reading.
    const HE::Ed::Notification c = findNote(caraNotes, "Slate.hasset");
    CHECK(c.level == HE::Ed::NoteLevel::Important);
    CHECK(c.text.find("refused") != std::string::npos);

    // And exactly one notice each: a refusal that could be refused in turn, or
    // that travelled the asset path, would still be going round.
    CHECK(bobNotes.snapshot().size()  == 1);
    CHECK(caraNotes.snapshot().size() == 1);

    cara.leave();
    bob.leave();
    anna.leave();
    he_test::removeQuiet(file);
}

TEST_CASE("Transfer ceiling: a refused CREATE is settled by the refusal, not left waiting for ever")
{
    // The state a refusal used to leave behind, and the reason this is not just a
    // missing notification. A create is remembered under its key until the host's
    // verdict comes back — but a create refused on ARRIVAL never reaches the
    // arbitration that would send one, because the host drops the frame on its
    // size before a byte is assembled. The entry then waits for an answer that
    // was never going to be sent, and while it waits it parks every OTHER peer's
    // create for that same path. One oversized file would quietly stop anybody in
    // the session from ever creating that asset. The refusal is the verdict.
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore clientNotes;
    s.client.setNotifications(&clientNotes);

    // Two resolvers pointing at two different names, because both editors are on
    // this one machine: sharing a path would have the host find its own copy of
    // the file and call the name taken.
    const fs::path dir = fs::temp_directory_path();
    s.host.setLocalPathResolver([&dir](const std::string& key) {
        return (dir / ("he_anna_" + fs::path(key).filename().string())).string();
    });
    s.client.setLocalPathResolver([&dir](const std::string& key) {
        return (dir / ("he_bob_" + fs::path(key).filename().string())).string();
    });

    s.host.setMaxAssetMB(1);

    const std::string key = "Content/Materials/Fresh.hasset";
    const fs::path    big = writeHAsset("he_collab_fresh_big.hasset",
                                        HE::AssetType::Material,
                                        std::string(3u * 512u * 1024u, 'f'));

    s.client.publishAssetCreate(key, big.string());
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !clientNotes.snapshot().empty(); }));

    const HE::Ed::Notification n = findNote(clientNotes, "Fresh.hasset");
    CHECK(n.level == HE::Ed::NoteLevel::Important);
    // A create, so the clause about what they are left holding is the other one:
    // there is no older version over there to fall back on.
    CHECK(n.detail.find("does not exist at all") != std::string::npos);
    CHECK(n.detail.find("older version") == std::string::npos);

    // And now the part that proves the entry is gone. Anna creates something at
    // the SAME key; Bob has no create of his own outstanding any more, so the
    // bytes are applied instead of being held back behind one. With the entry
    // still dangling this callback never fires at all.
    std::string applied;
    s.client.onRemoteAsset([&](const std::string& p, const std::vector<std::uint8_t>&) {
        applied = p;
    });

    const fs::path small = writeHAsset("he_collab_fresh_small.hasset",
                                       HE::AssetType::Material, "fresh-v1");
    s.host.publishAssetCreate(key, small.string());
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !applied.empty(); }));
    CHECK(applied == key);

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(big);
    he_test::removeQuiet(small);
}

TEST_CASE("Transfer ceiling: a file everyone can take produces no notice anywhere")
{
    // The silence that has to survive all of this. A refusal path that fired on
    // an ordinary save would put a Problem in front of every collaborator for
    // every file that worked — worse than the silence it was built to end.
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore hostNotes, clientNotes;
    s.host.setNotifications(&hostNotes);
    s.client.setNotifications(&clientNotes);

    bool bytesArrived = false;
    s.client.onRemoteAsset([&](const std::string&, const std::vector<std::uint8_t>&) {
        bytesArrived = true;
    });

    const std::string key  = "Content/Materials/Chalk.hasset";
    const fs::path    file = writeHAsset("he_collab_chalk.hasset",
                                         HE::AssetType::Material, "chalk-v1");

    s.host.requestAssetLock(key);
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.host.ownsAssetLock(key); }));

    s.host.publishAsset(key, file.string());
    REQUIRE(pumpUntil(s.host, s.client, [&] { return bytesArrived; }));

    CHECK(hostNotes.snapshot().empty());
    CHECK(clientNotes.snapshot().empty());

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(file);
}

TEST_CASE("Transfer ceiling: a PEER's refusal is not a verdict, so a pending create survives it")
{
    // The gate the review found missing. A create refused by the HOST arrives
    // before arbitration and genuinely has no verdict coming, so settling on it
    // is right. A refusal from a PEER is the opposite case: a peer only ever
    // sees a create the host already accepted and relayed, so our verdict exists
    // and is on its way. Settling on that one throws it away — onOwnCreateAnswered
    // drops what it no longer has an entry for, so a NameTaken would never rename
    // the file and never say so — and it releases anything held back for the path
    // OVER the file we just wrote, which is the exact overwrite the deferred-create
    // machinery exists to prevent.
    //
    // Since the refuser id is stamped by the host from the connection, this is
    // also what stops any joined peer from handing another peer a create verdict
    // in the host's name.
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore clientNotes;
    s.client.setNotifications(&clientNotes);

    const fs::path dir = fs::temp_directory_path();
    s.host.setLocalPathResolver([&dir](const std::string& key) {
        return (dir / ("he_anna_" + fs::path(key).filename().string())).string();
    });
    s.client.setLocalPathResolver([&dir](const std::string& key) {
        return (dir / ("he_bob_" + fs::path(key).filename().string())).string();
    });

    const std::string key = "Content/Materials/Peer.hasset";
    const fs::path    file = writeHAsset("he_collab_peer_create.hasset",
                                         HE::AssetType::Material, "peer-v1");

    // Bob creates. Nobody refuses it on the way in — the ceilings are wide open —
    // so the host arbitrates and Bob's entry is waiting for THAT answer.
    s.client.publishAssetCreate(key, file.string());

    // Checked WITHOUT pumping in between, and that is the whole shape of the
    // test: over loopback the host arbitrates within a pump or two and settles
    // the entry legitimately, so a refusal delivered after one would prove
    // nothing about what the refusal itself did.
    REQUIRE(s.client.debugHasPendingCreate(key));

    // A peer's refusal for the same key, from someone who is not the host: it
    // must change nothing about Bob's outstanding create.
    s.client.debugInjectAssetRefused(/*refuser=*/9999, key, /*bytes=*/8u * 1024u * 1024u,
                                     /*theirLimit=*/1u * 1024u * 1024u, /*wasCreate=*/true);
    CHECK(s.client.debugHasPendingCreate(key));

    // Told about it, though — the notification is the honest half and stays.
    CHECK(findNote(clientNotes, "Peer.hasset").level == HE::Ed::NoteLevel::Important);

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(file);
}

// ─── The claim a reimport holds ──────────────────────────────────────────────
// Asking whether an asset is free and then writing it are two moments, and the
// gate used to do only the first. These cover what the lease does with the
// second one — and, as much as anything, what it must NOT do: give back a lock
// that was never its to give.

namespace {

// Is this path in the list of asset locks we hold or have asked for? The list
// is what the editor's own sweeper releases from, so a path left in it (or
// wrongly taken out of it) is a lock that outlives its reason.
bool recordsLock(const CollabController& c, const std::string& path) {
    for (const std::string& held : c.heldAssetLocks()) {
        if (held == path) return true;
    }
    return false;
}

} // namespace

TEST_CASE("Reimport: the lock is held for the whole write and given back after")
{
    Session s;
    REQUIRE(openSession(s));

    const std::string asset = "Content/Meshes/Boulder.hasset";
    REQUIRE_FALSE(s.host.ownsAssetLock(asset));

    {
        const CollabController::AssetWriteLease write = s.host.beginBackgroundWrite(asset);
        REQUIRE(write.allowed());
        // It CLAIMED something — that is the whole difference from the gate that
        // only asked. A host grants itself inline, so there is no window at all
        // here: the lock is genuinely ours before the first byte is written.
        CHECK(write.holdsLock());
        CHECK_FALSE(write.pending());
        CHECK(s.host.ownsAssetLock(asset));

        // And the peer can see it, which is what actually stops them: Bob's own
        // gate reads this table.
        REQUIRE(pumpUntil(s.host, s.client, [&] {
            return s.client.assetLockedByOther(asset);
        }));
        CHECK_FALSE(s.client.assetWritableNow(asset));
    }

    // Out of scope, so out of the lock table. A reimport that kept the asset
    // locked afterwards would be indistinguishable from a colleague who walked
    // away with a file open.
    CHECK_FALSE(s.host.ownsAssetLock(asset));
    CHECK_FALSE(recordsLock(s.host, asset));
    REQUIRE(pumpUntil(s.host, s.client, [&] {
        return !s.client.assetLockedByOther(asset);
    }));

    s.client.leave();
    s.host.leave();
}

TEST_CASE("Reimport: a lock we were already holding is not given away by the write")
{
    Session s;
    REQUIRE(openSession(s));

    const std::string asset = "Content/Materials/Wall.hasset";

    // Anna has it open in a tab and holds the lock.
    s.host.requestAssetLock(asset);
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.host.ownsAssetLock(asset); }));

    {
        const CollabController::AssetWriteLease write = s.host.beginBackgroundWrite(asset);
        // Allowed — it is the same user, and the lock says so.
        REQUIRE(write.allowed());
        // But this lease claimed NOTHING, so it has nothing to give back. The
        // bug it is avoiding: the tab is still open when the import finishes,
        // and dropping the lock here would flip the user's own editor to
        // read-only for a peer to walk into, with nothing of theirs behind it.
        CHECK_FALSE(write.holdsLock());
    }

    CHECK(s.host.ownsAssetLock(asset));
    CHECK(recordsLock(s.host, asset));

    // The same rule for a lock that has only been ASKED for. On a client the
    // grant is a round trip away, so a tab that started editing a moment ago is
    // in exactly this state — and it wants the lock just as much.
    const std::string other = "Content/Materials/Floor.hasset";
    s.client.requestAssetLock(other);          // deliberately not pumped
    REQUIRE(recordsLock(s.client, other));
    {
        const CollabController::AssetWriteLease write = s.client.beginBackgroundWrite(other);
        REQUIRE(write.allowed());
        CHECK_FALSE(write.holdsLock());
    }
    CHECK(recordsLock(s.client, other));

    s.client.leave();
    s.host.leave();
}

TEST_CASE("Reimport: a client's claim that lands late is handed straight back")
{
    // The leak this closes: a client cannot release a lock it has not been
    // granted, and a background write is always faster than the round trip. The
    // grant therefore arrives at a machine that has already finished — and
    // without the deferred release it would sit there for the rest of the
    // session, held by nobody, with the asset read-only for everyone else.
    Session s;
    REQUIRE(openSession(s));

    const std::string asset = "Content/Meshes/Pillar.hasset";

    {
        const CollabController::AssetWriteLease write = s.client.beginBackgroundWrite(asset);
        REQUIRE(write.allowed());
        CHECK(write.holdsLock());
        // Honest about what it has: the request is on the wire, the answer is
        // not back, and nothing in this call stack can wait for it.
        CHECK(write.pending());
        CHECK_FALSE(s.client.ownsAssetLock(asset));
    }

    // The host grants it, and it comes back within the same breath.
    //
    // The client's own view is part of the wait, not an assertion after it. It
    // reads the REPLICATED table, which is a relay behind the host's by
    // construction: the host clears its entry the moment the release lands and
    // only then broadcasts the update, so a loop that stops at the host's state
    // stops exactly one hop before the client has heard. On loopback the two
    // usually happen inside one pump and the shortcut passes; on a loaded CI
    // machine they do not, which is what made this fail there and nowhere else.
    // Waiting on both is not weaker — pumpUntil times out and REQUIRE fails if
    // the lock is never handed back, which is the regression this guards.
    bool sawTheClaim = false;
    REQUIRE(pumpUntil(s.host, s.client, [&] {
        const HE::Net::LockInfo* l = s.host.assetLockInfo(asset);
        if (l) sawTheClaim = true;
        return sawTheClaim && l == nullptr &&
               !s.client.ownsAssetLock(asset) && !recordsLock(s.client, asset);
    }));
    CHECK(sawTheClaim);
    // Free for the next person, which is the only thing anyone else can observe.
    CHECK(s.host.assetWritableNow(asset));

    s.client.leave();
    s.host.leave();
}

TEST_CASE("Reimport: a claim that lost the race says so instead of diverging quietly")
{
    // The honest half of the optimistic client claim. The gate answers off the
    // replicated lock table, which is up to one round trip stale — so a lock
    // taken on the host a moment ago is invisible here, the write goes ahead,
    // and the deny arrives afterwards. Silence at that point is precisely the
    // silent fork this whole mechanism exists to prevent, one layer further out.
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore notes;
    s.client.setNotifications(&notes);

    const std::string asset = "Content/Meshes/Column.hasset";

    // Anna takes it — granted inline on the host, and deliberately NOT pumped,
    // so Bob's table still says the asset is free. That IS the window.
    s.host.requestAssetLock(asset);
    REQUIRE(s.host.ownsAssetLock(asset));
    REQUIRE_FALSE(s.client.assetLockedByOther(asset));

    {
        const CollabController::AssetWriteLease write = s.client.beginBackgroundWrite(asset);
        // Bob is allowed and writes the file. Nothing on this machine can know
        // yet that the claim behind it is already lost.
        REQUIRE(write.allowed());
        CHECK(write.pending());
    }

    REQUIRE(pumpUntil(s.host, s.client, [&] {
        return !findNote(notes, "Column.hasset").text.empty();
    }));
    const HE::Ed::Notification n = findNote(notes, "Column.hasset");
    // A Problem, because two copies of that file may now differ and nothing else
    // in the editor will ever mention it — and it names who took it, because the
    // only way out is to go and ask them.
    CHECK(n.level == HE::Ed::NoteLevel::Important);
    CHECK(n.text.find("Anna") != std::string::npos);
    CHECK(n.text.find("reimported") != std::string::npos);

    // And Bob is left holding nothing: a lost race must not leave a claim behind
    // any more than a won one does.
    CHECK_FALSE(s.client.ownsAssetLock(asset));
    CHECK_FALSE(recordsLock(s.client, asset));
    CHECK(s.host.ownsAssetLock(asset));

    s.client.leave();
    s.host.leave();
}

TEST_CASE("Reimport: with no session the gate is a no-op that always succeeds")
{
    CollabController solo;   // never hosted, never joined
    const std::string asset = "Content/Meshes/Rock.hasset";

    const CollabController::AssetWriteLease write = solo.beginBackgroundWrite(asset);
    CHECK(write.allowed());
    // Nothing to arbitrate means nothing to claim and nothing to release — a
    // reimport outside a session must behave exactly as it did before any of
    // this existed.
    CHECK_FALSE(write.holdsLock());
    CHECK_FALSE(write.pending());

    // The two ways the content browser reaches this with nothing behind it: no
    // controller (a panel drawn by tooling), and an asset that resolves to no
    // session key at all. Both permit the write — a lease built by hand would
    // default to refusing, which is why they go through this door.
    CHECK(CollabController::beginBackgroundWrite(nullptr, asset).allowed());
    CHECK(CollabController::beginBackgroundWrite(&solo, "").allowed());
}

// ─── How much of the notification list a peer may have ───────────────────────

TEST_CASE("Notifications: one peer's flood is capped and summarised, another's is not")
{
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore notes;
    s.client.setNotifications(&notes);

    HE::Net::ParticipantId anna = 0;
    for (const HE::Net::Participant& p : s.client.participants()) {
        if (p.isHost) { anna = p.id; break; }
    }
    REQUIRE(anna != 0);

    // A refusal storm: every one names a DIFFERENT file, so the store's
    // collapse-identical-rows rule does nothing for it. That is the case the
    // rate limit exists for — the store bounds memory, not noise.
    const int storm = CollabController::kRemoteNoteBudget * 4;
    for (int i = 0; i < storm; ++i) {
        s.client.debugInjectAssetRefused(anna,
                                         "Content/Meshes/Rock" + std::to_string(i) + ".hasset",
                                         8u * 1024u * 1024u, 1u * 1024u * 1024u,
                                         /*wasCreate=*/false);
    }

    int rows = 0, summaryRows = 0;
    for (const HE::Ed::Notification& n : notes.snapshot()) {
        if (n.text.find("could not accept") != std::string::npos) ++rows;
        if (n.text.find("more messages than") != std::string::npos) ++summaryRows;
    }
    // The budget is what gets through, and the rest are accounted for rather
    // than swallowed: a limiter that goes quiet loses the one message that
    // mattered along with the noise.
    CHECK(rows == CollabController::kRemoteNoteBudget);
    // ONE summary for the whole burst — not one per dropped message. Posting
    // per drop only looked bounded because the store collapses a repeat of the
    // row behind it; with a second source alternating, nothing collapses and the
    // summary becomes the flood it replaced.
    CHECK(summaryRows == 1);
    const HE::Ed::Notification summary = findNote(notes, "more messages than");
    CHECK(summary.level == HE::Ed::NoteLevel::Important);
    CHECK(summary.text.find("Anna") != std::string::npos);

    // Somebody else, in the same breath. The budget is per bucket for exactly
    // this reason: a noisy peer must not be able to silence a quiet one, which
    // would hand any peer a way to hide what the others are saying. Anna's
    // window is spent; this one is not.
    s.client.debugInjectAssetRefused(/*refuser=*/4242, "Content/Meshes/Pebble.hasset",
                                     8u * 1024u * 1024u, 1u * 1024u * 1024u,
                                     /*wasCreate=*/false);
    CHECK_FALSE(findNote(notes, "Pebble.hasset").text.empty());

    s.client.leave();
    s.host.leave();
}

TEST_CASE("Notifications: an id that is in no roster cannot buy a fresh budget")
{
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore notes;
    s.client.setNotifications(&notes);

    // Two of the paths that feed the limiter read the actor out of the PAYLOAD
    // rather than off the connection, so a peer can put whatever it likes there.
    // If the budget were keyed on the raw value, every invented id would arrive
    // with a full budget of its own and the limit would not exist. They share
    // one bucket instead.
    const int storm = CollabController::kRemoteNoteBudget * 4;
    for (int i = 0; i < storm; ++i) {
        s.client.debugInjectAssetRefused(/*refuser=*/9000u + static_cast<std::uint32_t>(i),
                                         "Content/Meshes/Scrap" + std::to_string(i) + ".hasset",
                                         8u * 1024u * 1024u, 1u * 1024u * 1024u,
                                         /*wasCreate=*/false);
    }

    int rows = 0, summaryRows = 0;
    for (const HE::Ed::Notification& n : notes.snapshot()) {
        if (n.text.find("could not accept") != std::string::npos) ++rows;
        if (n.text.find("more messages than") != std::string::npos) ++summaryRows;
    }
    CHECK(rows == CollabController::kRemoteNoteBudget);
    CHECK(summaryRows == 1);

    s.client.leave();
    s.host.leave();
}

TEST_CASE("Notifications: what the user did themselves is never rate-limited")
{
    Session s;
    REQUIRE(openSession(s));

    HE::Ed::NotificationStore notes;
    s.client.setNotifications(&notes);

    const std::string asset = "Content/Meshes/Rock.hasset";
    s.host.requestAssetLock(asset);
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.client.assetLockedByOther(asset); }));

    // Bob clicks Reimport far more often than any budget would allow. Every one
    // of these is the answer to something HE just did — throttling them would
    // leave a menu item that silently does nothing, which is the exact outcome
    // this notice exists to prevent.
    const int tries = CollabController::kRemoteNoteBudget * 4;
    for (int i = 0; i < tries; ++i) {
        const CollabController::AssetWriteLease write = s.client.beginBackgroundWrite(asset);
        CHECK_FALSE(write.allowed());
    }

    // One ROW, because the store collapses a repeat of the same sentence — but
    // it counted every single one. A throttled message would have stopped
    // counting at the budget.
    const HE::Ed::Notification n = findNote(notes, "Rock.hasset");
    CHECK(n.level == HE::Ed::NoteLevel::Important);
    CHECK(n.count == tries);
    // And no summary row, because nothing was dropped. The needle has to be the
    // one the limiter actually writes: this said "was not shown", which was the
    // wording before the summary was rewritten to one row per burst, so it
    // matched nothing and passed no matter what the limiter did.
    CHECK(findNote(notes, "more messages than").text.empty());

    s.client.leave();
    s.host.leave();
}

// ─── Which new entities get a create message ─────────────────────────────────
// The rule EditorApplication::syncStructuralChanges applies, extracted so it can
// be driven directly (the application object is not in this binary).

TEST_CASE("Structural sync: a new subtree is ONE create, not one per entity")
{
    HorizonWorld world;
    const Entity root  = world.createEntity("PrefabRoot");
    const Entity armL  = world.createEntity("ArmL");
    const Entity armR  = world.createEntity("ArmR");
    const Entity handL = world.createEntity("HandL");
    REQUIRE(world.reparentEntity(armL,  root));
    REQUIRE(world.reparentEntity(armR,  root));
    REQUIRE(world.reparentEntity(handL, armL));

    auto& reg = world.registry();
    HE::Ed::StructEntitySet current;
    reg.view<entt::entity>().each([&](auto e) { current.insert(e); });

    // Nothing published yet — the world root included, because it exists before
    // any of this and the caller's set is simply "everything".
    HE::Ed::StructEntitySet known;
    known.insert(world.rootEntity());

    const std::vector<Entity> roots = HE::Ed::newSubtreeRoots(reg, current, known);
    // Exactly one message. serializeSubtree carries the descendants, so a
    // message per entity would make the receiver — which preserves uuids and
    // does not dedupe — build ArmL, ArmR and HandL a second time.
    REQUIRE(roots.size() == 1);
    CHECK(roots[0] == root);

    // And after it goes out, the whole subtree counts as published: leaving the
    // children unmarked sends them again on the very next pass.
    HE::Ed::markSubtreeKnown(reg, root, {}, known);
    CHECK(known.count(armL) == 1);
    CHECK(known.count(armR) == 1);
    CHECK(known.count(handL) == 1);
    CHECK(HE::Ed::newSubtreeRoots(reg, current, known).empty());
}

TEST_CASE("Structural sync: a child added to a KNOWN parent is its own create")
{
    HorizonWorld world;
    const Entity parent = world.createEntity("Rig");

    auto& reg = world.registry();
    HE::Ed::StructEntitySet known;
    known.insert(world.rootEntity());
    known.insert(parent);

    // The other half of the rule. Suppressing a create because the entity has a
    // parent would be the opposite bug: a peer would never hear about anything
    // added under an entity it already has.
    const Entity added = world.createEntity("Prop");
    REQUIRE(world.reparentEntity(added, parent));

    HE::Ed::StructEntitySet current;
    reg.view<entt::entity>().each([&](auto e) { current.insert(e); });

    const std::vector<Entity> roots = HE::Ed::newSubtreeRoots(reg, current, known);
    REQUIRE(roots.size() == 1);
    CHECK(roots[0] == added);
}

TEST_CASE("Structural sync: local-only entities are never recorded as published")
{
    HorizonWorld world;
    const Entity land  = world.createEntity("Landscape");
    const Entity chunk = world.createEntity("Chunk");
    REQUIRE(world.reparentEntity(chunk, land));

    auto& reg = world.registry();
    HE::Ed::StructEntitySet known;
    // Every peer regenerates these itself, so they are absent from the caller's
    // "everything that exists" set. Recording one would make the very next pass
    // read it as destroyed and publish a destroy for an entity no peer had.
    HE::Ed::markSubtreeKnown(reg, land, [&](Entity e) { return e == chunk; }, known);
    CHECK(known.count(land)  == 1);
    CHECK(known.count(chunk) == 0);
}

// ─── Topic 198 step 2: the entity-sync gaps ──────────────────────────────────

TEST_CASE("Structural sync: a move in the hierarchy is reported once, a fresh entity never")
{
    HorizonWorld world;
    const Entity a = world.createEntity("A");
    const Entity b = world.createEntity("B");
    auto& reg = world.registry();

    HE::Ed::StructEntitySet known{ world.rootEntity(), a, b };
    HE::Ed::StructParentMap parents;
    // First sight records, and reports nothing: B's create (or the snapshot)
    // already told the peers where it is.
    HE::Ed::recordMissingParents(reg, known, parents);
    CHECK(HE::Ed::reparentedSince(reg, known, parents).empty());

    REQUIRE(world.reparentEntity(b, a));
    const auto moved = HE::Ed::reparentedSince(reg, known, parents);
    REQUIRE(moved.size() == 1);
    CHECK((moved[0].entity == b));
    CHECK((moved[0].from == world.rootEntity()));
    CHECK((moved[0].to == a));

    // Pure: until the caller records the send, it keeps coming up (a reparent
    // the connection did not take is retried, not forgotten).
    CHECK(HE::Ed::reparentedSince(reg, known, parents).size() == 1);
    parents[b] = a;
    CHECK(HE::Ed::reparentedSince(reg, known, parents).empty());
}

TEST_CASE("Structural sync: a new group does not carry the entities it adopted")
{
    // Group makes a fresh entity and moves existing ones under it in one frame.
    // Inside the group's create the adopted entities would arrive a second time
    // on every peer (same uuids, preserved), next to the originals.
    HorizonWorld world;
    const Entity crate = world.createEntity("Crate");
    const Entity lamp  = world.createEntity("Lamp");
    auto& reg = world.registry();
    HE::Ed::StructEntitySet known{ world.rootEntity(), crate, lamp };

    const Entity group = world.createEntity("Group");
    const Entity label = world.createEntity("Label");   // genuinely new, under the group
    REQUIRE(world.reparentEntity(crate, group));
    REQUIRE(world.reparentEntity(lamp,  group));
    REQUIRE(world.reparentEntity(label, group));
    const auto childrenBefore = reg.get<HierarchyComponent>(group).children;

    std::vector<std::uint8_t> blob;
    {
        HE::Ed::DetachKnownDescendants adopted(reg, group, known);
        CHECK(adopted.detached().size() == 2);
        SceneSerializer ser;
        blob = ser.serializeSubtree(world, group);
    }
    // Put back exactly, order included.
    CHECK(reg.get<HierarchyComponent>(group).children == childrenBefore);
    CHECK((HE::Ed::structParentOf(reg, crate) == group));

    HorizonWorld peer;
    const std::size_t before = countEntities(peer);
    SceneSerializer ser;
    REQUIRE((ser.instantiatePrefab(peer, blob, entt::null, /*preserveIds=*/true) != entt::null));
    // Group + Label only.
    CHECK(countEntities(peer) == before + 2);
}

TEST_CASE("CollabController: a re-parent reaches the peer with the new local transform")
{
    HorizonWorld hostWorld;
    const Entity parent = hostWorld.createEntity("Parent");
    const Entity child  = hostWorld.createEntity("Child");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });
    std::uint32_t gotEntity = 0, gotParent = 0;
    bool gotTransform = false;
    float gotX = 0.0f;
    client.onRemoteReparent([&](std::uint32_t e, std::uint32_t p, const float* t) {
        gotEntity = e;
        gotParent = p;
        gotTransform = t != nullptr;
        if (t) gotX = t[0];
    });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    REQUIRE(hostWorld.reparentEntity(child, parent));
    const float t[9] = { 7.0f, 0, 0, 0, 0, 0, 1, 1, 1 };
    REQUIRE(host.publishReparent(static_cast<std::uint32_t>(entt::to_integral(child)),
                                 static_cast<std::uint32_t>(entt::to_integral(parent)), t));
    REQUIRE(pumpUntil(host, client, [&] { return gotEntity != 0; }));

    auto& creg = clientWorld.registry();
    const auto ce = static_cast<Entity>(static_cast<entt::id_type>(gotEntity));
    const auto cp = static_cast<Entity>(static_cast<entt::id_type>(gotParent));
    REQUIRE(creg.valid(ce));
    REQUIRE(creg.valid(cp));
    CHECK(creg.get<NameComponent>(ce).name == "Child");
    CHECK(creg.get<NameComponent>(cp).name == "Parent");
    CHECK(gotTransform);
    CHECK(gotX == doctest::Approx(7.0f));
}

TEST_CASE("SceneSerializer: a whole-state component write takes removed components away")
{
    HorizonWorld world;
    const Entity src = world.createEntity("Lamp");
    const Entity dst = world.createEntity("Lamp");
    auto& reg = world.registry();
    reg.emplace<TransformComponent>(src);
    reg.emplace<TransformComponent>(dst);
    reg.emplace<LightComponent>(dst);   // removed on the sender, still here

    SceneSerializer ser;
    const auto blob = ser.serializeEntityComponents(world, src);

    SUBCASE("update leaves what the blob lacks alone (multi-edit patches rely on it)")
    {
        REQUIRE(ser.applyEntityComponents(world, dst, blob));
        CHECK(reg.all_of<LightComponent>(dst));
    }
    SUBCASE("replace removes it")
    {
        REQUIRE(ser.replaceEntityComponents(world, dst, blob));
        CHECK_FALSE(reg.all_of<LightComponent>(dst));
        CHECK(reg.all_of<TransformComponent>(dst));
    }
    SUBCASE("a terrain keeps its generated mesh, which its state never lists")
    {
        reg.emplace<TerrainComponent>(dst);
        reg.emplace<MeshComponent>(dst);
        const auto own = ser.serializeEntityComponents(world, dst);
        REQUIRE(ser.replaceEntityComponents(world, dst, own));
        CHECK(reg.all_of<MeshComponent>(dst));
        CHECK(reg.all_of<TerrainComponent>(dst));
    }
}

TEST_CASE("CollabController: the end of a quick drag is not lost to the rate limit")
{
    HorizonWorld hostWorld;
    const Entity target = hostWorld.createEntity("Target");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });
    float lastX = -1.0f;
    int received = 0;
    client.onRemoteTransform([&](std::uint64_t, const float pos[3], const float[3], const float[3]) {
        lastX = pos[0];
        ++received;
    });

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    const std::uint64_t subject =
        host.subjectFor(static_cast<std::uint32_t>(entt::to_integral(target)));
    host.followSelection(subject);
    REQUIRE(pumpUntil(host, client, [&] { return host.ownsLock(subject); }));

    const float r[3] = { 0, 0, 0 }, s[3] = { 1, 1, 1 };
    const float p1[3] = { 1.0f, 0, 0 }, p2[3] = { 2.0f, 0, 0 };
    // On pumpUntil's clock, which starts at 0 again: the held-back value may
    // only leave once 33 ms of it have passed, not by accident of the numbers.
    host.publishTransform(subject, p1, r, s, 0);    // goes out
    host.publishTransform(subject, p2, r, s, 10);   // inside the 33 ms window

    SUBCASE("deselecting right away still sends it, before the lock goes")
    {
        host.followSelection(0);
    }
    SUBCASE("and so does simply letting time pass")
    {
    }
    REQUIRE(pumpUntil(host, client, [&] { return lastX == doctest::Approx(2.0f); },
                      std::chrono::seconds(5)));
    CHECK(received == 2);
}

// ── Entities somebody is editing: the host decides, as for assets ────────────
// (topic 198 step 6, CollabEntityOps.h)

TEST_CASE("Entity op keys: a subject round-trips, a file path is not one")
{
    using namespace HE::Ed::CollabEntityOps;
    const std::uint64_t subject = 0x1234abcd5678ef01ull & ~(1ull << 63);
    const std::string key = keyFor(subject);
    CHECK(isKey(key));
    CHECK(subjectOf(key) == subject);
    CHECK_FALSE(isKey("Content/Materials/Rock.hasset"));
    CHECK(subjectOf("Content/Materials/Rock.hasset") == 0);
    CHECK(subjectOf("entity:") == 0);
    CHECK(subjectOf("entity:12zz") == 0);
}

TEST_CASE("Collab: deleting or renaming an entity a peer holds goes to the host")
{
    using Op = HE::Net::CollabSession::AssetOp;
    HorizonWorld hostWorld;
    const Entity crate = hostWorld.createEntity("Crate");

    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });
    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Joined;
    }));

    // The wire id is uuid-derived, so both worlds name the crate by one subject.
    const std::uint64_t subject =
        host.subjectFor(static_cast<std::uint32_t>(entt::to_integral(crate)));
    REQUIRE(subject != 0);
    REQUIRE(pumpUntil(host, client, [&] { return client.entityForNetId(subject) != 0; }));

    // Every entity op is seen as one; NONE may reach the asset handler, which
    // reads its path as a file and would go looking for "entity:…" on disk.
    struct Applied { Op op; std::uint64_t subject; std::string newName; };
    std::vector<Applied> onHost, onClient;
    int assetOpsSeen = 0;
    host.onRemoteEntityOp([&](Op op, std::uint64_t s, const std::string& n) {
        onHost.push_back({ op, s, n });
    });
    client.onRemoteEntityOp([&](Op op, std::uint64_t s, const std::string& n) {
        onClient.push_back({ op, s, n });
    });
    host.onRemoteAssetOp([&](Op, const std::string&, const std::string&, bool) { ++assetOpsSeen; });
    client.onRemoteAssetOp([&](Op, const std::string&, const std::string&, bool) { ++assetOpsSeen; });
    // A resolver that knows no path at all: the occupied-name check in
    // approveOne used to read an empty answer as "refuse", which would turn
    // every entity rename into a silent no.
    host.setLocalPathResolver([](const std::string&) { return std::string(); });

    SUBCASE("a client asks, the row names the entity, approve applies everywhere")
    {
        host.followSelection(subject);   // Anna is editing the crate
        REQUIRE(pumpUntil(host, client, [&] {
            const HE::Net::LockInfo* l = client.lockFor(subject);
            return l && l->owner == host.localParticipant();
        }));

        CHECK(client.requestEntityDelete(subject, "Crate"));
        CHECK(client.pendingRequestsOfOurs() == 1);
        REQUIRE(pumpUntil(host, client, [&] { return host.pendingAssetOps().size() == 1; }));

        const auto& row = host.pendingAssetOps()[0];
        CHECK(row.isEntity());
        CHECK(row.op == Op::Delete);
        CHECK(host.opDisplayName(row) == "Crate");
        // The host holds it itself: that is no conflict to warn itself about.
        CHECK(host.opHeldBy(row).empty());

        host.approveAssetOp(0);
        REQUIRE(pumpUntil(host, client, [&] {
            return onHost.size() == 1 && onClient.size() == 1 &&
                   client.pendingRequestsOfOurs() == 0;
        }));
        CHECK(onHost[0].op == Op::Delete);
        CHECK(onHost[0].subject == subject);
        CHECK(onClient[0].subject == subject);
        CHECK(assetOpsSeen == 0);
        CHECK(host.pendingAssetOps().empty());
    }

    SUBCASE("the host's own ask lands in its own in-tray, naming the holder")
    {
        client.followSelection(subject);   // Bob is editing the crate
        REQUIRE(pumpUntil(host, client, [&] {
            const HE::Net::LockInfo* l = host.lockFor(subject);
            return l && l->owner == client.localParticipant();
        }));

        // Not applied on the spot, unlike the host's own asset delete: a single
        // keypress has no confirmation in front of it, and this row is it.
        CHECK(host.requestEntityRename(subject, "Crate", "Barrel"));
        REQUIRE(host.pendingAssetOps().size() == 1);
        CHECK(onHost.empty());

        const auto& row = host.pendingAssetOps()[0];
        CHECK(row.isEntity());
        CHECK(row.op == Op::Rename);
        CHECK(row.newPath == "Barrel");
        CHECK(host.opHeldBy(row) == "Bob");

        host.approveAssetOp(0);
        REQUIRE(pumpUntil(host, client, [&] {
            return onHost.size() == 1 && onClient.size() == 1;
        }));
        CHECK(onHost[0].op == Op::Rename);
        CHECK(onHost[0].newName == "Barrel");
        CHECK(onClient[0].newName == "Barrel");
        CHECK(assetOpsSeen == 0);
    }

    SUBCASE("a denial reaches the asker and changes nothing")
    {
        host.followSelection(subject);
        REQUIRE(pumpUntil(host, client, [&] {
            const HE::Net::LockInfo* l = client.lockFor(subject);
            return l && l->owner == host.localParticipant();
        }));
        CHECK(client.requestEntityRename(subject, "Crate", "Barrel"));
        REQUIRE(pumpUntil(host, client, [&] { return host.pendingAssetOps().size() == 1; }));
        host.denyAssetOp(0);
        REQUIRE(pumpUntil(host, client, [&] { return client.pendingRequestsOfOurs() == 0; }));
        CHECK(onHost.empty());
        CHECK(onClient.empty());
        // The footer line names the entity, not its key.
        CHECK(client.assetNotice().find("Crate") != std::string::npos);
    }
}

// ─── Every client gets every change (topic 198 step 7) ───────────────────────
// While two editors are connected the link is ordered and reliable, so nothing
// between them is lost. These cover the cases a live link cannot: somebody who
// was not connected when a change went out.

namespace {

std::vector<std::uint8_t> readAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
}

void writeAll(const fs::path& p, const std::vector<std::uint8_t>& bytes) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
}

bool contains(const std::vector<std::uint8_t>& bytes, const std::string& needle) {
    return std::string(bytes.begin(), bytes.end()).find(needle) != std::string::npos;
}

// The host's project on disk, the way the editor wires it: a resolver from
// session key to file, and remote saves and deletes landing in that tree. The
// catch-up reads what is there, so a test host needs a real one.
struct HostDisk {
    fs::path root;
    explicit HostDisk(const std::string& name)
        : root(fs::temp_directory_path() / name) {
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root);
    }
    ~HostDisk() { he_test::removeAllQuiet(root); }
    std::string path(const std::string& key) const {
        if (key == "::GameInstance::") return (root / "GameInstance.hcode").string();
        if (key == "::LevelScript::") return {};
        return (root / key).string();
    }
    void wire(CollabController& host) {
        host.setLocalPathResolver([this](const std::string& k) { return path(k); });
        host.onRemoteAsset([this](const std::string& k, const std::vector<std::uint8_t>& b) {
            writeAll(path(k), b);
        });
        host.onRemoteAssetOp([this](HE::Net::CollabSession::AssetOp op, const std::string& p,
                                    const std::string&, bool) {
            std::error_code ec;
            if (op == HE::Net::CollabSession::AssetOp::Delete) fs::remove(path(p), ec);
        });
    }
};

} // namespace

TEST_CASE("Revisions: somebody who joined late is not judged by numbers it never saw")
{
    // The lost update this step found. Anna edits Door to revision 3 while Bob
    // watches; Cara arrives later, takes Door and publishes her first edit as
    // revision 1. The receive filter used to be one counter per DOCUMENT, so
    // Anna and Bob, at 3, dropped Cara's 1 as stale — every edit she made to
    // Door, without a word, until her own counter climbed past theirs. A
    // restarted editor that rejoins is the same case.
    HorizonWorld annaWorld, bobWorld, caraWorld;
    annaWorld.createEntity("Cube");
    CollabController anna, bob, cara;
    anna.setWorld(&annaWorld);
    REQUIRE(anna.startHosting(0, "Anna"));
    bob.setWorld(&bobWorld);
    bob.onWorldReplaced([&bob] { bob.seedNetIds(); });
    REQUIRE(bob.joinSession("127.0.0.1", anna.port(), anna.joinCode(), "Bob"));
    REQUIRE(pumpUntil(anna, bob, [&] { return bob.status() == CollabController::Status::Joined; }));

    const std::string door = "Content/Graphs/Door.hasset";
    std::vector<std::int64_t> annaGot, bobGot;
    anna.onRemoteDocDeltas([&](const std::string&,
                               const std::vector<HE::Net::CollabSession::DocDelta>& b) {
        for (const auto& d : b) annaGot.push_back(d.itemId);
    });
    bob.onRemoteDocDeltas([&](const std::string&,
                              const std::vector<HE::Net::CollabSession::DocDelta>& b) {
        for (const auto& d : b) bobGot.push_back(d.itemId);
    });

    auto batchFor = [](std::int64_t id) {
        HE::Net::CollabSession::DocDelta d;
        d.kind = 0; d.op = 0; d.itemId = id;
        d.json = "{\"id\":" + std::to_string(id) + "}";
        return std::vector<HE::Net::CollabSession::DocDelta>{ d };
    };

    anna.requestAssetLock(door);
    REQUIRE(anna.ownsAssetLock(door));
    for (std::int64_t id = 1; id <= 3; ++id) REQUIRE(anna.publishDocDeltas(door, batchFor(id)));
    REQUIRE(pumpUntil(anna, bob, [&] { return bobGot.size() == 3; }));
    anna.releaseAssetLock(door);

    cara.setWorld(&caraWorld);
    cara.onWorldReplaced([&cara] { cara.seedNetIds(); });
    REQUIRE(cara.joinSession("127.0.0.1", anna.port(), anna.joinCode(), "Cara"));
    REQUIRE(pumpUntil3(anna, bob, cara, [&] {
        return cara.status() == CollabController::Status::Joined &&
               !cara.assetLockedByOther(door);
    }));

    cara.requestAssetLock(door);
    REQUIRE(pumpUntil3(anna, bob, cara, [&] { return cara.ownsAssetLock(door); }));
    REQUIRE(cara.publishDocDeltas(door, batchFor(42)));

    REQUIRE(pumpUntil3(anna, bob, cara, [&] {
        return std::count(annaGot.begin(), annaGot.end(), 42) == 1 &&
               std::count(bobGot.begin(), bobGot.end(), 42) == 1;
    }));

    cara.leave();
    bob.leave();
    anna.leave();
}

TEST_CASE("Catch-up: a late joiner gets the files and ops the session changed before it came")
{
    // The snapshot is the scene. A material Bob saved, an asset Anna deleted and
    // the GameInstance graph (deltas only while everyone is connected) all went
    // out before Cara was there to receive them, and nothing used to resend them.
    HostDisk disk("he_collab_catchup_late");
    HorizonWorld annaWorld, bobWorld, caraWorld;
    annaWorld.createEntity("Cube");
    CollabController anna, bob, cara;
    anna.setWorld(&annaWorld);
    disk.wire(anna);
    // The editor writes the GameInstance graph to its file whenever a peer's
    // deltas land (saveGameInstanceGraph); this stands in for it.
    anna.onRemoteDocDeltas([&](const std::string& k,
                               const std::vector<HE::Net::CollabSession::DocDelta>&) {
        if (k == "::GameInstance::") {
            const std::string gi = "{\"gi\":\"v2\"}";
            writeAll(disk.path(k), std::vector<std::uint8_t>(gi.begin(), gi.end()));
        }
    });
    REQUIRE(anna.startHosting(0, "Anna"));
    bob.setWorld(&bobWorld);
    bob.onWorldReplaced([&bob] { bob.seedNetIds(); });
    REQUIRE(bob.joinSession("127.0.0.1", anna.port(), anna.joinCode(), "Bob"));
    REQUIRE(pumpUntil(anna, bob, [&] { return bob.status() == CollabController::Status::Joined; }));

    // Bob saves a material.
    const std::string slate = "Content/Materials/Slate.hasset";
    const fs::path bobFile = writeHAsset("he_collab_catchup_slate.hasset",
                                         HE::AssetType::Material, "slate-v2");
    bob.requestAssetLock(slate);
    REQUIRE(pumpUntil(anna, bob, [&] { return bob.ownsAssetLock(slate); }));
    bob.publishAsset(slate, bobFile.string());
    REQUIRE(pumpUntil(anna, bob, [&] { return fs::exists(disk.path(slate)); }));

    // Bob edits the GameInstance graph.
    HE::Net::CollabSession::DocDelta d;
    d.kind = 0; d.op = 0; d.itemId = 7; d.json = "{\"id\":7}";
    bob.requestAssetLock("::GameInstance::");
    REQUIRE(pumpUntil(anna, bob, [&] { return bob.ownsAssetLock("::GameInstance::"); }));
    REQUIRE(bob.publishDocDeltas("::GameInstance::", { d }));
    REQUIRE(pumpUntil(anna, bob, [&] { return fs::exists(disk.path("::GameInstance::")); }));

    // Anna deletes an asset the project had before the session started.
    const std::string old = "Content/Materials/Old.hasset";
    writeAll(disk.path(old), { 1, 2, 3 });
    REQUIRE(anna.requestAssetDelete(old));
    REQUIRE_FALSE(fs::exists(disk.path(old)));

    // Cara arrives.
    std::map<std::string, std::vector<std::uint8_t>> caraFiles;
    std::vector<std::string> caraDeletes;
    cara.onRemoteAsset([&](const std::string& k, const std::vector<std::uint8_t>& b) {
        caraFiles[k] = b;
    });
    cara.onRemoteAssetOp([&](HE::Net::CollabSession::AssetOp op, const std::string& p,
                             const std::string&, bool) {
        if (op == HE::Net::CollabSession::AssetOp::Delete) caraDeletes.push_back(p);
    });
    cara.setWorld(&caraWorld);
    cara.onWorldReplaced([&cara] { cara.seedNetIds(); });
    REQUIRE(cara.joinSession("127.0.0.1", anna.port(), anna.joinCode(), "Cara"));
    REQUIRE(pumpUntil3(anna, bob, cara, [&] {
        return cara.status() == CollabController::Status::Joined &&
               caraFiles.size() == 2 && caraDeletes.size() == 1;
    }));
    CHECK(contains(caraFiles[slate], "slate-v2"));
    CHECK(contains(caraFiles["::GameInstance::"], "v2"));
    CHECK(caraDeletes[0] == old);
    // Bob had all of it already; the catch-up is for the joiner only.
    std::size_t bobExtra = 0;
    bob.onRemoteAsset([&](const std::string&, const std::vector<std::uint8_t>&) { ++bobExtra; });
    pumpUntil3(anna, bob, cara, [] { return false; }, std::chrono::milliseconds(200));
    CHECK(bobExtra == 0);

    cara.leave();
    bob.leave();
    anna.leave();
    he_test::removeQuiet(bobFile);
}

TEST_CASE("Catch-up: a client whose link dropped rejoins and gets what it missed")
{
    HostDisk disk("he_collab_catchup_rejoin");
    HorizonWorld annaWorld, bobWorld;
    annaWorld.createEntity("Cube");
    CollabController anna, bob;
    anna.setWorld(&annaWorld);
    disk.wire(anna);
    REQUIRE(anna.startHosting(0, "Anna"));
    bob.setWorld(&bobWorld);
    bob.onWorldReplaced([&bob] { bob.seedNetIds(); });
    REQUIRE(bob.joinSession("127.0.0.1", anna.port(), anna.joinCode(), "Bob"));
    REQUIRE(pumpUntil(anna, bob, [&] { return bob.status() == CollabController::Status::Joined; }));
    // Nothing to rejoin while the session is up.
    CHECK_FALSE(bob.canRejoin());

    // The link goes. A kick is the one disconnect the test can cause on cue; it
    // leaves Bob exactly where a dead network does: Failed, session gone.
    REQUIRE(anna.kickParticipant(bob.localParticipant()));
    REQUIRE(pumpUntil(anna, bob, [&] {
        return bob.status() == CollabController::Status::Failed && anna.participants().size() == 1;
    }));
    CHECK(bob.canRejoin());

    // Anna keeps working while Bob is gone.
    const std::string brick = "Content/Materials/Brick.hasset";
    fs::create_directories(fs::path(disk.path(brick)).parent_path());
    const fs::path annaFile = writeHAsset("he_collab_catchup_rejoin/Content/Materials/Brick.hasset",
                                          HE::AssetType::Material, "brick-while-away");
    // The same file, not the same string: on Windows one side carries '/'
    // from the relative name and the other '\'.
    REQUIRE(fs::equivalent(annaFile, fs::path(disk.path(brick))));
    anna.publishAsset(brick, annaFile.string());

    std::vector<std::uint8_t> got;
    bob.onRemoteAsset([&](const std::string& k, const std::vector<std::uint8_t>& b) {
        if (k == brick) got = b;
    });
    REQUIRE(bob.rejoinLastSession());
    REQUIRE(pumpUntil(anna, bob, [&] {
        return bob.status() == CollabController::Status::Joined && !got.empty();
    }));
    CHECK(contains(got, "brick-while-away"));
    CHECK_FALSE(bob.canRejoin());

    bob.leave();
    anna.leave();
}

TEST_CASE("Rejoin: not offered after a ban")
{
    Session s;
    REQUIRE(openSession(s));
    REQUIRE(s.host.banParticipant(s.client.localParticipant()));
    REQUIRE(pumpUntil(s.host, s.client, [&] {
        return s.client.status() == CollabController::Status::Failed &&
               s.host.participants().size() == 1;
    }));
    CHECK_FALSE(s.client.canRejoin());
    CHECK_FALSE(s.client.rejoinLastSession());
    s.client.leave();
    s.host.leave();
}

TEST_CASE("Lock grant: a client's save that had to wait for the lock goes out when it lands")
{
    // publishAsset on a client with no lock asks for one and returns. Nothing
    // used to send the save once the grant came, so a one-shot write (an MCP
    // save, a rename sweep) stayed on that machine until somebody saved again.
    Session s;
    REQUIRE(openSession(s));

    std::vector<std::uint8_t> got;
    s.host.onRemoteAsset([&](const std::string&, const std::vector<std::uint8_t>& b) { got = b; });

    const std::string key  = "Content/Materials/Moss.hasset";
    const fs::path    file = writeHAsset("he_collab_grant_moss.hasset",
                                         HE::AssetType::Material, "moss-v2");
    REQUIRE_FALSE(s.client.ownsAssetLock(key));
    s.client.publishAsset(key, file.string());
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !got.empty(); }));
    CHECK(contains(got, "moss-v2"));
    // And the claim that existed only to send it goes back: nobody here has
    // the asset open, so holding it would lock everyone else out of it.
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !s.host.assetLockedByOther(key); }));
    CHECK_FALSE(s.client.ownsAssetLock(key));

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(file);
}

TEST_CASE("Lock grant: the next save right after the claim went back still reaches the host")
{
    // Topic 198 step 11 (three-editor run): an MCP material_create then
    // material_set_param on a client. The grant sent the first file and handed
    // the lock straight back; the second save, milliseconds later, still saw the
    // lock as ours, went out, and the host refused it ("does not hold lock").
    // The client's edit was lost and the host's next save overwrote it.
    Session s;
    REQUIRE(openSession(s));

    std::vector<std::uint8_t> got;
    s.host.onRemoteAsset([&](const std::string&, const std::vector<std::uint8_t>& b) { got = b; });

    const std::string key  = "Content/Materials/Fern.hasset";
    const fs::path    file = writeHAsset("he_collab_grant_fern.hasset",
                                         HE::AssetType::Material, "fern-v1");
    s.client.publishAsset(key, file.string());
    REQUIRE(pumpUntil(s.host, s.client, [&] { return contains(got, "fern-v1"); }));

    writeHAsset("he_collab_grant_fern.hasset", HE::AssetType::Material, "fern-v2");
    s.client.publishAsset(key, file.string());
    CHECK(pumpUntil(s.host, s.client, [&] { return contains(got, "fern-v2"); }));
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !s.host.assetLockedByOther(key); }));

    s.client.leave();
    s.host.leave();
    he_test::removeQuiet(file);
}

TEST_CASE("Settle: a client's save and a quiet scene reach the host's keep step")
{
    // Topic 198 step 8. The host keeps the session's state for everyone; it is
    // told when anybody saves and notices on its own when nobody is working on
    // a document anymore. Before, a client's Ctrl+S on the scene wrote the
    // client's own disk and the host never heard of it. pumpUntil restarts its
    // clock at 0 each call, so this test keeps its own.
    using HE::Ed::CollabSettle;
    HorizonWorld annaWorld, bobWorld;
    const auto crate = annaWorld.createEntity("Crate");
    CollabController anna, bob;
    anna.setWorld(&annaWorld);
    REQUIRE(anna.startHosting(0, "Anna"));
    bob.setWorld(&bobWorld);
    bob.onWorldReplaced([&bob] { bob.seedNetIds(); });
    REQUIRE(bob.joinSession("127.0.0.1", anna.port(), anna.joinCode(), "Bob"));

    std::uint64_t clock = 0;
    const auto tickUntil = [&](auto done, std::uint64_t maxSimMs) {
        const std::uint64_t end = clock + maxSimMs;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (clock < end && std::chrono::steady_clock::now() < deadline) {
            anna.update(clock);
            bob.update(clock);
            if (done()) return true;
            clock += 50;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return static_cast<bool>(done());
    };
    REQUIRE(tickUntil([&] { return bob.status() == CollabController::Status::Joined; }, 600000));

    std::vector<CollabSettle::Settled> kept, keptOnBob;
    std::vector<std::string> persisted;
    bool sceneWritable = true;
    anna.setSettlePersist([&](const std::string& key, CollabSettle::Reason) {
        if (key == CollabSettle::kSceneKey && !sceneWritable) return false;
        persisted.push_back(key);
        return true;
    });
    anna.onSessionSettled([&](const std::vector<CollabSettle::Settled>& s) {
        kept.insert(kept.end(), s.begin(), s.end());
    });
    bob.setSettlePersist([&](const std::string&, CollabSettle::Reason) { return true; });
    bob.onSessionSettled([&](const std::vector<CollabSettle::Settled>& s) {
        keptOnBob.insert(keptOnBob.end(), s.begin(), s.end());
    });
    const auto keptAs = [&](const std::string& key, CollabSettle::Reason r) {
        return std::count_if(kept.begin(), kept.end(), [&](const CollabSettle::Settled& s) {
            return s.key == key && s.reason == r;
        });
    };

    SUBCASE("a client's save is the host's save")
    {
        bob.noteLocalSave(CollabSettle::kSceneKey);
        REQUIRE(tickUntil([&] { return anna.settlePending(CollabSettle::kSceneKey); }, 5000));
        REQUIRE(tickUntil([&] { return keptAs(CollabSettle::kSceneKey, CollabSettle::Reason::Saved) == 1; },
                          3 * CollabSettle::kSaveBatchMs));
        CHECK(std::count(persisted.begin(), persisted.end(), CollabSettle::kSceneKey) == 1);
    }

    SUBCASE("a scene nobody touches anymore is kept once, and not while it cannot be written")
    {
        const std::uint64_t subject =
            anna.subjectFor(static_cast<std::uint32_t>(entt::to_integral(crate)));
        REQUIRE(tickUntil([&] { return bob.entityForNetId(subject) != 0; }, 600000));
        bob.followSelection(subject);
        REQUIRE(tickUntil([&] {
            const HE::Net::LockInfo* l = anna.lockFor(subject);
            return l && l->owner == bob.localParticipant();
        }, 600000));
        // Anna seeing the lock is not Bob knowing he holds it: publishTransform
        // drops every send until his own table has the grant, and the five sends
        // below are not retried (red on macOS CI, where the grant arrived later).
        REQUIRE(tickUntil([&] { return bob.ownsLock(subject); }, 600000));

        // Bob drags the crate. Anna applies it, so the scene is the session's
        // change to keep. Bob keeps the crate selected (and locked) afterwards:
        // a held lock is not somebody working.
        sceneWritable = false;
        const float r[3] = { 0, 0, 0 }, sc[3] = { 1, 1, 1 };
        for (int i = 0; i < 5; ++i) {
            const float p[3] = { static_cast<float>(i), 0, 0 };
            bob.publishTransform(subject, p, r, sc, clock);
            anna.update(clock); bob.update(clock);
            clock += 50;
        }
        // Bounded by tickUntil's wall clock like the waits above, not by 100
        // ticks: a slow CI runner delivered the transforms later than that (red
        // on macOS CI). Safe to wait long: the scene cannot be written, so the
        // key stays pending however far the clock runs.
        REQUIRE(tickUntil([&] { return anna.settlePending(CollabSettle::kSceneKey); }, 600000));
        // Quiet long enough, but Anna is in Play: nothing is reported as kept.
        CHECK_FALSE(tickUntil([&] { return !kept.empty(); }, CollabSettle::kIdleMs + 1000));
        CHECK(anna.settlePending(CollabSettle::kSceneKey));

        sceneWritable = true;
        REQUIRE(tickUntil([&] { return keptAs(CollabSettle::kSceneKey, CollabSettle::Reason::Idle) == 1; }, 1000));
        // Once: nothing changed since.
        CHECK_FALSE(tickUntil([&] { return kept.size() > 1; }, 2 * CollabSettle::kIdleMs));
        CHECK(bob.lockFor(subject) != nullptr);
    }

    // The host keeps state for everyone; a client never does.
    CHECK(keptOnBob.empty());
    bob.leave();
    anna.leave();
}

// ─── A failed session is a dialog, not a line of red text ────────────────────
// The Collaboration window prints lastError() in small red text — in a window that
// is closed exactly when a dropped link matters. A failure now also arrives as a
// Critical notification (a modal), once, with the way forward on it, and is
// withdrawn when the failure is over.

TEST_CASE("Collab failure: a refused join is one Critical notification with Try again")
{
    CollabController host;   // deliberately no world set: it refuses every join
    REQUIRE(host.startHosting(0, "Anna"));

    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    HE::Ed::NotificationStore notes;
    client.setNotifications(&notes);

    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] {
        return client.status() == CollabController::Status::Failed;
    }));
    // The announcement is made by the next frame's update(), whichever code set
    // the failure.
    client.update(1'000'000);
    client.update(1'000'016);

    HE::Ed::Notification n;
    REQUIRE(notes.nextModal(n));
    CHECK(n.level == HE::Ed::NoteLevel::Critical);
    CHECK(n.title == "Could not join the session");
    CHECK(n.text == client.lastError());
    REQUIRE(n.actions.size() == 1);
    CHECK(n.actions[0].label == "Try again");
    CHECK(n.actions[0].primary);
    // Once per failure: more frames do not stack more dialogs.
    client.update(1'000'032);
    CHECK(notes.snapshot().size() == 1);

    // Dismissing it (Leave) ends the failure, and the buttons go with it.
    client.leave();
    client.update(1'000'048);
    CHECK_FALSE(notes.nextModal(n));
    const auto rows = notes.snapshot();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].handled);
    CHECK(rows[0].actions.empty());

    host.leave();
}

TEST_CASE("Collab failure: the large-assets question is announced without a retry button")
{
    Session s;
    REQUIRE(openHostOnly(s, /*hostSyncsLarge=*/true));
    HE::Ed::NotificationStore notes;
    s.client.setNotifications(&notes);

    REQUIRE(s.client.joinSession("127.0.0.1", s.host.port(), s.host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.client.largeAssetsPrompt(); }));
    s.client.update(2'000'000);

    HE::Ed::Notification n;
    REQUIRE(notes.nextModal(n));
    // Retrying with the same answer would be refused identically; the panel's own
    // dialog is the answer to this one.
    CHECK(n.actions.empty());
    CHECK(n.text.find("considerably more data") != std::string::npos);

    s.client.leave();
    s.host.leave();
}

// ─── Audit 220 step 4: the net-id table and the structure gate ───────────────
// EDT-202: m_netIds was a vector searched linearly, so seeding a world was
// quadratic and every per-frame lookup grew with the scene. Now two maps and a
// cache of misses keyed on the world's entityIdRevision. EDT-402/1601: the
// structure diff runs when the world's structure epoch moved, while something
// waits for a retry, or once a second.

TEST_CASE("Net ids: a seeded world resolves every entity both ways")
{
    HorizonWorld world;
    std::vector<Entity> made;
    made.reserve(20000);
    for (int i = 0; i < 20000; ++i) made.push_back(world.createEntity("E"));

    CollabController c;
    c.setWorld(&world);
    c.seedNetIds();

    std::size_t both = 0;
    for (const Entity e : made)
    {
        const auto handle = static_cast<std::uint32_t>(entt::to_integral(e));
        const std::uint64_t net = c.netIdFor(handle);
        REQUIRE(net != 0);
        // The wire id is the uuid's low half, top bit cleared — the same value
        // every peer derives from its own copy.
        CHECK(net == (world.entityId(e).lo & ~(1ull << 63)));
        if (c.entityForNetId(net) == handle) ++both;
    }
    CHECK(both == made.size());
}

TEST_CASE("Net ids: an id nobody has is not found until an entity takes it")
{
    HorizonWorld world;
    const Entity e = world.createEntity("Late");
    CollabController c;
    c.setWorld(&world);
    c.seedNetIds();

    // A peer's selection of something this machine does not have (yet).
    const HE::UUID theirs{ 0x1234, 0x0000'0000'00C0'FFEEull };
    const std::uint64_t net = theirs.lo & ~(1ull << 63);
    CHECK(c.entityForNetId(net) == 0);
    CHECK(c.entityForNetId(net) == 0);   // the cached miss answers the same

    // The entity arrives (a create from that peer, a load): setEntityId goes
    // through the registry's signals, the world's id revision moves, and the
    // cached miss must not outlive it.
    world.setEntityId(e, theirs);
    CHECK(c.entityForNetId(net) == static_cast<std::uint32_t>(entt::to_integral(e)));
}

TEST_CASE("Net ids: a cached miss also yields to a raw emplace of the id")
{
    HorizonWorld world;
    CollabController c;
    c.setWorld(&world);
    c.seedNetIds();

    const HE::UUID id{ 7, 0x0000'0000'0000'BEEFull };
    const std::uint64_t net = id.lo;
    CHECK(c.entityForNetId(net) == 0);
    // Not through createEntity/setEntityId: a raw create plus emplace, the way
    // a deserializer or a test might. The id signal still fires.
    auto& reg = world.registry();
    const Entity raw = reg.create();
    reg.emplace<EntityIdComponent>(raw, EntityIdComponent{ id });
    CHECK(c.entityForNetId(net) == static_cast<std::uint32_t>(entt::to_integral(raw)));
}

TEST_CASE("Net ids: forgetting an id drops it both ways, and a recycled handle gets its own")
{
    HorizonWorld world;
    const Entity a = world.createEntity("A");
    CollabController c;
    c.setWorld(&world);
    c.seedNetIds();

    const auto ha = static_cast<std::uint32_t>(entt::to_integral(a));
    const std::uint64_t na = c.netIdFor(ha);
    REQUIRE(c.entityForNetId(na) == ha);

    world.destroyEntity(a);
    c.forgetNetId(na);
    CHECK(c.entityForNetId(na) == 0);
    // The destroyed handle is not answered from the cache any more either.
    CHECK(c.netIdFor(ha) == 0);

    const Entity b = world.createEntity("B");   // reuses A's slot, new version
    const auto hb = static_cast<std::uint32_t>(entt::to_integral(b));
    const std::uint64_t nb = c.netIdFor(hb);
    CHECK(nb != 0);
    CHECK(nb != na);
    CHECK(c.entityForNetId(nb) == hb);
    CHECK(c.entityForNetId(na) == 0);
}

TEST_CASE("Structure gate: a fresh gate runs, an unchanged world does not")
{
    HorizonWorld world;
    HE::Ed::StructPassGate gate;
    std::uint64_t now = 5000;
    REQUIRE(gate.due(world.structureEpoch(), false, now));
    gate.ran(world.structureEpoch(), now);

    // Sixty quiet frames: not one pass.
    int passes = 0;
    for (int f = 0; f < 60; ++f)
    {
        now += 16;
        if (gate.due(world.structureEpoch(), false, now)) { ++passes; gate.ran(world.structureEpoch(), now); }
    }
    CHECK(passes == 0);
}

TEST_CASE("Structure gate: create, destroy, re-parent and sibling order each wake it")
{
    HorizonWorld world;
    const Entity a = world.createEntity("A");
    const Entity b = world.createEntity("B");
    world.createEntity("S1");
    const Entity s2 = world.createEntity("S2");
    HE::Ed::StructPassGate gate;
    const std::uint64_t now = 1000;
    gate.ran(world.structureEpoch(), now);

    const auto wakes = [&](auto&& change) {
        change();
        const bool due = gate.due(world.structureEpoch(), false, now + 16);
        gate.ran(world.structureEpoch(), now + 16);
        return due;
    };
    CHECK(wakes([&] { world.createEntity("C"); }));
    CHECK(wakes([&] { REQUIRE(world.reparentEntity(b, a)); }));
    CHECK(wakes([&] { REQUIRE(world.moveChild(s2, -1)); }));
    CHECK(wakes([&] { world.destroyEntity(b); }));
    CHECK(wakes([&] { world.clear(); }));
    // And nothing more after the last one was seen.
    CHECK_FALSE(gate.due(world.structureEpoch(), false, now + 32));
}

TEST_CASE("Structure gate: pending retries run every frame, the fallback once a second")
{
    HorizonWorld world;
    HE::Ed::StructPassGate gate;
    gate.ran(world.structureEpoch(), 1000);

    // A create, re-parent or destroy waiting for a retry: kSendRetryFrames
    // counts passes, so the pass has to keep running per frame.
    CHECK(gate.due(world.structureEpoch(), /*pendingWork=*/true, 1016));

    // What the epoch cannot see — a raw registry().create() — is the
    // fallback's: not before the interval, and surely after it.
    world.registry().create();
    CHECK_FALSE(gate.due(world.structureEpoch(), false, 1000 + HE::Ed::StructPassGate::kFallbackMs - 1));
    CHECK(gate.due(world.structureEpoch(), false, 1000 + HE::Ed::StructPassGate::kFallbackMs));

    // A reset (session ended, world replaced) runs at once.
    gate.reset();
    CHECK(gate.due(world.structureEpoch(), false, 1001));
}

// ─── Assets are addressed by UUID ────────────────────────────────────────────
// A key names an asset by its path, and a path is not the asset. With the identity
// resolvers set — the editor wires them to the file's own header — the lock subject
// is derived from the UUID, so a rename moves nothing a lock or a frame is filed
// under, and a peer's frame is resolved to the asset's CURRENT key before its own
// path is looked at.

namespace {
// What one machine's ContentManager knows: which key an asset has right now. Two
// machines have one each, and a rename happens on each at its own time.
struct FakeRegistry
{
    std::map<std::string, HE::UUID> uuidOf;

    void rename(const std::string& from, const std::string& to)
    {
        const auto it = uuidOf.find(from);
        REQUIRE(it != uuidOf.end());
        const HE::UUID id = it->second;
        uuidOf.erase(it);
        uuidOf[to] = id;
    }
    void installOn(CollabController& c)
    {
        c.setAssetIdentityResolvers(
            [this](const std::string& key) {
                const auto it = uuidOf.find(key);
                return it == uuidOf.end() ? HE::UUID{} : it->second;
            },
            [this](std::uint64_t subject) {
                for (const auto& [key, id] : uuidOf)
                    if (HE::Net::assetUuidSubject(id.hi, id.lo) == subject) return key;
                return std::string();
            });
    }
};

struct UuidSession
{
    HorizonWorld    hostWorld, clientWorld;
    CollabController host, client;
    FakeRegistry    hostReg, clientReg;
    HE::UUID        id = HE::UUID::generate();
    std::string     a = "Content/Door.hasset";
    std::string     b = "Content/Doors/Door.hasset";

    UuidSession()
    {
        hostWorld.createEntity("Cube");
        host.setWorld(&hostWorld);
        client.setWorld(&clientWorld);
        client.onWorldReplaced([this] { client.seedNetIds(); });
        hostReg.uuidOf[a]   = id;
        clientReg.uuidOf[a] = id;
        hostReg.installOn(host);
        clientReg.installOn(client);
        REQUIRE(host.startHosting(0, "Anna"));
        REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
        REQUIRE(pumpUntil(host, client, [&] {
            return client.status() == CollabController::Status::Joined;
        }));
    }
    ~UuidSession() { client.leave(); host.leave(); }

    // The host claims `key`, after the host has said it is free.
    void hostClaims(const std::string& key)
    {
        using EditState = CollabController::AssetEditState;
        host.beginAssetEditSession(key);
        client.beginAssetEditSession(key);
        REQUIRE(pumpUntil(host, client, [&] {
            return host.assetEditState(key) == EditState::Editable &&
                   client.assetEditState(key) == EditState::Editable;
        }));
        CHECK(host.beginAssetEdit(key));
        REQUIRE(pumpUntil(host, client, [&] {
            return host.ownsAssetLock(key) && client.assetEditState(key) == EditState::HeldByOther;
        }));
    }
};
} // namespace

TEST_CASE("Asset identity: the lock subject comes from the UUID, so two keys for one asset are one lock")
{
    UuidSession s;
    CHECK(s.host.subjectFor(s.a) == HE::Net::assetUuidSubject(s.id.hi, s.id.lo));
    // Without an identity the old, path-derived subject stands.
    CHECK(s.host.subjectFor("Content/Unknown.hasset") ==
          CollabController::assetSubject("Content/Unknown.hasset"));

    s.hostReg.rename(s.a, s.b);
    CHECK(s.host.subjectFor(s.b) == HE::Net::assetUuidSubject(s.id.hi, s.id.lo));
}

TEST_CASE("Asset identity: a lock survives a rename without anything being re-claimed")
{
    UuidSession s;
    s.hostClaims(s.a);

    // The file is renamed on both machines. Nobody released or re-requested anything.
    s.hostReg.rename(s.a, s.b);
    s.clientReg.rename(s.a, s.b);

    using EditState = CollabController::AssetEditState;
    CHECK(s.host.ownsAssetLock(s.b));                              // still the holder's
    CHECK(s.client.assetEditState(s.b) == EditState::HeldByOther); // still the others' wall
    CHECK_FALSE(s.client.beginAssetEdit(s.b));                     // and the second claim is still refused
}

TEST_CASE("Asset identity: a path-addressed asset keeps the old behaviour when it is renamed")
{
    // An asset with no UUID (a C++ source, a legacy file): its subject IS its path, so a
    // rename is a different subject. Nothing regresses, nothing is promised.
    HorizonWorld hostWorld;
    CollabController host;
    host.setWorld(&hostWorld);
    FakeRegistry empty;
    empty.installOn(host);
    CHECK(host.subjectFor("Source/Player.cpp") != host.subjectFor("Source/Hero.cpp"));
}

TEST_CASE("Asset identity: a peer's delta lands on the asset's current key here, not the sender's")
{
    UuidSession s;
    using EditState = CollabController::AssetEditState;

    // The client edits Door.hasset under the key it knows…
    s.client.beginAssetEditSession(s.a);
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.client.assetEditState(s.a) == EditState::Editable; }));
    CHECK(s.client.beginAssetEdit(s.a));
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.client.ownsAssetLock(s.a); }));

    // …while the host already moved the file (its rename arrived first).
    s.hostReg.rename(s.a, s.b);

    std::vector<std::string> arrivedAt;
    s.host.onRemoteDocDeltas([&](const std::string& path,
                                 const std::vector<HE::Net::CollabSession::DocDelta>&) {
        arrivedAt.push_back(path);
    });
    HE::Net::CollabSession::DocDelta d;
    d.json = "{}";
    REQUIRE(s.client.publishDocDeltas(s.a, { d }));
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !arrivedAt.empty(); }));

    CHECK(arrivedAt[0] == s.b);   // the host's own key for it, not the sender's stale path
}

TEST_CASE("Asset identity: a frame about an asset this machine does not have keeps its own path")
{
    UuidSession s;
    s.hostReg.uuidOf.clear();   // the host has never heard of this asset

    std::vector<std::string> arrivedAt;
    s.host.onRemoteDocDeltas([&](const std::string& path,
                                 const std::vector<HE::Net::CollabSession::DocDelta>&) {
        arrivedAt.push_back(path);
    });

    using EditState = CollabController::AssetEditState;
    s.client.beginAssetEditSession(s.a);
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.client.assetEditState(s.a) == EditState::Editable; }));
    CHECK(s.client.beginAssetEdit(s.a));
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.client.ownsAssetLock(s.a); }));

    HE::Net::CollabSession::DocDelta d;
    d.json = "{}";
    REQUIRE(s.client.publishDocDeltas(s.a, { d }));
    REQUIRE(pumpUntil(s.host, s.client, [&] { return !arrivedAt.empty(); }));
    CHECK(arrivedAt[0] == s.a);
}

TEST_CASE("Asset identity: an approved rename moves the bookkeeping that holds the asset by key")
{
    UuidSession s;
    s.hostClaims(s.a);
    REQUIRE(s.host.heldAssetLocks().size() == 1);
    CHECK(s.host.heldAssetLocks()[0] == s.a);

    // What the editor's handler does to the registry when the file moves.
    s.host.onRemoteAssetOp([&](HE::Net::CollabSession::AssetOp op, const std::string& from,
                               const std::string& to, bool) {
        if (op == HE::Net::CollabSession::AssetOp::Rename) s.hostReg.rename(from, to);
    });
    s.client.onRemoteAssetOp([&](HE::Net::CollabSession::AssetOp op, const std::string& from,
                                 const std::string& to, bool) {
        if (op == HE::Net::CollabSession::AssetOp::Rename) s.clientReg.rename(from, to);
    });

    CHECK(s.host.requestAssetRename(s.a, s.b));
    REQUIRE(pumpUntil(s.host, s.client, [&] { return s.hostReg.uuidOf.count(s.b) == 1 &&
                                                     s.clientReg.uuidOf.count(s.b) == 1; }));

    // The sweeper in the editor releases whatever is held under a key that has no tab
    // any more. If this still said the old key, the lock would be dropped under the
    // tab that is open at the new one.
    REQUIRE(s.host.heldAssetLocks().size() == 1);
    CHECK(s.host.heldAssetLocks()[0] == s.b);
    CHECK(s.host.ownsAssetLock(s.b));
}

TEST_CASE("Live sync: a planner page travels both ways under the Config key, and no lock is left behind")
{
    // Planner files have no tab that would hold a lock: every save goes out and
    // gives the lock back, so the other side's next save of the same page goes
    // out too instead of being turned away.
    CHECK(CollabController::isConfigSyncKey("::Config::Planner/Pages/0123456789abcdef.json"));
    CHECK(CollabController::isConfigSyncKey("::Config::TaskBoard.json"));
    CHECK_FALSE(CollabController::isConfigSyncKey("::Config::ProjectSettings.json"));   // not the project's settings
    CHECK_FALSE(CollabController::isConfigSyncKey("::Config::Planner/../ProjectSettings.json"));
    CHECK_FALSE(CollabController::isConfigSyncKey("::Config::Planner/Pages/x.txt"));
    CHECK(CollabController::isSyncableAsset("::Config::Planner/Boards/0123456789abcdef.json"));

    HorizonWorld hostWorld;
    hostWorld.createEntity("Cube");
    CollabController host;
    host.setWorld(&hostWorld);
    REQUIRE(host.startHosting(0, "Anna"));
    HorizonWorld clientWorld;
    CollabController client;
    client.setWorld(&clientWorld);
    client.onWorldReplaced([&] { client.seedNetIds(); });
    REQUIRE(client.joinSession("127.0.0.1", host.port(), host.joinCode(), "Bob"));
    REQUIRE(pumpUntil(host, client, [&] { return client.status() == CollabController::Status::Joined; }));

    const std::string key = "::Config::Planner/Pages/0123456789abcdef0123456789abcdef.json";
    std::string hostGot, clientGot;
    host.onRemoteAsset([&](const std::string& p, const std::vector<std::uint8_t>& b) {
        if (p == key) hostGot.assign(b.begin(), b.end());
    });
    client.onRemoteAsset([&](const std::string& p, const std::vector<std::uint8_t>& b) {
        if (p == key) clientGot.assign(b.begin(), b.end());
    });
    const fs::path file = fs::temp_directory_path() / "he_collab_planner_page.json";
    auto write = [&](const std::string& text) { std::ofstream f(file, std::ios::binary | std::ios::trunc); f << text; };

    // The host saves: Bob gets it, and the host holds no lock afterwards.
    write(R"({"title":"Design","v":1})");
    host.publishAsset(key, file.string());
    REQUIRE(pumpUntil(host, client, [&] { return !clientGot.empty(); }));
    CHECK(clientGot == R"({"title":"Design","v":1})");
    CHECK_FALSE(host.ownsAssetLock(key));
    // The release is a message of its own behind the file: until it is in, Bob still sees
    // Anna's lock and his save is refused, not queued.
    REQUIRE(pumpUntil(host, client, [&] { return !client.assetLockInfo(key); }));

    // Bob saves the same page right after: a client waits for the grant, sends, gives it back.
    write(R"({"title":"Design","v":2})");
    client.publishAsset(key, file.string());
    REQUIRE(pumpUntil(host, client, [&] { return !hostGot.empty(); }));
    CHECK(hostGot == R"({"title":"Design","v":2})");
    // Free at the host too: the client forgets its lock as it sends the release.
    REQUIRE(pumpUntil(host, client, [&] { return !client.assetLockInfo(key) && !host.assetLockInfo(key); }));

    // And Anna again: nothing is held against her.
    clientGot.clear();
    write(R"({"title":"Design","v":3})");
    host.publishAsset(key, file.string());
    REQUIRE(pumpUntil(host, client, [&] { return !clientGot.empty(); }));
    CHECK(clientGot == R"({"title":"Design","v":3})");

    he_test::removeQuiet(file);
}
