#include "RuntimeFrameBaselineReplay.h"

#include <bit>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <locale>
#include <memory>
#include <vector>

#include "AppRuntimeContext.h"
#include "RuntimeEditorLifecycleState.h"
#include "RuntimeVerificationOutcome.h"
#include "VfxSession.h"
#include "../camera/perspectivecamera.h"
#include "../engine/ActorAdapters.h"
#include "../engine/Level.h"
#include "../engine/World.h"
#include "../engine/serialization/SceneAsset.h"
#include "../engine/vfx/RecipeStore.h"
#include "../framework/scene.h"
#include "../mesh/mesh.h"
#include "../renderer/FrameRenderTargets.h"
#include "../renderer/RendererFrameStats.h"
#include "../renderer/renderer.h"
#include "../tools/editor/EditorPropertyCommands.h"

namespace GL_RUNTIME
{
    namespace
    {
        using namespace GLengine;
        using namespace GLengine::Serialization;
        using GL_EDITOR::RelativeTransformGesture;
        constexpr int kEditorNodes = 128;
        constexpr int kPressureNodes = 4096;
        constexpr int kMotionNodes = 256;
        constexpr unsigned int kDragPeriod = 60;
        constexpr std::uint32_t kEffectSeeds[] = { 0x511u, 0x522u, 0x533u, 0x544u };
        constexpr std::uint64_t kDigestInitial = 14695981039346656037ull;

        struct ReplayNode
        {
            MeshComponent* component{ nullptr };
            Transform base;
        };

        struct ReplayState
        {
            bool pressure{ false };
            std::vector<ReplayNode> nodes;
            RuntimeEditorLifecycleState* editor{ nullptr };
            std::unique_ptr<RelativeTransformGesture> gesture;
            unsigned int frame{ 0 };
            unsigned int reportedFrame{ 0 };
            struct Sample
            {
                unsigned int frame{}, drags{};
                const char* action{};
                std::uint64_t digest{};
                Vector3 location{};
            };
            Sample samples[2]{};
            unsigned int committedDrags{ 0 };
            const char* action{ "none" };
            std::uint64_t identityDigest{ kDigestInitial };
            std::uint64_t poseDigest{ kDigestInitial };
            VfxSession effects;
            std::vector<GL_VFX::EffectId> effectIds;
            FrameExtras frozen;
            std::ofstream csv;
        };

        std::unique_ptr<ReplayState> state;

        bool fail(const std::string& reason)
        {
            std::cerr << "FrameReplay error=" << reason << '\n';
            RuntimeVerificationOutcome::markFailed();
            return false;
        }

        void hashInteger(std::uint64_t& digest, std::uint32_t value)
        {
            for (int byte = 0; byte < 4; ++byte)
            {
                digest ^= (value >> (byte * 8)) & 0xffu;
                digest *= 1099511628211ull;
            }
        }

        void hashTransform(std::uint64_t& digest, const Transform& transform)
        {
            for (const auto& value : {transform.location, transform.rotation, transform.scale})
            {
                hashInteger(digest, std::bit_cast<std::uint32_t>(value.x));
                hashInteger(digest, std::bit_cast<std::uint32_t>(value.y));
                hashInteger(digest, std::bit_cast<std::uint32_t>(value.z));
            }
        }

        Vector3 basePosition(int index, bool pressure)
        {
            const int columns = pressure ? 64 : 16;
            const int rows = pressure ? 64 : 8;
            return { static_cast<float>(index % columns) - (columns - 1) * 0.5f,
                static_cast<float>(index / columns) - (rows - 1) * 0.5f, -1.0f };
        }

        bool setPose(GLframework::AppRuntimeContext& context, bool pressure)
        {
            auto* camera = dynamic_cast<PerspectiveCamera*>(context.cameraLights.camera);
            const auto& target = context.renderResources.frameRenderTargets();
            if (!camera || !target.getWidth() || !target.getHeight())
                return fail("invalid-camera-or-target");
            camera->mPosition = { 0.0f, 0.0f, pressure ? 104.0f : 16.0f };
            camera->mRight = { 1.0f, 0.0f, 0.0f };
            camera->mUp = { 0.0f, 1.0f, 0.0f };
            camera->mFovy = 50.0f;
            camera->mAspect = static_cast<float>(target.getWidth()) /
                static_cast<float>(target.getHeight());
            camera->mNear = 0.1f;
            camera->mFar = 300.0f;
            return true;
        }

        bool prepareEffects(ReplayState& replay)
        {
            GL_VFX::RecipeStore store;
            const auto loaded = store.load("game:/Content/VFX/solar-eject.vfx");
            if (!loaded)
                return fail(loaded.error.toString());
            auto recipe = store.find(loaded.value);
            if (!recipe)
                return fail("recipe-not-found");
            PreparedVfx prepared;
            prepared.recipes.push_back(recipe);
            prepared.keys.push_back(loaded.value);
            replay.effects.adopt(std::move(prepared), 1);
            for (unsigned int i = 0; i < 4; ++i)
            {
                GL_VFX::EffectDesc desc;
                desc.recipe = recipe;
                desc.key = loaded.value;
                desc.seed = kEffectSeeds[i];
                desc.startTick = 0;
                desc.emitterKey = "pressure-effect-" + std::to_string(i);
                const auto spawned = replay.effects.spawn(desc);
                if (!spawned)
                    return fail(spawned.error.toString());
                replay.effectIds.push_back(spawned.value);
            }
            return true;
        }

        bool stepEffects(ReplayState& replay, unsigned int frameId)
        {
            using namespace GL_VFX;
            const Tick tick = static_cast<Tick>(frameId - 1u);
            const double t = static_cast<double>(tick) / 60.0;
            constexpr double radius = 1.5;
            constexpr double angularSpeed = 0.8;
            std::vector<SourceFrame> sources;
            sources.reserve(4);
            for (unsigned int i = 0; i < replay.effectIds.size(); ++i)
            {
                const double theta = angularSpeed * t + static_cast<double>(i);
                SourceFrame source;
                source.id = replay.effectIds[i];
                source.emitterKey = "pressure-effect-" + std::to_string(i);
                source.sample.tick = tick;
                source.sample.worldPosition = {
                    (i % 2 ? 10.0 : -10.0) + radius * std::cos(theta),
                    (i / 2 ? 8.0 : -8.0) + radius * std::sin(theta), 8.0 };
                source.sample.velocity = { -radius * angularSpeed * std::sin(theta),
                    radius * angularSpeed * std::cos(theta), 0.0 };
                source.sample.arcLength = radius * angularSpeed * t;
                source.sample.segmentId = 1;
                sources.push_back(std::move(source));
            }
            const auto stepped = replay.effects.step(tick, sources);
            if (!stepped)
                return fail(stepped.error.toString());
            return true;
        }

        bool stepDrag(ReplayState& replay, unsigned int frameId)
        {
            const auto period = (frameId - 1u) / kDragPeriod;
            const auto step = (frameId - 1u) % kDragPeriod;
            auto& node = replay.nodes[55]; // visible central mesh, stable object 56
            if (step == 0)
            {
                const auto begun = replay.gesture->begin(*node.component);
                if (!begun.ok)
                    return fail("drag-begin-" + begun.reason);
                replay.action = "drag-begin";
            }
            else
                replay.action = "drag-update";
            const float phase = static_cast<float>(step + 1u) / static_cast<float>(kDragPeriod);
            const float offset = 0.4f * (period % 2u == 0u ? phase : 1.0f - phase);
            const auto updated = replay.gesture->update(
                {node.base.location.x + offset, node.base.location.y, node.base.location.z});
            if (!updated.ok)
                return fail("drag-update-" + updated.reason);
            if (step + 1u == kDragPeriod)
            {
                const auto ended = replay.gesture->end();
                if (!ended.ok)
                    return fail("drag-end-" + ended.reason);
                replay.editor->markCommandEditDirty();
                ++replay.committedDrags;
                replay.action = "drag-end";
            }
            replay.poseDigest = kDigestInitial;
            hashTransform(replay.poseDigest, node.component->getRelativeTransform());
            return true;
        }
    }

    // Reproduce the effective workload of pre-fix archives without changing
    // the scene loader. Only the synthetic editor/pressure fixtures use this.
    static bool fixtureCastsShadows()
    {
        char flag[4]{};
        size_t size{};
        return getenv_s(&size, flag, sizeof(flag), "DSH_TEST_FIXTURE_CAST_SHADOW") == 0
            && size == 2 && flag[0] == '1';
    }

    bool RuntimeFrameBaselineReplay::writeFixture(const std::string& fixture,
        const std::string& path)
    {
        const bool pressure = fixture == "pressure";
        if (!pressure && fixture != "editor")
            return fail("unknown-fixture");
        if (std::filesystem::exists(path))
            return fail("fixture-already-exists");
        std::error_code ec;
        const auto parent = std::filesystem::path(path).parent_path();
        if (!parent.empty()) std::filesystem::create_directories(parent, ec);
        if (ec) return fail("fixture-directory-" + ec.message());

        SceneAsset scene;
        scene.id = "frame-baseline-" + fixture;
        const bool castShadow = fixtureCastsShadows();
        scene.name = pressure ? "Frame Pressure 4096" : "Frame Editor 128";
        SceneSettings settings;
        settings.background = "none";
        settings.ambientColor = { 0.35f, 0.35f, 0.35f };
        settings.writeTo(scene.settings);
        scene.geometries.push_back({1, GeometrySource::box(0.76f, 0.76f, 0.76f)});
        SceneAssetMaterial material;
        material.id = 1;
        material.className = "PBR";
        material.name = "Frame baseline rough material";
        material.parameters.setVec3("albedo", {0.38f, 0.60f, 0.81f});
        material.parameters.setFloat("metallic", 0.0f);
        material.parameters.setFloat("roughness", 0.8f);
        material.parameters.setBool("useIbl", false);
        scene.materials.push_back(std::move(material));
        const int count = pressure ? kPressureNodes : kEditorNodes;
        scene.objects.reserve(count);
        for (int i = 0; i < count; ++i)
        {
            SceneAssetObject node;
            node.id = i + 1;
            node.className = "Mesh";
            node.name = "Frame mesh " + std::to_string(node.id);
            node.geometry = 1;
            node.material = 1;
            node.castShadow = castShadow;
            node.position = basePosition(i, pressure);
            scene.objects.push_back(std::move(node));
        }
        std::string error;
        return scene.write(path, &error) || fail(error);
    }

    bool RuntimeFrameBaselineReplay::prepare(GLframework::AppRuntimeContext& context,
        const std::string& fixture, RuntimeEditorLifecycleState* editorState)
    {
        reset();
        if (fixture == "solar" || fixture == "solar-follow")
            return true;
        if (fixture != "editor" && fixture != "pressure")
            return fail("unknown-fixture");
        const bool pressure = fixture == "pressure";
        auto candidate = std::make_unique<ReplayState>();
        candidate->pressure = pressure;
        candidate->editor = editorState;
        const auto* world = context.engineAttachments.engineWorld;
        const auto* level = world ? world->getPersistentLevel() : nullptr;
        const auto& scene = context.renderResources.sceneOffScreen();
        const std::size_t count = pressure ? kPressureNodes : kEditorNodes;
        if (!level || !scene || level->getActors().size() != count ||
            scene->getChildren().size() != count)
            return fail("world-or-render-node-count");

        // Build a stable ID-indexed table once. No render object address is
        // part of the evidence: it must reproduce across independent runs.
        candidate->nodes.resize(count);
        const bool castShadow = fixtureCastsShadows();
        std::vector<MeshComponent*> ordered;
        ordered.reserve(count);
        for (const auto& actor : level->getActors())
        {
            auto* mesh = actor ? dynamic_cast<MeshComponent*>(actor->getRootComponent()) : nullptr;
            if (!mesh || !mesh->getMesh())
                return fail("non-drawable-node");
            if (mesh->getMesh()->getCastShadow() != castShadow)
                return fail("mesh-cast-shadow");
            if (!ordered.empty() && mesh->getMesh()->getGeometry() != ordered.front()->getMesh()->getGeometry())
                return fail("duplicate-fixture-geometry");
            ordered.push_back(mesh);
        }
        // SceneAssetWorldBuilder retains the document rows in spawn order.
        // Check the assumption rather than silently indexing an unrelated node.
        for (std::size_t i = 0; i < count; ++i)
        {
            auto* mesh = ordered[i];
            if (mesh->getPersistentId() != defaultSceneAssetRootPersistentId(
                "object", static_cast<int>(i + 1)))
                return fail("stable-id-order");
            candidate->nodes[i] = {mesh, mesh->getRelativeTransform()};
            hashInteger(candidate->identityDigest, static_cast<std::uint32_t>(i + 1));
        }
        if (!setPose(context, pressure)) return false;
        if (pressure)
        {
            if (!prepareEffects(*candidate)) return false;
        }
        else
        {
            if (!editorState) return fail("editor-state-missing");
            candidate->gesture = std::make_unique<RelativeTransformGesture>(
                editorState->editCommands(), GL_EDITOR::RelativeTransformField::Location);
        }
        const std::filesystem::path path("out/frame-baseline-replay.csv");
        if (std::filesystem::exists(path)) return fail("replay-evidence-already-exists");
        candidate->csv.open(path, std::ios::binary | std::ios::trunc);
        if (!candidate->csv) return fail("replay-evidence-open");
        candidate->csv.imbue(std::locale::classic());
        candidate->csv << "frameId,tick,nodes,animated,stableIdFirst,stableIdLast,stableIdDigest,"
            "poseDigest,action,dragCommits,dragTargetId,dragX,dragY,dragZ,cameraX,cameraY,cameraZ,"
            "cameraFov,cameraAspect,opaqueDraws,cameraRejected,visibleEffects,activeEffects,vfxDraws,vfxSeeds\n";
        for (const auto& node : candidate->nodes)
            hashTransform(candidate->poseDigest, node.base);
        state = std::move(candidate);
        std::cout << "FrameFixture castShadow=" << int(castShadow) << " meshes=" << count << '\n';
        std::cout << "FrameReplay fixture=" << fixture << " nodes=" << count
            << " animated=" << (pressure ? kMotionNodes : 1)
            << " stableIds=1-" << count << " digest=" << state->identityDigest
            << " effects=" << (pressure ? 4 : 0) << '\n';
        return true;
    }

    bool RuntimeFrameBaselineReplay::active() { return state != nullptr; }

    bool RuntimeFrameBaselineReplay::advance(GLframework::AppRuntimeContext& context,
        unsigned int frameId, bool pipelined)
    {
        if (!state) return true;
        auto& replay = *state;
        if (frameId != replay.frame + 1u ||
            (!pipelined && replay.reportedFrame != replay.frame) || !setPose(context, replay.pressure))
            return fail("replay-sequence");
        if (replay.pressure)
        {
            replay.action = "animate";
            replay.poseDigest = kDigestInitial;
            for (int i = 0; i < kMotionNodes; ++i)
            {
                auto& node = replay.nodes[static_cast<std::size_t>(i)];
                auto next = node.base;
                next.rotation.z = static_cast<float>((frameId + i * 11u) % 360u);
                if (!GL_EDITOR::applySceneComponentRelativeTransform(*node.component, next))
                    return fail("animated-transform");
                hashTransform(replay.poseDigest, node.component->getRelativeTransform());
            }
            if (!stepEffects(replay, frameId))
                return false;
        }
        else if (!stepDrag(replay, frameId))
            return false;
        if (frameId > replay.reportedFrame + 2u) return fail("replay-overflow");
        auto& sample = replay.samples[frameId % 2];
        sample = { frameId, replay.committedDrags, replay.action, replay.poseDigest };
        if (!replay.pressure)
            sample.location = replay.nodes[55].component->getRelativeTransform().location;
        replay.frame = frameId;
        return true;
    }

    const FrameExtras* RuntimeFrameBaselineReplay::extras(std::uint64_t renderFrameId)
    {
        if (!state || !state->pressure) return nullptr;
        state->frozen = state->effects.freeze(renderFrameId);
        return &state->frozen;
    }

    bool RuntimeFrameBaselineReplay::report(GLframework::AppRuntimeContext& context,
        unsigned int frameId)
    {
        if (!state) return true;
        auto& replay = *state;
        const auto& sample = replay.samples[frameId % 2];
        if (frameId != sample.frame || frameId != replay.reportedFrame + 1u)
            return fail("replay-report-sequence");
        const auto& renderer = context.renderResources.renderer();
        if (!renderer) return fail("renderer-missing");
        const auto& stats = renderer->getLastFrameStats();
        const auto* camera = dynamic_cast<const PerspectiveCamera*>(context.cameraLights.camera);
        if (!camera) return fail("report-camera-missing");
        const auto opaque = stats.pbrSceneDrawCalls - stats.pbrTransparentDrawCalls;
        if (opaque != static_cast<int>(replay.nodes.size()) || stats.cameraBoundsRejected != 0)
            return fail("drawable-count expected=" + std::to_string(replay.nodes.size())
                + " actual=" + std::to_string(opaque)
                + " rejected=" + std::to_string(stats.cameraBoundsRejected));
        if (replay.pressure &&
            (!stats.vfxExecuted || stats.vfxVisibleEffects != 4 || stats.vfxActiveEffects != 4
                || stats.vfxDrawCalls <= 0))
            return fail("pressure-vfx-count visible=" + std::to_string(stats.vfxVisibleEffects)
                + " active=" + std::to_string(stats.vfxActiveEffects));
        if (!replay.pressure && stats.vfxActiveEffects)
            return fail("unexpected-editor-vfx");
        replay.csv << frameId << ',' << frameId - 1u << ',' << replay.nodes.size() << ','
            << (replay.pressure ? kMotionNodes : 1) << ",1," << replay.nodes.size() << ','
            << replay.identityDigest << ',' << sample.digest << ',' << sample.action << ','
            << sample.drags << ',';
        if (replay.pressure)
            replay.csv << ",,,,";
        else
        {
            const auto& picked = sample.location;
            replay.csv << "56," << picked.x << ',' << picked.y << ',' << picked.z << ',';
        }
        replay.csv << camera->mPosition.x << ',' << camera->mPosition.y << ',' << camera->mPosition.z << ','
            << camera->mFovy << ',' << camera->mAspect << ',' << opaque << ','
            << stats.cameraBoundsRejected << ',' << stats.vfxVisibleEffects << ','
            << stats.vfxActiveEffects << ',' << stats.vfxDrawCalls << ','
            << (replay.pressure ? "1297|1314|1331|1348" : "") << '\n';
        if (!replay.csv) return fail("replay-evidence-write");
        replay.reportedFrame = frameId;
        return true;
    }

    void RuntimeFrameBaselineReplay::reset()
    {
        if (!state) return;
        if (state->gesture && state->gesture->isActive())
        {
            // A short diagnostic run may finish before a drag commits.
            // Cancel preview only after the last rendered sample.
            if (!state->gesture->cancel().ok)
                fail("drag-cancel-on-stop");
        }
        state->csv.flush();
        if (!state->csv) fail("replay-evidence-flush");
        state->csv.close();
        if (!state->csv) fail("replay-evidence-close");
        std::cout << "FrameReplay complete=" << state->reportedFrame
            << " drags=" << state->committedDrags << '\n';
        state->effects.shutdown();
        state.reset();
    }
}
