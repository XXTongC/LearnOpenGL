// Multithreaded render phase 1 - M3 RenderScene regression test.
// Covers engine/frame/FramePacket.h SceneDelta -> renderer/scene/RenderScene.cpp:
// epoch/sequence gate, full and incremental apply, key/mask/value/handle/version
// validation, parent/dependency and cycle checks, traversal order, capacity,
// atomic rejection + fault/recovery, generation history and contentDigest.
// Run through tools/test_render_scene.ps1 (MSVC, output under audit\run\render-scene-unit).
// Exit code: 0 all checks passed, 1 at least one check failed.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include "renderer/scene/RenderScene.h"

using namespace GL_FRAME;
using GL_RUNTIME::RenderScene;

static int g_checks = 0;
static int g_fails = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_fails; std::printf("FAIL %d: %s\n", __LINE__, #cond); } } while (0)

static constexpr std::uint32_t FTransform = 1u << 0;
static constexpr std::uint32_t FBounds = 1u << 1;
static constexpr std::uint32_t FMesh = 1u << 2;
static constexpr std::uint32_t FMaterial = 1u << 3;
static constexpr std::uint32_t FDrawLayer = 1u << 4;
static constexpr std::uint32_t FBlend = 1u << 5;
static constexpr std::uint32_t FCastShadow = 1u << 6;
static constexpr std::uint32_t FProjection = 1u << 7;
static constexpr std::uint32_t FInstanceBatch = 1u << 8;
static constexpr std::uint32_t FOrder = 1u << 9;
static constexpr std::uint32_t FHierarchy = 1u << 10;

static ProxyHandle meshHandle(std::uint32_t slot, std::uint32_t gen = 1) { return ProxyHandle{ kProxyHandleMesh, slot, gen }; }
static ProxyHandle matHandle(std::uint32_t slot, std::uint32_t gen = 1) { return ProxyHandle{ kProxyHandleMaterial, slot, gen }; }

static RenderProxy makeProxy(Id epoch, Id stableId, Id gen, std::uint32_t order, Id parent = 0, Id parentGen = 0)
{
    RenderProxy p;
    p.key = ProxyKey{ epoch, stableId, gen };
    p.parentStableId = parent;
    p.parentGeneration = parentGen;
    p.world = glm::mat4(1.0f);
    p.world[3][0] = static_cast<float>(stableId);
    p.world[3][1] = 0.5f;
    p.world[3][2] = -1.0f;
    p.normal = glm::mat3(1.0f);
    p.transformValid = true;
    p.boundsMin = glm::vec3(-1.0f);
    p.boundsMax = glm::vec3(1.0f);
    p.boundsValid = true;
    p.mesh = meshHandle(static_cast<std::uint32_t>(stableId));
    p.meshVersion = 1;
    p.material = matHandle(1);
    p.materialVersion = 1;
    p.materialFlags = 0;
    p.drawLayer = 0;
    p.blend = false;
    p.castShadow = true;
    p.projection = true;
    p.instancingBatchKey = 0;
    p.traversalOrder = order;
    return p;
}

static ProxyChange createChange(const RenderProxy& p)
{
    ProxyChange c;
    c.kind = ProxyChangeKind::Create;
    c.key = p.key;
    c.mask = kAllRenderProxyFields;
    c.value = p;
    return c;
}

static ProxyChange updateChange(const ProxyKey& key, std::uint32_t mask, RenderProxy partial)
{
    ProxyChange c;
    c.kind = ProxyChangeKind::Update;
    c.key = key;
    c.mask = mask;
    partial.key = key;
    c.value = partial;
    return c;
}

static ProxyChange removeChange(const ProxyKey& key)
{
    ProxyChange c;
    c.kind = ProxyChangeKind::Remove;
    c.key = key;
    c.mask = 0;
    return c;
}

static SceneDelta fullDelta(Id epoch, Id frameId, std::vector<ProxyChange> changes)
{
    SceneDelta d;
    d.sceneEpoch = epoch;
    d.frameId = frameId;
    d.publicationSeq = 1;
    d.baseSeq = 0;
    d.nextSeq = 1;
    d.full = true;
    d.changes = std::move(changes);
    return d;
}

static SceneDelta incDelta(Id epoch, Id frameId, Id baseSeq, std::vector<ProxyChange> changes)
{
    SceneDelta d;
    d.sceneEpoch = epoch;
    d.frameId = frameId;
    d.publicationSeq = baseSeq + 1;
    d.baseSeq = baseSeq;
    d.nextSeq = baseSeq + 1;
    d.full = false;
    d.changes = std::move(changes);
    return d;
}

// Full packet with three chained nodes: 1 (root, order 0), 2 (parent 1, order 1),
// 3 (parent 2, order 2).
static SceneDelta makeChainFull(Id epoch, Id frameId)
{
    return fullDelta(epoch, frameId, {
        createChange(makeProxy(epoch, 1, 1, 0)),
        createChange(makeProxy(epoch, 2, 1, 1, 1, 1)),
        createChange(makeProxy(epoch, 3, 1, 2, 2, 1)),
    });
}

static RenderScene freshChain()
{
    RenderScene s;
    RenderScene::ApplyStatus st = s.apply(makeChainFull(1, 1));
    CHECK(st.ok);
    return s;
}

static void testHappyPath()
{
    RenderScene s;
    CHECK(s.summary().sceneEpoch == 0);
    CHECK(s.summary().proxyCount == 0);
    CHECK(s.capacity() == RenderScene::kDefaultCapacity);

    SceneDelta full = makeChainFull(1, 1);
    RenderScene::ApplyStatus st = s.apply(full);
    CHECK(st.ok);
    CHECK(st.reason.empty());
    const RenderScene::Summary& sm = s.summary();
    CHECK(sm.sceneEpoch == 1);
    CHECK(sm.appliedSeq == 1);
    CHECK(sm.lastFrameId == 1);
    CHECK(sm.proxyCount == 3);
    CHECK(sm.fullApplies == 1);
    CHECK(sm.deltaApplies == 0);
    CHECK(sm.appliedCreates == 3);
    CHECK(sm.faulted == false);
    CHECK(sm.contentDigest == s.computeContentDigest());
    CHECK(s.list().size() == 3);
    CHECK(s.list()[0].key.stableId == 1 && s.list()[1].key.stableId == 2 && s.list()[2].key.stableId == 3);
    CHECK(s.list()[1].parentStableId == 1 && s.list()[1].parentGeneration == 1);
    CHECK(s.list()[2].parentStableId == 2 && s.list()[2].parentGeneration == 1);
    CHECK(s.list()[0].parentStableId == 0);
    CHECK(s.list()[1].world[3][0] == 2.0f);
    CHECK(s.list()[1].mesh.kind == kProxyHandleMesh && s.list()[1].meshVersion == 1);
    CHECK(s.find(full.changes[1].key) != nullptr && s.find(full.changes[1].key)->key.stableId == 2);
    CHECK(s.find(ProxyKey{ 1, 2, 9 }) == nullptr);
    CHECK(s.findByIdentity(2) != nullptr && s.findByIdentity(2)->key.generation == 1);
    CHECK(s.findByIdentity(99) == nullptr);

    // Empty incremental delta still advances the sequence.
    const std::uint64_t digestBefore = sm.contentDigest;
    const RenderScene listBefore = s;
    st = s.apply(incDelta(1, 2, 1, {}));
    CHECK(st.ok);
    CHECK(s.summary().appliedSeq == 2);
    CHECK(s.summary().deltaApplies == 1);
    CHECK(s.summary().emptyDeltas == 1);
    CHECK(s.summary().lastFrameId == 2);
    CHECK(s.summary().contentDigest == digestBefore);
    CHECK(s.summary().proxyCount == 3);
    CHECK(s.list().size() == 3);
    (void)listBefore;

    // Incremental create + update + remove in one batch. Remove old node 3,
    // create node 4 at order 2 under 1, update node 2 (transform + mesh version).
    RenderProxy p4 = makeProxy(1, 4, 1, 2, 1, 1);
    p4.world[3][0] = 40.0f;
    RenderProxy partial2;
    partial2.key = ProxyKey{ 1, 2, 1 };
    partial2.world = glm::mat4(1.0f);
    partial2.world[3][0] = 22.0f;
    partial2.world[3][1] = 2.5f;
    partial2.world[3][2] = 3.5f;
    partial2.normal = glm::mat3(1.0f) * 2.0f;
    partial2.mesh = meshHandle(2);
    partial2.meshVersion = 3;
    partial2.material = matHandle(2);
    partial2.materialVersion = 2;
    partial2.materialFlags = 0x3u;
    const std::uint32_t updMask = FTransform | FMesh | FMaterial;

    st = s.apply(incDelta(1, 3, 2, {
        removeChange(ProxyKey{ 1, 3, 1 }),
        createChange(p4),
        updateChange(ProxyKey{ 1, 2, 1 }, updMask, partial2),
    }));
    CHECK(st.ok);
    CHECK(s.summary().appliedSeq == 3);
    CHECK(s.summary().appliedCreates == 4);
    CHECK(s.summary().appliedUpdates == 1);
    CHECK(s.summary().appliedRemoves == 1);
    CHECK(s.summary().proxyCount == 3);
    CHECK(s.findByIdentity(3) == nullptr);
    CHECK(s.find(ProxyKey{ 1, 3, 1 }) == nullptr);
    const RenderProxy* n2 = s.findByIdentity(2);
    CHECK(n2 != nullptr);
    if (n2 != nullptr)
    {
        CHECK(n2->world[3][0] == 22.0f && n2->world[3][1] == 2.5f && n2->world[3][2] == 3.5f);
        CHECK(n2->normal[0][0] == 2.0f);
        CHECK(n2->meshVersion == 3);
        CHECK(n2->mesh.slot == 2 && n2->mesh.kind == kProxyHandleMesh);
        CHECK(n2->material.slot == 2 && n2->material.kind == kProxyHandleMaterial);
        CHECK(n2->materialVersion == 2);
        CHECK(n2->materialFlags == 0x3u);
        CHECK(n2->castShadow == true); // unmasked fields untouched
    }
    CHECK(s.list().size() == 3);
    CHECK(s.list()[0].key.stableId == 1 && s.list()[1].key.stableId == 2 && s.list()[2].key.stableId == 4);
    const RenderProxy* n4 = s.findByIdentity(4);
    CHECK(n4 != nullptr && n4->parentStableId == 1 && n4->world[3][0] == 40.0f);
    CHECK(s.summary().contentDigest == s.computeContentDigest());

    // Projection-only mask update (no Mesh/Material bits) is legal.
    RenderProxy projOnly;
    projOnly.projection = false;
    st = s.apply(incDelta(1, 4, 3, { updateChange(ProxyKey{ 1, 1, 1 }, FProjection, projOnly) }));
    CHECK(st.ok);
    CHECK(s.findByIdentity(1) != nullptr && s.findByIdentity(1)->projection == false);
    CHECK(s.findByIdentity(1)->meshVersion == 1);

    // Order-only mask update: move node 4 before node 2? order must stay a
    // permutation; swap orders of 2 and 4 with two updates in one batch.
    RenderProxy o2, o4;
    o2.traversalOrder = 2;
    o4.traversalOrder = 1;
    st = s.apply(incDelta(1, 5, 4, {
        updateChange(ProxyKey{ 1, 2, 1 }, FOrder, o2),
        updateChange(ProxyKey{ 1, 4, 1 }, FOrder, o4),
    }));
    CHECK(st.ok);
    CHECK(s.list()[1].key.stableId == 4 && s.list()[2].key.stableId == 2);

    // Clear resets everything.
    s.clear();
    CHECK(s.summary().sceneEpoch == 0);
    CHECK(s.summary().appliedSeq == 0);
    CHECK(s.summary().proxyCount == 0);
    CHECK(s.summary().faulted == false);
    CHECK(s.list().empty());
    CHECK(s.findByIdentity(2) == nullptr);
}

static void testEpochAndSequence()
{
    // invalid-sequence
    {
        RenderScene s;
        SceneDelta d = makeChainFull(1, 1);
        d.sceneEpoch = 0;
        CHECK(!s.apply(d).ok);
        CHECK(s.summary().lastRejectReason == "invalid-sequence");
        CHECK(s.summary().faulted);
        CHECK(s.summary().rejectedApplies == 1);
        CHECK(s.summary().proxyCount == 0);
        // Recovery with a valid epoch-1 full clears the fault.
        CHECK(s.apply(makeChainFull(1, 1)).ok);
        CHECK(!s.summary().faulted);
        CHECK(s.summary().proxyCount == 3);
    }
    {
        RenderScene s;
        SceneDelta d = makeChainFull(1, 1);
        d.nextSeq = 0;
        RenderScene::ApplyStatus st = s.apply(d);
        CHECK(!st.ok && st.reason == "invalid-sequence" && st.phase == "sequence");
        CHECK(s.summary().faulted);
    }

    // A malformed first packet on an empty target does not fault a non-existent
    // epoch: a valid epoch-1 full can still start the target.
    {
        RenderScene s;
        RenderScene::ApplyStatus bad = s.apply(incDelta(1, 1, 0, {}));
        CHECK(!bad.ok && bad.reason == "new-epoch-not-full");
        CHECK(s.summary().faulted == false);
        CHECK(s.summary().rejectedApplies == 1);
        CHECK(s.apply(makeChainFull(1, 1)).ok);
        CHECK(s.summary().proxyCount == 3);
        CHECK(s.summary().faulted == false);
    }
    {
        RenderScene s;
        SceneDelta bad = makeChainFull(1, 1);
        bad.nextSeq = 2;
        CHECK(!s.apply(bad).ok);
        CHECK(s.summary().faulted == false);
        CHECK(s.summary().lastRejectReason == "new-epoch-not-full");
        CHECK(s.apply(makeChainFull(1, 1)).ok);
    }

    // stale-epoch: no state change (not even faulted), but counts as rejected.
    {
        RenderScene s;
        CHECK(s.apply(makeChainFull(2, 1)).ok);
        const std::uint64_t digest = s.summary().contentDigest;
        SceneDelta stale = incDelta(1, 2, 1, { updateChange(ProxyKey{ 2, 1, 1 }, FProjection, RenderProxy{}) });
        RenderScene::ApplyStatus st = s.apply(stale);
        CHECK(!st.ok && st.reason == "stale-epoch" && st.phase == "epoch");
        CHECK(s.summary().faulted == false);
        CHECK(s.summary().appliedSeq == 1);
        CHECK(s.summary().sceneEpoch == 2);
        CHECK(s.summary().contentDigest == digest);
        CHECK(s.summary().proxyCount == 3);
        CHECK(s.summary().rejectedApplies == 1);
        CHECK(s.summary().lastRejectReason == "stale-epoch");
        // Still accepts the next same-epoch delta (not faulted).
        CHECK(s.apply(incDelta(2, 2, 1, {})).ok);
    }

    // full-in-existing-epoch faults.
    {
        RenderScene s = freshChain();
        RenderScene::ApplyStatus st = s.apply(makeChainFull(1, 2));
        CHECK(!st.ok && st.reason == "full-in-existing-epoch" && st.phase == "epoch");
        CHECK(s.summary().faulted);
        CHECK(s.summary().faultReason == "full-in-existing-epoch");
        CHECK(s.summary().appliedSeq == 1);
        CHECK(s.summary().proxyCount == 3);
        // Faulted: even a valid delta is rejected.
        RenderScene::ApplyStatus st2 = s.apply(incDelta(1, 2, 1, {}));
        CHECK(!st2.ok && st2.reason == "epoch-faulted");
        CHECK(s.summary().rejectedApplies == 2);
    }

    // base-seq-gap
    {
        RenderScene s = freshChain();
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 0, {}));
        CHECK(!st.ok && st.reason == "base-seq-gap");
        CHECK(s.summary().faulted);
        CHECK(s.summary().appliedSeq == 1);
    }

    // sequence-ticket: nextSeq wrong, publicationSeq wrong.
    {
        RenderScene s = freshChain();
        SceneDelta d = incDelta(1, 2, 1, {});
        d.nextSeq = 3;
        RenderScene::ApplyStatus st = s.apply(d);
        CHECK(!st.ok && st.reason == "sequence-ticket");
        CHECK(s.summary().faulted);

        RenderScene s2 = freshChain();
        SceneDelta d2 = incDelta(1, 2, 1, {});
        d2.publicationSeq = 5;
        RenderScene::ApplyStatus st2 = s2.apply(d2);
        CHECK(!st2.ok && st2.reason == "sequence-ticket");
    }

    // frame-id-reused (same epoch) and zero frameId allowed.
    {
        RenderScene s = freshChain();
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 1, 1, {}));
        CHECK(!st.ok && st.reason == "frame-id-reused");
        CHECK(s.summary().faulted);
    }
    {
        RenderScene s = freshChain();
        SceneDelta d = incDelta(1, 0, 1, {});
        CHECK(s.apply(d).ok);
        CHECK(s.summary().lastFrameId == 1);
        // frameId 0 does not lower the watermark.
        CHECK(s.apply(incDelta(1, 2, 2, {})).ok);
        CHECK(s.summary().lastFrameId == 2);
    }

    // new-epoch-not-full variants.
    {
        RenderScene s = freshChain();
        // incremental new epoch
        RenderScene::ApplyStatus st = s.apply(incDelta(2, 2, 1, {}));
        CHECK(!st.ok && st.reason == "new-epoch-not-full" && st.phase == "epoch");
        CHECK(s.summary().faulted);
        CHECK(s.summary().faultReason == "new-epoch-not-full");
        CHECK(s.summary().sceneEpoch == 1 && s.summary().appliedSeq == 1 && s.summary().proxyCount == 3);

        RenderScene s2 = freshChain();
        SceneDelta d = makeChainFull(2, 2);
        d.baseSeq = 1; // wrong for a new epoch
        RenderScene::ApplyStatus st2 = s2.apply(d);
        CHECK(!st2.ok && st2.reason == "new-epoch-not-full");

        RenderScene s3 = freshChain();
        SceneDelta d3 = makeChainFull(2, 2);
        d3.nextSeq = 2;
        d3.publicationSeq = 2;
        CHECK(!s3.apply(d3).ok && s3.summary().lastRejectReason == "new-epoch-not-full");

        RenderScene s4 = freshChain();
        SceneDelta d4 = makeChainFull(2, 2);
        d4.publicationSeq = 2;
        CHECK(!s4.apply(d4).ok && s4.summary().lastRejectReason == "new-epoch-not-full");

        // Valid new-epoch full recovers from the fault.
        CHECK(s.apply(makeChainFull(2, 2)).ok);
        CHECK(!s.summary().faulted);
        CHECK(s.summary().sceneEpoch == 2 && s.summary().appliedSeq == 1);
        CHECK(s.summary().fullApplies == 2);
    }

    // frameId reuse across a new epoch is also rejected.
    {
        RenderScene s = freshChain();
        SceneDelta d = makeChainFull(2, 1);
        RenderScene::ApplyStatus st = s.apply(d);
        CHECK(!st.ok && st.reason == "frame-id-reused");
    }

    // New-epoch full replaces content entirely (old nodes gone, new ones present).
    {
        RenderScene s = freshChain();
        SceneDelta d = fullDelta(2, 2, {
            createChange(makeProxy(2, 10, 1, 0)),
            createChange(makeProxy(2, 11, 1, 1, 10, 1)),
        });
        CHECK(s.apply(d).ok);
        CHECK(s.summary().proxyCount == 2);
        CHECK(s.summary().sceneEpoch == 2);
        CHECK(s.findByIdentity(1) == nullptr);
        CHECK(s.findByIdentity(2) == nullptr);
        CHECK(s.findByIdentity(10) != nullptr && s.findByIdentity(11) != nullptr);
        CHECK(s.list()[0].key.sceneEpoch == 2 && s.list()[0].key.stableId == 10);
        // The new epoch resets generation history: stableId 11 was created at
        // generation 1 in epoch 2; after removal it must be recreated above 1.
        CHECK(s.apply(incDelta(2, 3, 1, { removeChange(ProxyKey{ 2, 11, 1 }) })).ok);
        RenderProxy againOld = makeProxy(2, 11, 1, 1, 10, 1);
        CHECK(s.apply(incDelta(2, 4, 2, { createChange(againOld) })).reason == "stale-generation");
        CHECK(s.apply(fullDelta(3, 5, {
            createChange(makeProxy(3, 10, 1, 0)),
            createChange(makeProxy(3, 11, 1, 1, 10, 1)),
        })).ok); // epoch 3 starts history from scratch: generation 1 is fine again
        CHECK(s.findByIdentity(11) != nullptr && s.findByIdentity(11)->key.generation == 1);
        CHECK(s.findByIdentity(11)->key.sceneEpoch == 3);
    }
}

static void testKeyAndMaskErrors()
{
    // duplicate-key
    {
        RenderScene s;
        RenderProxy p = makeProxy(1, 1, 1, 0);
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, { createChange(p), createChange(p) }));
        CHECK(!st.ok && st.reason == "duplicate-key" && st.phase == "keys");
        CHECK(s.summary().proxyCount == 0);
    }

    // key-epoch
    {
        RenderScene s;
        RenderProxy p = makeProxy(1, 1, 1, 0);
        ProxyChange c = createChange(p);
        c.key.sceneEpoch = 7;
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, { c }));
        CHECK(!st.ok && st.reason == "key-epoch");
    }

    // missing-key: generation 0
    {
        RenderScene s;
        RenderProxy p = makeProxy(1, 1, 1, 0);
        ProxyChange c = createChange(p);
        c.key.generation = 0;
        c.value.key.generation = 0;
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, { c }));
        CHECK(!st.ok && st.reason == "missing-key" && st.phase == "keys");
    }

    // invalid-value: stableId 0
    {
        RenderScene s;
        RenderProxy p = makeProxy(1, 1, 1, 0);
        RenderProxy q = makeProxy(1, 0, 1, 1);
        ProxyChange c = createChange(q);
        c.key.stableId = 0;
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, { createChange(p), c }));
        CHECK(!st.ok && st.reason == "invalid-value" && st.phase == "values");
    }

    // invalid-mask / empty-create
    {
        RenderScene s;
        RenderProxy p = makeProxy(1, 1, 1, 0);
        ProxyChange c = createChange(p);
        c.mask = 0;
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, { c }));
        CHECK(!st.ok && st.reason == "empty-create");
    }
    {
        RenderScene s;
        RenderProxy p = makeProxy(1, 1, 1, 0);
        ProxyChange c = createChange(p);
        c.mask = FTransform;
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, { c }));
        CHECK(!st.ok && st.reason == "invalid-mask");
    }
    {
        RenderScene s = freshChain();
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, { updateChange(ProxyKey{ 1, 1, 1 }, 0, RenderProxy{}) }));
        CHECK(!st.ok && st.reason == "invalid-mask");
        CHECK(s.summary().faulted);
    }
    {
        RenderScene s = freshChain();
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, { updateChange(ProxyKey{ 1, 1, 1 }, FTransform | (1u << 20), RenderProxy{}) }));
        CHECK(!st.ok && st.reason == "invalid-mask");
    }
    {
        RenderScene s = freshChain();
        ProxyChange c = removeChange(ProxyKey{ 1, 1, 1 });
        c.mask = FTransform;
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, { c }));
        CHECK(!st.ok && st.reason == "invalid-mask");
        CHECK(s.summary().faulted);
    }
    {
        // full packet containing an Update is rejected.
        RenderScene s;
        RenderProxy p = makeProxy(1, 1, 1, 0);
        ProxyChange c = updateChange(ProxyKey{ 1, 1, 1 }, FProjection, p);
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, { c }));
        CHECK(!st.ok);
    }

    // value.key mismatch -> invalid-value (Create and Update).
    {
        RenderScene s;
        RenderProxy p = makeProxy(1, 1, 1, 0);
        ProxyChange c = createChange(p);
        c.value.key.stableId = 9;
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, { c }));
        CHECK(!st.ok && st.reason == "invalid-value");
    }
    {
        RenderScene s = freshChain();
        RenderProxy partial;
        partial.projection = false;
        ProxyChange c = updateChange(ProxyKey{ 1, 1, 1 }, FProjection, partial);
        c.value.key = ProxyKey{ 1, 1, 1 };
        c.value.key.stableId = 2;
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, { c }));
        CHECK(!st.ok && st.reason == "invalid-value");
        // default (zero) value.key is also a mismatch
        RenderScene s2 = freshChain();
        RenderProxy partial2;
        partial2.projection = false;
        ProxyChange c2 = updateChange(ProxyKey{ 1, 1, 1 }, FProjection, partial2);
        c2.value.key = ProxyKey{};
        RenderScene::ApplyStatus st2 = s2.apply(incDelta(1, 2, 1, { c2 }));
        CHECK(!st2.ok && st2.reason == "invalid-value");
    }

    // create-existing: same key; same stableId, different generation.
    {
        RenderScene s = freshChain();
        RenderProxy dup = makeProxy(1, 2, 1, 1);
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, { createChange(dup) }));
        CHECK(!st.ok && st.reason == "create-existing");
        CHECK(s.summary().proxyCount == 3);

        RenderScene s2 = freshChain();
        RenderProxy higher = makeProxy(1, 2, 2, 1);
        RenderScene::ApplyStatus st2 = s2.apply(incDelta(1, 2, 1, { createChange(higher) }));
        CHECK(!st2.ok && st2.reason == "create-existing");
    }

    // stale-generation: remove in one batch, then recreate with the same
    // generation in the next batch. (The same key twice in one batch is
    // duplicate-key; a higher generation in the same batch is accepted and is
    // covered in testGenerationHistory.)
    {
        RenderScene s = freshChain();
        CHECK(s.apply(incDelta(1, 2, 1, { removeChange(ProxyKey{ 1, 3, 1 }) })).ok);
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 3, 2, { createChange(makeProxy(1, 3, 1, 2, 2, 1)) }));
        CHECK(!st.ok && st.reason == "stale-generation");
        CHECK(s.summary().proxyCount == 2);
        CHECK(s.findByIdentity(3) == nullptr);
    }
    // The same key twice in one batch is duplicate-key (even Remove + Create).
    {
        RenderScene s = freshChain();
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, {
            removeChange(ProxyKey{ 1, 3, 1 }),
            createChange(makeProxy(1, 3, 1, 2, 2, 1)),
        }));
        CHECK(!st.ok && st.reason == "duplicate-key");
        CHECK(s.summary().proxyCount == 3);
        CHECK(s.findByIdentity(3) != nullptr); // atomic: remove rolled back
    }

    // unknown-key for Update and Remove on an absent stableId.
    {
        RenderScene s = freshChain();
        RenderProxy partial;
        partial.projection = false;
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, { updateChange(ProxyKey{ 1, 77, 1 }, FProjection, partial) }));
        CHECK(!st.ok && st.reason == "unknown-key" && st.phase == "keys");
        RenderScene s2 = freshChain();
        RenderScene::ApplyStatus st2 = s2.apply(incDelta(1, 2, 1, { removeChange(ProxyKey{ 1, 77, 1 }) }));
        CHECK(!st2.ok && st2.reason == "unknown-key");
    }

    // stale-key: update/remove a key whose stableId now lives at generation 2.
    {
        RenderScene s = freshChain();
        CHECK(s.apply(incDelta(1, 2, 1, {
            removeChange(ProxyKey{ 1, 3, 1 }),
            createChange(makeProxy(1, 3, 2, 2, 2, 1)),
        })).ok);
        RenderProxy partial;
        partial.projection = false;
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 3, 2, { updateChange(ProxyKey{ 1, 3, 1 }, FProjection, partial) }));
        CHECK(!st.ok && st.reason == "stale-key");
        RenderScene s2 = freshChain();
        CHECK(s2.apply(incDelta(1, 2, 1, {
            removeChange(ProxyKey{ 1, 3, 1 }),
            createChange(makeProxy(1, 3, 2, 2, 2, 1)),
        })).ok);
        RenderScene::ApplyStatus st2 = s2.apply(incDelta(1, 3, 2, { removeChange(ProxyKey{ 1, 3, 1 }) }));
        CHECK(!st2.ok && st2.reason == "stale-key");
    }
}

static void testValueErrors()
{
    auto expectCreateFail = [](auto mutate, const char* reason, int line) -> void
    {
        RenderScene s;
        RenderProxy p = makeProxy(1, 1, 1, 0);
        mutate(p);
        ProxyChange c = createChange(p);
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, { c }));
        ++g_checks;
        if (st.ok || st.reason != reason)
        {
            ++g_fails;
            std::printf("FAIL %d (line %d): expected %s got ok=%d reason=%s phase=%s detail=%s\n", __LINE__, line, reason, (int)st.ok, st.reason.c_str(), st.phase.c_str(), st.detail.c_str());
        }
        ++g_checks;
        if (s.summary().proxyCount != 0 || s.summary().appliedSeq != 0)
        {
            ++g_fails;
            std::printf("FAIL %d: rejected batch changed state\n", __LINE__);
        }
    };

    expectCreateFail([](RenderProxy& p) { p.world[3][0] = std::numeric_limits<float>::quiet_NaN(); }, "invalid-value", __LINE__);
    expectCreateFail([](RenderProxy& p) { p.normal[1][1] = std::numeric_limits<float>::infinity(); }, "invalid-value", __LINE__);
    expectCreateFail([](RenderProxy& p) { p.boundsMin.x = std::numeric_limits<float>::quiet_NaN(); }, "invalid-value", __LINE__);
    expectCreateFail([](RenderProxy& p) { p.boundsValid = true; p.boundsMin = glm::vec3(2.0f); p.boundsMax = glm::vec3(1.0f); }, "invalid-value", __LINE__);
    expectCreateFail([](RenderProxy& p) { p.mesh.kind = 9; }, "invalid-handle", __LINE__);
    expectCreateFail([](RenderProxy& p) { p.mesh = matHandle(1); }, "invalid-handle", __LINE__);
    expectCreateFail([](RenderProxy& p) { p.mesh.generation = 0; }, "invalid-handle", __LINE__);
    expectCreateFail([](RenderProxy& p) { p.mesh = ProxyHandle{ kProxyHandleNone, 1, 0 }; }, "invalid-handle", __LINE__);
    expectCreateFail([](RenderProxy& p) { p.material.kind = kProxyHandleMesh; }, "invalid-handle", __LINE__);
    expectCreateFail([](RenderProxy& p) { p.material.generation = 0; }, "invalid-handle", __LINE__);
    expectCreateFail([](RenderProxy& p) { p.meshVersion = 0; }, "stale-version", __LINE__);
    expectCreateFail([](RenderProxy& p) { p.materialVersion = 0; }, "stale-version", __LINE__);
    expectCreateFail([](RenderProxy& p) { p.parentStableId = 1; p.parentGeneration = 0; }, "invalid-value", __LINE__);

    // No mesh / no material is a legal proxy (absent handle + version 0).
    {
        RenderScene s;
        RenderProxy p = makeProxy(1, 5, 1, 0);
        p.mesh = ProxyHandle{};
        p.meshVersion = 0;
        p.material = ProxyHandle{};
        p.materialVersion = 0;
        p.boundsValid = false;
        CHECK(s.apply(fullDelta(1, 1, { createChange(p) })).ok);
        CHECK(s.findByIdentity(5) != nullptr && s.findByIdentity(5)->mesh.kind == kProxyHandleNone);
        // Version without a handle is invalid.
        RenderProxy q = p;
        q = makeProxy(1, 6, 1, 1);
        q.mesh = ProxyHandle{};
        q.meshVersion = 2;
        RenderScene s2;
        RenderScene::ApplyStatus st = s2.apply(fullDelta(1, 1, { createChange(q) }));
        CHECK(!st.ok && st.reason == "invalid-value");
    }

    // Updating a Mesh masked field requires a legal handle tuple too.
    {
        RenderScene s = freshChain();
        RenderProxy partial;
        partial.mesh = ProxyHandle{ kProxyHandleNone, 0, 0 };
        partial.meshVersion = 0;
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, { updateChange(ProxyKey{ 1, 1, 1 }, FMesh, partial) }));
        CHECK(!st.ok && st.reason == "stale-version");
        RenderScene s2 = freshChain();
        RenderProxy partial2;
        partial2.mesh = matHandle(1);
        partial2.meshVersion = 5;
        RenderScene::ApplyStatus st2 = s2.apply(incDelta(1, 2, 1, { updateChange(ProxyKey{ 1, 1, 1 }, FMesh, partial2) }));
        CHECK(!st2.ok && st2.reason == "invalid-handle");
    }

    // Version downgrade rejected.
    {
        RenderScene s = freshChain();
        RenderProxy partial;
        partial.mesh = meshHandle(1);
        partial.meshVersion = 3;
        CHECK(s.apply(incDelta(1, 2, 1, { updateChange(ProxyKey{ 1, 1, 1 }, FMesh, partial) })).ok);
        CHECK(s.findByIdentity(1)->meshVersion == 3);
        RenderProxy down;
        down.mesh = meshHandle(9, 4);
        down.meshVersion = 2;
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 3, 2, { updateChange(ProxyKey{ 1, 1, 1 }, FMesh, down) }));
        CHECK(!st.ok && st.reason == "stale-version" && st.phase == "versions");
        CHECK(s.summary().faulted);
        CHECK(s.findByIdentity(1)->meshVersion == 3); // atomic
        // Faulted epoch refuses further deltas; a new-epoch full recovers.
        CHECK(s.apply(incDelta(1, 4, 2, {})).reason == "epoch-faulted");
        CHECK(s.apply(fullDelta(2, 4, { createChange(makeProxy(2, 10, 1, 0)) })).ok);
        CHECK(!s.summary().faulted);
    }

    // Equal or higher version accepted; handle swap with non-decreasing
    // version accepted; material version/flags follow the same rule.
    {
        RenderScene s = freshChain();
        RenderProxy partial;
        partial.mesh = meshHandle(1);
        partial.meshVersion = 3;
        CHECK(s.apply(incDelta(1, 2, 1, { updateChange(ProxyKey{ 1, 1, 1 }, FMesh, partial) })).ok);
        CHECK(s.findByIdentity(1)->meshVersion == 3);
        RenderProxy same;
        same.mesh = meshHandle(9, 4);
        same.meshVersion = 3;
        CHECK(s.apply(incDelta(1, 3, 2, { updateChange(ProxyKey{ 1, 1, 1 }, FMesh, same) })).ok);
        CHECK(s.findByIdentity(1)->mesh.slot == 9 && s.findByIdentity(1)->meshVersion == 3);
        RenderProxy higher;
        higher.mesh = meshHandle(10, 4);
        higher.meshVersion = 4;
        CHECK(s.apply(incDelta(1, 4, 3, { updateChange(ProxyKey{ 1, 1, 1 }, FMesh, higher) })).ok);
        CHECK(s.findByIdentity(1)->mesh.slot == 10 && s.findByIdentity(1)->meshVersion == 4);

        RenderProxy mdown;
        mdown.material = matHandle(1);
        mdown.materialVersion = 1; // equals applied -> accepted, flags default 0
        CHECK(s.apply(incDelta(1, 5, 4, { updateChange(ProxyKey{ 1, 1, 1 }, FMaterial, mdown) })).ok);
        CHECK(s.findByIdentity(1)->materialVersion == 1 && s.findByIdentity(1)->materialFlags == 0);
        RenderProxy matUp;
        matUp.material = matHandle(2, 3);
        matUp.materialVersion = 2;
        matUp.materialFlags = 7;
        CHECK(s.apply(incDelta(1, 6, 5, { updateChange(ProxyKey{ 1, 1, 1 }, FMaterial, matUp) })).ok);
        CHECK(s.findByIdentity(1)->materialVersion == 2 && s.findByIdentity(1)->materialFlags == 7);
        RenderProxy matDown;
        matDown.material = matHandle(2, 3);
        matDown.materialVersion = 1;
        RenderScene::ApplyStatus st2 = s.apply(incDelta(1, 7, 6, { updateChange(ProxyKey{ 1, 1, 1 }, FMaterial, matDown) }));
        CHECK(!st2.ok && st2.reason == "stale-version" && st2.phase == "versions");
    }

    // boundsValid=false allows inverted min/max; still finite-checked.
    {
        RenderScene s;
        RenderProxy p = makeProxy(1, 1, 1, 0);
        p.boundsValid = false;
        p.boundsMin = glm::vec3(5.0f);
        p.boundsMax = glm::vec3(-5.0f);
        CHECK(s.apply(fullDelta(1, 1, { createChange(p) })).ok);
    }
}

static void testDependencies()
{
    // missing-parent: parent absent.
    {
        RenderScene s;
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, {
            createChange(makeProxy(1, 1, 1, 0)),
            createChange(makeProxy(1, 2, 1, 1, 5, 1)),
        }));
        CHECK(!st.ok && st.reason == "missing-parent" && st.phase == "dependencies");
        CHECK(s.summary().proxyCount == 0);
        CHECK(s.summary().appliedSeq == 0);
    }

    // parent created later in the same batch is not visible to the earlier child.
    {
        RenderScene s;
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, {
            createChange(makeProxy(1, 1, 1, 0, 2, 1)),
            createChange(makeProxy(1, 2, 1, 1)),
        }));
        CHECK(!st.ok && st.reason == "missing-parent");
    }

    // parent generation mismatch.
    {
        RenderScene s = freshChain();
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, {
            createChange(makeProxy(1, 9, 1, 3, 3, 2)),
        }));
        CHECK(!st.ok && st.reason == "dependency" && st.phase == "dependencies");
        CHECK(s.summary().proxyCount == 3); // atomic
    }

    // self parent (Create).
    {
        RenderScene s;
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, {
            createChange(makeProxy(1, 1, 1, 0, 1, 1)),
        }));
        CHECK(!st.ok && st.reason == "dependency");
    }

    // cycle a -> b -> a via updates.
    {
        RenderScene s = freshChain();
        RenderProxy toB;
        toB.parentStableId = 2;
        toB.parentGeneration = 1;
        RenderProxy toC;
        toC.parentStableId = 3;
        toC.parentGeneration = 1;
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, {
            updateChange(ProxyKey{ 1, 1, 1 }, FHierarchy, toC), // 1 -> 3
            updateChange(ProxyKey{ 1, 2, 1 }, FHierarchy, toB), // 2 -> 2 (self)
        }));
        CHECK(!st.ok && st.reason == "dependency");
        RenderScene s2 = freshChain();
        // 1 -> 3, 3 -> 1 in one batch: first update is fine, second closes the loop.
        RenderProxy oneToThree;
        oneToThree.parentStableId = 3;
        oneToThree.parentGeneration = 1;
        RenderProxy threeToOne;
        threeToOne.parentStableId = 1;
        threeToOne.parentGeneration = 1;
        RenderScene::ApplyStatus st2 = s2.apply(incDelta(1, 2, 1, {
            updateChange(ProxyKey{ 1, 1, 1 }, FHierarchy, oneToThree),
            updateChange(ProxyKey{ 1, 3, 1 }, FHierarchy, threeToOne),
        }));
        CHECK(!st2.ok && st2.reason == "dependency");
        CHECK(s2.findByIdentity(1)->parentStableId == 0); // atomic
        CHECK(s2.findByIdentity(3)->parentStableId == 2);
    }
    {
        // Reparenting a node under its own descendant is a cycle: 2's parent is
        // 1 and 3's parent is 2, so making 2 a child of 3 closes 2 -> 3 -> 2.
        RenderScene s = freshChain();
        RenderProxy twoToThree;
        twoToThree.parentStableId = 3;
        twoToThree.parentGeneration = 1;
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, {
            updateChange(ProxyKey{ 1, 2, 1 }, FHierarchy, twoToThree),
        }));
        CHECK(!st.ok && st.reason == "dependency");
        CHECK(s.findByIdentity(2)->parentStableId == 1);
    }

    // Remove a parent that is still referenced: whole batch rejected.
    {
        RenderScene s = freshChain();
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, {
            removeChange(ProxyKey{ 1, 2, 1 }),
        }));
        CHECK(!st.ok && (st.reason == "parent-removed" || st.reason == "dependency" || st.reason == "missing-parent"));
        CHECK(st.phase == "dependencies");
        CHECK(s.summary().proxyCount == 3);
        CHECK(s.findByIdentity(2) != nullptr && s.findByIdentity(3) != nullptr);
    }

    // Remove a parent together with its children: accepted.
    {
        RenderScene s = freshChain();
        CHECK(s.apply(incDelta(1, 2, 1, {
            removeChange(ProxyKey{ 1, 3, 1 }),
            removeChange(ProxyKey{ 1, 2, 1 }),
        })).ok);
        CHECK(s.summary().proxyCount == 1);
        CHECK(s.findByIdentity(1) != nullptr && s.findByIdentity(2) == nullptr && s.findByIdentity(3) == nullptr);
        CHECK(s.list()[0].key.stableId == 1);
    }

    // Remove parent + reparent the child to a surviving node in the same batch
    // (and close the traversalOrder gap left by the removed node 2).
    {
        RenderScene s = freshChain();
        RenderProxy reparent;
        reparent.parentStableId = 1;
        reparent.parentGeneration = 1;
        reparent.traversalOrder = 1;
        CHECK(s.apply(incDelta(1, 2, 1, {
            removeChange(ProxyKey{ 1, 2, 1 }),
            updateChange(ProxyKey{ 1, 3, 1 }, FHierarchy | FOrder, reparent),
        })).ok);
        CHECK(s.findByIdentity(3) != nullptr && s.findByIdentity(3)->parentStableId == 1);
        CHECK(s.findByIdentity(2) == nullptr);
        CHECK(s.list().size() == 2 && s.list()[0].key.stableId == 1 && s.list()[1].key.stableId == 3);
    }

    // Create a child of a parent that this batch removes (child before remove):
    // the final invariant rejects the batch.
    {
        RenderScene s = freshChain();
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, {
            createChange(makeProxy(1, 9, 1, 2, 3, 1)),
            removeChange(ProxyKey{ 1, 3, 1 }),
        }));
        CHECK(!st.ok && st.reason == "parent-removed");
        CHECK(s.summary().proxyCount == 3);
    }

    // Remove parent then create child referring to it later in the batch.
    {
        RenderScene s = freshChain();
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, {
            removeChange(ProxyKey{ 1, 3, 1 }),
            createChange(makeProxy(1, 9, 1, 2, 3, 1)),
        }));
        CHECK(!st.ok && (st.reason == "parent-removed" || st.reason == "missing-parent"));
        CHECK(s.summary().proxyCount == 3);
    }

    // Recreate a parent at a higher generation; a child still pointing at the
    // old generation is rejected (the parent's generation changed).
    {
        RenderScene s = freshChain();
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, {
            removeChange(ProxyKey{ 1, 2, 1 }),
            createChange(makeProxy(1, 2, 2, 1, 1, 1)),
        }));
        CHECK(!st.ok && st.reason == "dependency");
        CHECK(s.summary().proxyCount == 3);
        CHECK(s.findByIdentity(2) != nullptr && s.findByIdentity(2)->key.generation == 1); // atomic

        // Removing the child and recreating both at generation 2 in one batch
        // is accepted.
        RenderScene s2 = freshChain();
        CHECK(s2.apply(incDelta(1, 2, 1, {
            removeChange(ProxyKey{ 1, 3, 1 }),
            removeChange(ProxyKey{ 1, 2, 1 }),
            createChange(makeProxy(1, 2, 2, 1, 1, 1)),
            createChange(makeProxy(1, 3, 2, 2, 2, 2)),
        })).ok);
        CHECK(s2.findByIdentity(2)->key.generation == 2);
        CHECK(s2.findByIdentity(3)->parentStableId == 2 && s2.findByIdentity(3)->parentGeneration == 2);
        CHECK(s2.findByIdentity(3)->key.generation == 2);
    }

    // Root reparented to the root is fine; then 2 (now root) can adopt 1.
    {
        RenderScene s = freshChain();
        RenderProxy childToRoot;
        childToRoot.parentStableId = 0;
        childToRoot.parentGeneration = 0;
        CHECK(s.apply(incDelta(1, 2, 1, { updateChange(ProxyKey{ 1, 3, 1 }, FHierarchy, childToRoot) })).ok);
        CHECK(s.findByIdentity(3)->parentStableId == 0);
        RenderProxy twoToRoot;
        twoToRoot.parentStableId = 0;
        twoToRoot.parentGeneration = 0;
        CHECK(s.apply(incDelta(1, 3, 2, { updateChange(ProxyKey{ 1, 2, 1 }, FHierarchy, twoToRoot) })).ok);
        CHECK(s.findByIdentity(2)->parentStableId == 0);
        RenderProxy oneToTwo;
        oneToTwo.parentStableId = 2;
        oneToTwo.parentGeneration = 1;
        CHECK(s.apply(incDelta(1, 4, 3, { updateChange(ProxyKey{ 1, 1, 1 }, FHierarchy, oneToTwo) })).ok);
        CHECK(s.findByIdentity(1)->parentStableId == 2);
    }
}

static void testOrderAndCapacity()
{
    // traversalOrder out of range.
    {
        RenderScene s;
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, {
            createChange(makeProxy(1, 1, 1, 0)),
            createChange(makeProxy(1, 2, 1, 5)),
        }));
        CHECK(!st.ok && st.reason == "order" && st.phase == "order");
        CHECK(s.summary().proxyCount == 0);
    }
    // duplicate traversalOrder.
    {
        RenderScene s;
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, {
            createChange(makeProxy(1, 1, 1, 1)),
            createChange(makeProxy(1, 2, 1, 1)),
        }));
        CHECK(!st.ok && st.reason == "order");
    }
    // full packet: traversalOrder must equal the change index (so a full
    // packet whose order fields are swapped is rejected).
    {
        RenderScene s;
        RenderScene::ApplyStatus st = s.apply(fullDelta(1, 1, {
            createChange(makeProxy(1, 1, 1, 1)),
            createChange(makeProxy(1, 2, 1, 0)),
        }));
        CHECK(!st.ok && st.reason == "order" && st.phase == "order");
    }
    // incremental: non-permutation after an update.
    {
        RenderScene s = freshChain();
        RenderProxy o;
        o.traversalOrder = 7;
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, { updateChange(ProxyKey{ 1, 1, 1 }, FOrder, o) }));
        CHECK(!st.ok && st.reason == "order");
        CHECK(s.summary().faulted);
        CHECK(s.list()[0].traversalOrder == 0); // atomic
    }
    {
        // gap in the order after a removal: removing leaf node 2 (order 1)
        // leaves orders {0, 2, 3}, which is not a permutation of 0..2.
        RenderScene s;
        CHECK(s.apply(fullDelta(1, 1, {
            createChange(makeProxy(1, 1, 1, 0)),
            createChange(makeProxy(1, 2, 1, 1)),
            createChange(makeProxy(1, 3, 1, 2, 1, 1)),
            createChange(makeProxy(1, 4, 1, 3, 3, 1)),
        })).ok);
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, { removeChange(ProxyKey{ 1, 2, 1 }) }));
        CHECK(!st.ok && st.reason == "order");
        CHECK(s.summary().proxyCount == 4);
        CHECK(s.findByIdentity(2) != nullptr);
    }

    // capacity.
    {
        RenderScene s(2);
        CHECK(s.capacity() == 2);
        RenderScene::ApplyStatus st = s.apply(makeChainFull(1, 1));
        CHECK(!st.ok && st.reason == "capacity" && st.phase == "capacity");
        CHECK(s.summary().proxyCount == 0);
        CHECK(s.apply(fullDelta(1, 2, {
            createChange(makeProxy(1, 1, 1, 0)),
            createChange(makeProxy(1, 2, 1, 1, 1, 1)),
        })).ok);
        RenderScene::ApplyStatus st2 = s.apply(incDelta(1, 3, 1, { createChange(makeProxy(1, 3, 1, 2, 1, 1)) }));
        CHECK(!st2.ok && st2.reason == "capacity");
        CHECK(s.summary().proxyCount == 2);
    }
    {
        RenderScene s;
        s.setCapacity(1);
        RenderScene::ApplyStatus st = s.apply(makeChainFull(1, 1));
        CHECK(!st.ok && st.reason == "capacity");
    }
}

static void testDigestAndAtomicity()
{
    // Digest: independent scene with the same content (new epoch) matches.
    RenderScene a;
    CHECK(a.apply(makeChainFull(1, 1)).ok);
    const std::uint64_t digestA = a.summary().contentDigest;

    RenderScene b;
    CHECK(b.apply(makeChainFull(2, 1)).ok);
    // Keys include sceneEpoch -> digest differs across epochs.
    CHECK(b.summary().contentDigest == b.computeContentDigest());
    CHECK(b.summary().contentDigest != digestA);

    RenderScene c;
    SceneDelta full = makeChainFull(1, 1);
    full.changes[1].value.castShadow = false;
    CHECK(c.apply(full).ok);
    CHECK(c.summary().contentDigest != digestA);

    // A rejected batch leaves content, seq, epoch, digest and counters (except
    // rejected/fault/lastReject) untouched.
    {
        RenderScene s = freshChain();
        const RenderScene::Summary before = s.summary();
        const std::vector<RenderProxy> listBefore = s.list();
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, {
            createChange(makeProxy(1, 9, 1, 3, 1, 1)),
            createChange(makeProxy(1, 10, 1, 4, 1, 1)),
            updateChange(ProxyKey{ 1, 1, 1 }, FMesh, [] { RenderProxy p; p.mesh = meshHandle(1); p.meshVersion = 0; return p; }()),
        }));
        CHECK(!st.ok);
        const RenderScene::Summary& after = s.summary();
        CHECK(after.contentDigest == before.contentDigest);
        CHECK(after.proxyCount == before.proxyCount);
        CHECK(after.appliedSeq == before.appliedSeq);
        CHECK(after.sceneEpoch == before.sceneEpoch);
        CHECK(after.appliedCreates == before.appliedCreates);
        CHECK(after.appliedUpdates == before.appliedUpdates);
        CHECK(after.appliedRemoves == before.appliedRemoves);
        CHECK(after.deltaApplies == before.deltaApplies);
        CHECK(after.faulted == true);
        CHECK(after.rejectedApplies == before.rejectedApplies + 1);
        CHECK(after.lastRejectReason == st.reason && after.lastRejectPhase == st.phase);
        CHECK(after.faultReason == st.reason);
        CHECK(s.list().size() == listBefore.size());
        for (std::size_t i = 0; i < listBefore.size(); ++i)
        {
            CHECK(s.list()[i].key.stableId == listBefore[i].key.stableId);
            CHECK(s.list()[i].world[3][0] == listBefore[i].world[3][0]);
        }
        CHECK(s.findByIdentity(9) == nullptr && s.findByIdentity(10) == nullptr);
        CHECK(s.summary().contentDigest == s.computeContentDigest());
    }

    // Copy of a scene is independent.
    {
        RenderScene s = freshChain();
        RenderScene copy = s;
        CHECK(copy.summary().contentDigest == s.summary().contentDigest);
        CHECK(copy.apply(incDelta(1, 2, 1, { removeChange(ProxyKey{ 1, 3, 1 }) })).ok);
        CHECK(copy.summary().proxyCount == 2);
        CHECK(s.summary().proxyCount == 3);
    }

    // Constructor with capacity and default capacity.
    {
        RenderScene s(100);
        CHECK(s.capacity() == 100);
        RenderScene d;
        CHECK(d.capacity() == 8192);
    }
}

static void testGenerationHistory()
{
    // Generation history persists across batches inside an epoch: after a
    // remove, recreating with the same generation is stale, higher is fine.
    {
        RenderScene s = freshChain();
        CHECK(s.apply(incDelta(1, 2, 1, { removeChange(ProxyKey{ 1, 3, 1 }) })).ok);
        CHECK(s.findByIdentity(3) == nullptr);
        // Higher generation recreates the stableId.
        RenderProxy higher = makeProxy(1, 3, 2, 2, 2, 1);
        CHECK(s.apply(incDelta(1, 3, 2, { createChange(higher) })).ok);
        CHECK(s.findByIdentity(3) != nullptr && s.findByIdentity(3)->key.generation == 2);
        // ... and generation 2 cannot be reused after a second remove.
        CHECK(s.apply(incDelta(1, 4, 3, { removeChange(ProxyKey{ 1, 3, 2 }) })).ok);
        RenderProxy again2 = makeProxy(1, 3, 2, 2, 2, 1);
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 5, 4, { createChange(again2) }));
        CHECK(!st.ok && st.reason == "stale-generation");
        CHECK(s.summary().proxyCount == 2);
    }

    // Recreating a removed stableId with its old generation is stale, and the
    // rejected delta faults the epoch; a new-epoch full recovers.
    {
        RenderScene s = freshChain();
        CHECK(s.apply(incDelta(1, 2, 1, { removeChange(ProxyKey{ 1, 3, 1 }) })).ok);
        RenderProxy again = makeProxy(1, 3, 1, 2, 2, 1);
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 3, 2, { createChange(again) }));
        CHECK(!st.ok && st.reason == "stale-generation");
        CHECK(s.summary().faulted && s.summary().proxyCount == 2 && s.findByIdentity(3) == nullptr);
        CHECK(s.apply(incDelta(1, 4, 2, {})).reason == "epoch-faulted");
        CHECK(s.apply(fullDelta(2, 4, { createChange(makeProxy(2, 1, 1, 0)) })).ok);
        CHECK(!s.summary().faulted && s.summary().sceneEpoch == 2);
    }

    // A stableId created and removed across two batches still records its
    // generation, so recreating it at the same generation is stale.
    {
        RenderScene s;
        CHECK(s.apply(fullDelta(1, 1, { createChange(makeProxy(1, 1, 1, 0)) })).ok);
        CHECK(s.apply(incDelta(1, 2, 1, {
            removeChange(ProxyKey{ 1, 1, 1 }),
            createChange(makeProxy(1, 2, 1, 0)),
        })).ok);
        CHECK(s.summary().proxyCount == 1 && s.findByIdentity(2) != nullptr);
        CHECK(s.apply(incDelta(1, 3, 2, { removeChange(ProxyKey{ 1, 2, 1 }) })).ok);
        CHECK(s.summary().proxyCount == 0);
        RenderScene::ApplyStatus st = s.apply(incDelta(1, 4, 3, { createChange(makeProxy(1, 2, 1, 0)) }));
        CHECK(!st.ok && st.reason == "stale-generation");
        CHECK(s.summary().proxyCount == 0);
    }

    // Remove + Create with a higher generation in the same batch is accepted.
    {
        RenderScene s = freshChain();
        CHECK(s.apply(incDelta(1, 2, 1, {
            removeChange(ProxyKey{ 1, 3, 1 }),
            createChange(makeProxy(1, 3, 7, 2, 2, 1)),
        })).ok);
        CHECK(s.findByIdentity(3) != nullptr && s.findByIdentity(3)->key.generation == 7);
        CHECK(s.list().size() == 3);
        CHECK(s.list()[2].key.stableId == 3);
    }

    // Create new stableId with generation 5 is allowed (only must exceed history).
    {
        RenderScene s;
        CHECK(s.apply(fullDelta(1, 1, { createChange(makeProxy(1, 4, 5, 0)) })).ok);
        CHECK(s.findByIdentity(4) != nullptr && s.findByIdentity(4)->key.generation == 5);
    }
}

static void testChainUpdateOrderIndependence()
{
    // Incremental batch: parent and child both created in one batch, parent
    // first, with remove of an old node anywhere in the list.
    RenderScene s;
    CHECK(s.apply(fullDelta(1, 1, {
        createChange(makeProxy(1, 1, 1, 0)),
        createChange(makeProxy(1, 2, 1, 1, 1, 1)),
    })).ok);
    RenderScene::ApplyStatus st = s.apply(incDelta(1, 2, 1, {
        createChange(makeProxy(1, 3, 1, 2, 2, 1)),
        removeChange(ProxyKey{ 1, 2, 1 }), // removed after creating its child -> final check
    }));
    CHECK(!st.ok && (st.reason == "parent-removed" || st.reason == "dependency"));
    CHECK(s.summary().proxyCount == 2);

    // Same but child reparented before the remove: accepted.
    RenderScene s2;
    CHECK(s2.apply(fullDelta(1, 1, {
        createChange(makeProxy(1, 1, 1, 0)),
        createChange(makeProxy(1, 2, 1, 1, 1, 1)),
    })).ok);
    RenderProxy child;
    child.parentStableId = 1;
    child.parentGeneration = 1;
    CHECK(s2.apply(incDelta(1, 2, 1, {
        updateChange(ProxyKey{ 1, 3, 1 }, FHierarchy, child), // will fail: key absent
    })).reason == "unknown-key");
}

static void testDigestSensitivity()
{
    auto base = [] { return makeChainFull(1, 1); };
    RenderScene a;
    CHECK(a.apply(base()).ok);
    RenderScene a2;
    CHECK(a2.apply(base()).ok);
    const std::uint64_t baseDigest = a.summary().contentDigest;
    CHECK(baseDigest != 0);
    CHECK(a2.summary().contentDigest == baseDigest); // same content, same digest

    // frameId is not content: a different frameId yields the same digest.
    {
        RenderScene s;
        CHECK(s.apply(makeChainFull(1, 77)).ok);
        CHECK(s.summary().contentDigest == baseDigest);
    }

    auto expectDifferent = [&](const char* name, auto mutate)
    {
        SceneDelta d = base();
        mutate(d);
        RenderScene s;
        RenderScene::ApplyStatus st = s.apply(d);
        ++g_checks;
        if (!st.ok)
        {
            ++g_fails;
            std::printf("FAIL digest '%s': apply rejected: %s (%s) %s\n", name, st.reason.c_str(), st.phase.c_str(), st.detail.c_str());
            return;
        }
        ++g_checks;
        if (s.summary().contentDigest == baseDigest)
        {
            ++g_fails;
            std::printf("FAIL digest: '%s' did not change the content digest\n", name);
        }
        CHECK(s.summary().contentDigest == s.computeContentDigest());
    };

    expectDifferent("world", [](SceneDelta& d) { d.changes[1].value.world[3][0] += 1.0f; });
    expectDifferent("normal", [](SceneDelta& d) { d.changes[1].value.normal[0][0] = 2.0f; });
    expectDifferent("transformValid", [](SceneDelta& d) { d.changes[1].value.transformValid = false; });
    expectDifferent("boundsMin", [](SceneDelta& d) { d.changes[1].value.boundsMin.x = -2.0f; });
    expectDifferent("boundsMax", [](SceneDelta& d) { d.changes[1].value.boundsMax.x = 2.0f; });
    expectDifferent("boundsValid", [](SceneDelta& d) { d.changes[1].value.boundsValid = false; });
    expectDifferent("mesh handle", [](SceneDelta& d) { d.changes[1].value.mesh = meshHandle(7); });
    expectDifferent("meshVersion", [](SceneDelta& d) { d.changes[1].value.meshVersion = 2; });
    expectDifferent("material handle", [](SceneDelta& d) { d.changes[1].value.material = matHandle(7); });
    expectDifferent("materialVersion", [](SceneDelta& d) { d.changes[1].value.materialVersion = 2; });
    expectDifferent("materialFlags", [](SceneDelta& d) { d.changes[1].value.materialFlags = 1; });
    expectDifferent("drawLayer", [](SceneDelta& d) { d.changes[1].value.drawLayer = 3; });
    expectDifferent("blend", [](SceneDelta& d) { d.changes[1].value.blend = true; });
    expectDifferent("castShadow", [](SceneDelta& d) { d.changes[1].value.castShadow = false; });
    expectDifferent("projection", [](SceneDelta& d) { d.changes[1].value.projection = false; });
    expectDifferent("instancingBatchKey", [](SceneDelta& d) { d.changes[1].value.instancingBatchKey = 9; });
    expectDifferent("parent", [](SceneDelta& d) { d.changes[1].value.parentStableId = 0; d.changes[1].value.parentGeneration = 0; });
    expectDifferent("generation", [](SceneDelta& d) { d.changes[1].value.key.generation = 2; d.changes[1].key.generation = 2; d.changes[2].value.parentGeneration = 2; });
    expectDifferent("stableId", [](SceneDelta& d) { d.changes[1].value.key.stableId = 5; d.changes[1].key.stableId = 5; d.changes[2].value.parentStableId = 5; });
    expectDifferent("epoch", [](SceneDelta& d) { d.sceneEpoch = 2; d.changes[0].key.sceneEpoch = 2; d.changes[1].key.sceneEpoch = 2; d.changes[2].key.sceneEpoch = 2; d.changes[0].value.key.sceneEpoch = 2; d.changes[1].value.key.sceneEpoch = 2; d.changes[2].value.key.sceneEpoch = 2; });

    // Traversal order is content: two roots listed in opposite order differ.
    {
        RenderScene s1;
        CHECK(s1.apply(fullDelta(1, 1, {
            createChange(makeProxy(1, 1, 1, 0)),
            createChange(makeProxy(1, 2, 1, 1)),
        })).ok);
        RenderScene s2;
        CHECK(s2.apply(fullDelta(1, 1, {
            createChange(makeProxy(1, 2, 1, 0)),
            createChange(makeProxy(1, 1, 1, 1)),
        })).ok);
        CHECK(s1.summary().contentDigest != s2.summary().contentDigest);
        CHECK(s1.list()[0].key.stableId == 1 && s2.list()[0].key.stableId == 2);
    }
}

int main()
{
    testHappyPath();
    testEpochAndSequence();
    testKeyAndMaskErrors();
    testValueErrors();
    testDependencies();
    testOrderAndCapacity();
    testDigestAndAtomicity();
    testGenerationHistory();
    testChainUpdateOrderIndependence();
    testDigestSensitivity();
    std::printf("RenderScene tests: %d checks, %d failures\n", g_checks, g_fails);
    if (g_fails == 0)
        std::printf("RenderScene tests passed\n");
    return g_fails == 0 ? 0 : 1;
}
