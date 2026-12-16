// World-authority plan, V15 PERFORMANCE track (idle frames; ISS-W14).
//
// Requirement (docs/06-verification.md V15 / 09-write-path-audit.md 5.6):
// after stabilisation observe 300 consecutive unedited static frames: the
// number of full-tree rebuilds / full exports caused by the World-authority
// changes must be 0, and the per-frame traversal / allocation counters must be
// reported.
//
// This probe runs inside reportWAPerf (anonymous namespace of
// RuntimeSceneGeometrySourceVerification.cpp); reportLine / yesNo / GL_EDITOR /
// GLengine / GL_SCENE / GL_RUNTIME are available. It is observation only: the
// production counters it reads (WorldSceneBuilder stage/publish counters,
// EditorDocument full-export counter, RuntimeFrameDisplayRecorder traversal
// counters) never change behaviour.
//
// Scope, stated honestly in the output: the "idle frame" measured here is the
// per-frame production observation path - RuntimeFrameDisplayRecorder::record()
// (exactly the call made by RuntimeFrameRunner::run every frame) over the
// render Scene published from the committed World. The rendered draw itself is
// not repeated 300 times in this headless mode; no draw/rebuild work exists
// outside that per-frame walk in this loop.
//
// Contract: print exactly one "World authority perf stats: ..." line whose last
// field is ", passed=yes" or ", passed=no", return that boolean and call
// GL_RUNTIME::RuntimeVerificationOutcome::markFailed() when false.

bool reportWAPerf(GLframework::AppRuntimeContext& context)
{
	using namespace GLengine::Serialization;
	using GL_EDITOR::EditCommandStack;
	using GL_EDITOR::EditorDocument;

	// ------------------------------------------------------------------
	// 1. Fixture: a shallow hierarchy of 128 Mesh objects in one in-memory
	//    document (1 root mesh + 96 children + 31 independent roots). Every
	//    object renders, so the published render Scene has exactly 128 nodes.
	// ------------------------------------------------------------------
	constexpr int kIdleFrames = 300;
	constexpr std::size_t kFixtureObjects = 128;
	constexpr std::size_t kChildObjects = 96;

	SceneAsset perfAsset;
	perfAsset.id = "wa-perf-idle";
	SceneSettings perfSettings;
	perfSettings.writeTo(perfAsset.settings);

	SceneAssetGeometry perfGeometry;
	perfGeometry.id = 1;
	perfGeometry.source = GLengine::Serialization::GeometrySource::sphere(0.25f, 6, 8);
	perfAsset.geometries.push_back(perfGeometry);

	SceneAssetMaterial perfMaterial;
	perfMaterial.id = 1;
	perfMaterial.className = "PBR";
	perfMaterial.name = "WA Perf Material";
	perfMaterial.parameters.setVec3("albedo", GLengine::Vector3(0.70f, 0.70f, 0.70f));
	perfMaterial.parameters.setFloat("metallic", 0.0f);
	perfMaterial.parameters.setFloat("roughness", 0.80f);
	perfMaterial.parameters.setBool("useIbl", false);
	perfAsset.materials.push_back(perfMaterial);

	for (std::size_t index = 0; index < kFixtureObjects; ++index)
	{
		SceneAssetObject object;
		object.id = static_cast<int>(index + 1);
		object.className = "Mesh";
		object.geometry = 1;
		object.material = 1;
		if (index == 0)
		{
			object.name = "Perf Root";
			object.position = GLengine::Vector3(0.0f, 0.0f, 0.0f);
		}
		else if (index <= kChildObjects)
		{
			object.name = "Perf Child " + std::to_string(index);
			object.parent = 1;
			object.position = GLengine::Vector3(static_cast<float>(index) * 0.1f, 0.0f, 0.0f);
		}
		else
		{
			object.name = "Perf Free " + std::to_string(index);
			object.position = GLengine::Vector3(static_cast<float>(index) * 0.1f, 2.0f, -2.0f);
		}
		perfAsset.objects.push_back(object);
	}

	// ------------------------------------------------------------------
	// 2. World + render Scene through the production single projection.
	// ------------------------------------------------------------------
	SceneAssetBuildContext buildContext;
	buildContext.renderer = context.renderResources.renderer().get();
	buildContext.loadPolicy = LoadPolicy::VerificationCompat;
	SceneAssetBuildStats buildStats{};
	std::string buildError;
	GLengine::World perfWorld("WA Perf Idle World");
	const bool worldBuilt = SceneAssetWorldBuilder::build(perfAsset, perfWorld, buildContext, &buildStats, &buildError);

	const std::shared_ptr<GLframework::Scene> perfScene = std::make_shared<GLframework::Scene>();
	GL_SCENE::WorldSceneBuildStats sceneStats{};
	bool sceneBuilt = false;
	if (worldBuilt)
	{
		sceneBuilt = GL_SCENE::WorldSceneBuilder::build(perfWorld, perfScene).sceneObjects == kFixtureObjects;
	}

	const auto countSceneNodes = [](const std::shared_ptr<GLframework::Scene>& root) -> std::size_t
	{
		if (!root)
		{
			return 0;
		}
		std::size_t count = 0;
		const std::vector<std::shared_ptr<GLframework::Object>> roots = root->getChildren();
		std::vector<std::shared_ptr<GLframework::Object>> pending(roots.begin(), roots.end());
		while (!pending.empty())
		{
			const std::shared_ptr<GLframework::Object> node = pending.back();
			pending.pop_back();
			if (!node)
			{
				continue;
			}
			++count;
			const std::vector<std::shared_ptr<GLframework::Object>> children = node->getChildren();
			pending.insert(pending.end(), children.begin(), children.end());
		}
		return count;
	};
	const std::size_t expectedNodes = countSceneNodes(perfScene);

	if (!worldBuilt || !sceneBuilt || expectedNodes != kFixtureObjects
		|| buildStats.actorsCreated != kFixtureObjects)
	{
		reportLine("World authority perf stats: idleFrames=0, sceneNodes=" + std::to_string(expectedNodes)
			+ ", fixtureBuilt=" + yesNo(worldBuilt) + ", sceneBuilt=" + yesNo(sceneBuilt)
			+ ", actorsCreated=" + std::to_string(buildStats.actorsCreated)
			+ ", buildError=" + (buildError.empty() ? std::string("none") : buildError)
			+ ", passed=no");
		GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		return false;
	}

	// ------------------------------------------------------------------
	// 3. A real editor document bound to the same world through the
	//    committed-state provider (the production session shape). Idle frames
	//    must not export it; one explicit snapshot() must.
	// ------------------------------------------------------------------
	GL_EDITOR::EditCommandStack perfStack{};
	EditorDocument perfDocument(nullptr, &perfStack);
	const EditorDocument::CommittedStateProvider committedState = [](SceneAsset& candidate, std::string* stateError) -> bool
	{
		(void)candidate;
		if (stateError != nullptr)
		{
			stateError->clear();
		}
		return true;
	};
	perfDocument.newDocument("WA Perf Idle Document");
	perfDocument.sceneAsset() = perfAsset;
	perfDocument.setCommittedStateProvider(committedState);
	perfDocument.resetFullExportCount();

	// ------------------------------------------------------------------
	// 4. Install the fixture Scene as the displayed scene, restart the
	//    observation counters, and run 300 unedited static frames through the
	//    exact per-frame recorder call the production runner makes.
	// ------------------------------------------------------------------
	const std::shared_ptr<GLframework::Scene> previousScene = context.renderResources.sceneOffScreen();
	context.renderResources.sceneOffScreen() = perfScene;
	GL_RUNTIME::RuntimeFrameDisplayRecorder::reset();
	GL_RUNTIME::RuntimeFrameDisplayRecorder::resetTraversalStats();
	GL_SCENE::resetWorldProjectionCounters();

	const std::uint64_t versionStart = GL_SCENE::worldProjectionVersion();
	const std::uint64_t stageStart = GL_SCENE::worldProjectionStageCount();
	const std::uint64_t publishStart = GL_SCENE::worldProjectionPublishCount();

	GL_RUNTIME::RuntimeFrameDisplaySnapshot firstSnapshot{};
	GL_RUNTIME::RuntimeFrameDisplaySnapshot lastSnapshot{};
	for (int frame = 0; frame < kIdleFrames; ++frame)
	{
		GL_RUNTIME::RuntimeFrameDisplayRecorder::record(context, 1280, 720);
		const GL_RUNTIME::RuntimeFrameDisplaySnapshot current = GL_RUNTIME::RuntimeFrameDisplayRecorder::snapshot();
		if (frame == 0)
		{
			firstSnapshot = current;
		}
		lastSnapshot = current;
	}
	const GL_RUNTIME::RuntimeFrameDisplayRecorder::TraversalStats traversal = GL_RUNTIME::RuntimeFrameDisplayRecorder::traversalStats();
	const std::uint64_t idleStageDelta = GL_SCENE::worldProjectionStageCount() - stageStart;
	const std::uint64_t idlePublishDelta = GL_SCENE::worldProjectionPublishCount() - publishStart;
	const std::uint64_t idleVersionDelta = GL_SCENE::worldProjectionVersion() - versionStart;
	const std::uint64_t fullExportsAfterIdle = perfDocument.fullExportCount();

	// ------------------------------------------------------------------
	// 5. Positive controls: the counters are live, not stuck at zero.
	//    One explicit projection of a fresh two-object World and one explicit
	//    document export must each move their counters by exactly one. (The
	//    measured World cannot be published a second time: its render objects
	//    are already attached to the measured Scene - that is the invariant
	//    that keeps idle frames from republishing.)
	// ------------------------------------------------------------------
	SceneAsset controlAsset;
	controlAsset.id = "wa-perf-control";
	SceneSettings controlSettings;
	controlSettings.writeTo(controlAsset.settings);
	controlAsset.geometries.push_back(perfGeometry);
	controlAsset.materials.push_back(perfMaterial);
	for (int controlIndex = 0; controlIndex < 2; ++controlIndex)
	{
		SceneAssetObject object;
		object.id = controlIndex + 1;
		object.className = "Mesh";
		object.name = "Perf Control " + std::to_string(controlIndex);
		object.geometry = 1;
		object.material = 1;
		object.position = GLengine::Vector3(static_cast<float>(controlIndex) * 3.0f, 0.0f, 0.0f);
		controlAsset.objects.push_back(object);
	}
	GLengine::World controlWorld("WA Perf Control World");
	SceneAssetBuildStats controlBuildStats{};
	std::string controlBuildError;
	const bool controlWorldBuilt = SceneAssetWorldBuilder::build(
		controlAsset, controlWorld, buildContext, &controlBuildStats, &controlBuildError);
	const std::shared_ptr<GLframework::Scene> rebuildScene = std::make_shared<GLframework::Scene>();
	const GL_SCENE::WorldSceneBuildStats rebuildSceneStats = controlWorldBuilt
		? GL_SCENE::WorldSceneBuilder::build(controlWorld, rebuildScene)
		: GL_SCENE::WorldSceneBuildStats{};
	const std::uint64_t rebuildStageDelta = GL_SCENE::worldProjectionStageCount() - stageStart - idleStageDelta;
	const std::uint64_t rebuildPublishDelta = GL_SCENE::worldProjectionPublishCount() - publishStart - idlePublishDelta;
	const std::uint64_t rebuildVersionDelta = GL_SCENE::worldProjectionVersion() - versionStart - idleVersionDelta;

	const SceneAsset exportedSnapshot = perfDocument.snapshot();
	const std::uint64_t fullExportsAfterSnapshot = perfDocument.fullExportCount();

	// Restore the pre-probe display state before asserting anything further.
	context.renderResources.sceneOffScreen() = previousScene;
	GL_RUNTIME::RuntimeFrameDisplayRecorder::reset();
	perfDocument.clearCommittedStateProvider();

	// ------------------------------------------------------------------
	// 6. Assertions and the single stats line.
	// ------------------------------------------------------------------
	const std::uint64_t frames = traversal.recordedFrames;
	const std::uint64_t perFrameNodes = static_cast<std::uint64_t>(expectedNodes);
	const bool framesOk = frames == static_cast<std::uint64_t>(kIdleFrames);
	const bool nodesPerFrameOk = traversal.lastFrameNodes == expectedNodes
		&& traversal.visitedNodes == frames * perFrameNodes
		&& lastSnapshot.sceneNodeCount == expectedNodes;
	const bool childCopiesPerFrameOk = traversal.lastFrameChildListCopies == perFrameNodes + 1
		&& traversal.childListCopies == frames * (perFrameNodes + 1);
	const bool noRebuildDuringIdleOk = idleStageDelta == 0 && idlePublishDelta == 0 && idleVersionDelta == 0;
	const bool noExportDuringIdleOk = fullExportsAfterIdle == 0;
	const bool sceneStableDuringIdleOk = firstSnapshot.valid && lastSnapshot.valid
		&& firstSnapshot.sceneNodeCount == expectedNodes
		&& firstSnapshot.matrixChecksum == lastSnapshot.matrixChecksum
		&& lastSnapshot.frameId == firstSnapshot.frameId + static_cast<std::uint64_t>(kIdleFrames - 1);
	const bool rebuildCounterLiveOk = controlWorldBuilt && controlBuildStats.actorsCreated == 2
		&& rebuildSceneStats.sceneObjects == 2
		&& rebuildStageDelta == 1 && rebuildPublishDelta == 1 && rebuildVersionDelta == 1;
	const bool exportCounterLiveOk = exportedSnapshot.objects.size() == kFixtureObjects
		&& fullExportsAfterSnapshot == fullExportsAfterIdle + 1;

	const bool passed = framesOk && nodesPerFrameOk && childCopiesPerFrameOk && noRebuildDuringIdleOk
		&& noExportDuringIdleOk && sceneStableDuringIdleOk && rebuildCounterLiveOk && exportCounterLiveOk;

	const double meanRecordUs = frames > 0 ? traversal.totalRecordUs / static_cast<double>(frames) : 0.0;
	const std::string rebuildError = controlWorldBuilt
		? (rebuildSceneStats.sceneObjects == 2 ? std::string("none") : std::string("sceneObjects-mismatch"))
		: (controlBuildError.empty() ? std::string("control-world-build-failed") : controlBuildError);

	reportLine(std::string("World authority perf stats: idleFrames=") + std::to_string(frames)
		+ ", sceneNodes=" + std::to_string(expectedNodes)
		+ ", visitedNodes=" + std::to_string(traversal.visitedNodes)
		+ ", childListCopies=" + std::to_string(traversal.childListCopies)
		+ ", idleStageDelta=" + std::to_string(idleStageDelta)
		+ ", idlePublishDelta=" + std::to_string(idlePublishDelta)
		+ ", idleVersionDelta=" + std::to_string(idleVersionDelta)
		+ ", idleFullExports=" + std::to_string(fullExportsAfterIdle)
		+ ", recordUsTotal=" + std::to_string(traversal.totalRecordUs)
		+ ", recordUsMean=" + std::to_string(meanRecordUs)
		+ ", recordUsLast=" + std::to_string(traversal.lastRecordUs)
		+ ", rebuildStageDelta=" + std::to_string(rebuildStageDelta)
		+ ", rebuildPublishDelta=" + std::to_string(rebuildPublishDelta)
		+ ", rebuildVersionDelta=" + std::to_string(rebuildVersionDelta)
		+ ", rebuildSceneObjects=" + std::to_string(rebuildSceneStats.sceneObjects)
		+ ", postSnapshotFullExports=" + std::to_string(fullExportsAfterSnapshot)
		+ ", framesOk=" + yesNo(framesOk)
		+ ", nodesPerFrameOk=" + yesNo(nodesPerFrameOk)
		+ ", childCopiesPerFrameOk=" + yesNo(childCopiesPerFrameOk)
		+ ", noRebuildDuringIdle=" + yesNo(noRebuildDuringIdleOk)
		+ ", noExportDuringIdle=" + yesNo(noExportDuringIdleOk)
		+ ", sceneStableDuringIdle=" + yesNo(sceneStableDuringIdleOk)
		+ ", rebuildCounterLive=" + yesNo(rebuildCounterLiveOk)
		+ ", exportCounterLive=" + yesNo(exportCounterLiveOk)
		+ ", rebuildCheck=" + rebuildError
		+ ", passed=" + yesNo(passed));
	if (!passed)
	{
		GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
	}
	return passed;
}
