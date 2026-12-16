// World-authority plan, SESSION track (W6).
// Requirements: world-authority/docs/06-verification.md V09 / V12 session
// parts; ADR-W06; 02-design.md §9.
//
// Runs inside reportWorldAuthority (anonymous namespace of
// RuntimeSceneGeometrySourceVerification.cpp) and reuses the helpers that are
// already visible there (reportLine / yesNo / GL_RUNTIME / GL_EDITOR).
//
// Contract: print exactly one "World authority session stats: ..." line whose
// last field is ", passed=yes" or ", passed=no", return that boolean and call
// GL_RUNTIME::RuntimeVerificationOutcome::markFailed() when false.
//
// Coverage (W6):
//   1. prepare -> edit the old session -> commit is rejected as StaleCommit
//      and the live World / render Scene / registry / generation stay intact;
//   2. strict projection rejection happens in prepare (zone A): a bad camera
//      row keeps the old World, camera, lights and generation;
//   3. a fresh commit swaps exactly once, applies the camera/light projection
//      after the swap, advances the generation by one and ends the old world;
//   4. a repeated commit is rejected as StaleCommit and never re-runs the
//      lifecycle; abort is idempotent;
//   5. a throwing post-commit callback yields CommittedWithWarning +
//      quarantineRequired without rolling the swap back;
//   6. input quarantine drops pointer/wheel input; a generation swap cancels
//      pending clicks and camera drags and swallows their release.

bool reportWASession(GLframework::AppRuntimeContext& context)
{
	using GLengine::Serialization::GeometrySource;
	using GLengine::Serialization::SceneAsset;
	using GLengine::Serialization::SceneAssetCamera;
	using GLengine::Serialization::SceneAssetGeometry;
	using GLengine::Serialization::SceneAssetLight;
	using GLengine::Serialization::SceneAssetMaterial;
	using GLengine::Serialization::SceneAssetObject;
	using GL_RUNTIME::LoadPolicy;
	using GL_RUNTIME::ReloadTransaction;
	using GL_RUNTIME::SceneSessionStamp;

	std::vector<std::string> failures{};
	int checksPassed = 0;
	const auto check = [&failures, &checksPassed](bool condition, const std::string& what) -> bool
	{
		if (condition) { ++checksPassed; } else { failures.push_back(what); }
		return condition;
	};

	GLengine::Engine* engine = context.engineAttachments.engine;
	Camera* liveCamera = context.cameraLights.camera;
	if (engine == nullptr || liveCamera == nullptr)
	{
		reportLine("World authority session stats: engine=" + yesNo(engine != nullptr)
			+ ", camera=" + yesNo(liveCamera != nullptr) + ", passed=no, error=engine-or-camera-missing");
		GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		return false;
	}

	// A small strict-clean document: one sphere mesh, one point light, one
	// camera row. Every field that the W6 projection plan reads is set.
	auto makeSessionDocument = [](const char* id, const char* lightName, const char* cameraName,
		float lightIntensity, float cameraX, float cameraFov)
	{
		SceneAsset document{};
		document.id = id;
		document.name = "Session Probe";
		document.generator = "wa-session-verification";
		document.generatorVersion = "1";

		SceneAssetGeometry geometry{};
		geometry.id = 1;
		geometry.source = GeometrySource::sphere(0.5f, 8, 12);
		document.geometries.push_back(geometry);

		SceneAssetMaterial material{};
		material.id = 1;
		material.className = "PBR";
		material.name = "Session Probe Material";
		material.parameters.setFloat("roughness", 0.4f);
		document.materials.push_back(material);

		SceneAssetObject object{};
		object.id = 1;
		object.className = "Mesh";
		object.name = "Session Probe Mesh";
		object.geometry = 1;
		object.material = 1;
		document.objects.push_back(object);

		SceneAssetLight light{};
		light.id = 1;
		light.className = "PointLight";
		light.name = lightName;
		light.position = { 0.0f, 1.0f, 0.0f };
		light.color = { 1.0f, 1.0f, 1.0f };
		light.intensity = lightIntensity;
		document.lights.push_back(light);

		SceneAssetCamera camera{};
		camera.id = 1;
		camera.className = "PerspectiveCamera";
		camera.name = cameraName;
		camera.position = { cameraX, 2.0f, 3.0f };
		camera.up = { 0.0f, 1.0f, 0.0f };
		camera.right = { 1.0f, 0.0f, 0.0f };
		camera.fov = cameraFov;
		camera.aspect = 16.0f / 9.0f;
		camera.nearClip = 0.1f;
		camera.farClip = 500.0f;
		document.cameras.push_back(camera);
		return document;
	};

	const SceneAsset docA = makeSessionDocument("wa-session-a", "Session Light A", "Session Camera A", 2.0f, 4.0f, 55.0f);
	const SceneAsset docB = makeSessionDocument("wa-session-b", "Session Light B", "Session Camera B", 1.0f, -1.0f, 40.0f);

	const auto perspective = [&]() -> PerspectiveCamera*
	{
		return dynamic_cast<PerspectiveCamera*>(liveCamera);
	};
	const glm::vec3 cameraBefore = liveCamera->mPosition;
	const float fovBefore = perspective() != nullptr ? perspective()->getFovy() : 0.0f;
	const GLengine::World* worldBefore = engine->activeWorld();
	const std::shared_ptr<GLframework::Scene> sceneBefore = context.renderResources.sceneOffScreen();
	const int assetsBefore = context.engineAttachments.assetSubsystem != nullptr
		? context.engineAttachments.assetSubsystem->getRegistry().count() : 0;
	const std::uint64_t generationBefore = GL_EDITOR::sharedDocumentGeneration();

	// --- 1) prepare, then the old session moves on: StaleCommit. -----------
	bool staleRejectedOk = false;
	bool stalePreservedOk = false;
	{
		std::uint64_t sessionRevision = 11;
		ReloadTransaction tx(context, LoadPolicy::EditorStrict);
		tx.setSessionStampProvider([&sessionRevision]()
		{
			return SceneSessionStamp{ GL_EDITOR::sharedDocumentGeneration(), sessionRevision, 0 };
		});
		const bool prepared = tx.prepare(docA, true);
		sessionRevision += 1; // an edit of the old document between prepare and commit
		const bool committed = tx.commit();
		const auto& stats = tx.stats();
		staleRejectedOk = prepared && !committed && !stats.committed && stats.staleRejected
			&& !stats.duplicateCommit && stats.error.find("StaleCommit") != std::string::npos;
		stalePreservedOk = engine->activeWorld() == worldBefore
			&& context.renderResources.sceneOffScreen() == sceneBefore
			&& GL_EDITOR::sharedDocumentGeneration() == generationBefore
			&& (context.engineAttachments.assetSubsystem == nullptr
				|| context.engineAttachments.assetSubsystem->getRegistry().count() == assetsBefore)
			&& liveCamera->mPosition == cameraBefore;
		tx.abort();
		tx.abort(); // idempotent, no side effects
		stalePreservedOk = stalePreservedOk && engine->activeWorld() == worldBefore;
	}
	check(staleRejectedOk, "prepare -> old session edited -> commit rejected as StaleCommit");
	check(stalePreservedOk, "StaleCommit keeps World, Scene, registry, camera and generation intact");
	check(engine->activeWorld() == worldBefore && GL_EDITOR::sharedDocumentGeneration() == generationBefore,
		"abort after StaleCommit is idempotent and leaves the live session untouched");

	// --- 2) strict projection rejection in zone A. -------------------------
	bool strictProjectionRejectedOk = false;
	bool strictProjectionPreservedOk = false;
	{
		SceneAsset badCamera = docA;
		badCamera.cameras.front().fov = 0.0f; // outside (0,180)
		ReloadTransaction tx(context, LoadPolicy::EditorStrict);
		const bool prepared = tx.prepare(badCamera, true);
		const auto& stats = tx.stats();
		strictProjectionRejectedOk = !prepared && !stats.prepared && stats.strictRejected
			&& stats.error.find("invalid camera projection") != std::string::npos;
		strictProjectionPreservedOk = engine->activeWorld() == worldBefore
			&& context.renderResources.sceneOffScreen() == sceneBefore
			&& GL_EDITOR::sharedDocumentGeneration() == generationBefore
			&& liveCamera->mPosition == cameraBefore
			&& (perspective() != nullptr ? perspective()->getFovy() : 0.0f) == fovBefore;
	}
	check(strictProjectionRejectedOk, "strict projection rejection fails in prepare (invalid camera fov)");
	check(strictProjectionPreservedOk, "rejected projection keeps the old World, camera, lights and generation");

	// --- 3) fresh commit: swap once, projection applied after the swap. ----
	bool commitOk = false;
	bool projectionOk = false;
	bool duplicateRejectedOk = false;
	bool duplicateNoLifecycleOk = false;
	{
		ReloadTransaction tx(context, LoadPolicy::EditorStrict);
		const bool prepared = tx.prepare(docA, true);
		const bool committed = tx.commit();
		const auto& stats = tx.stats();
		commitOk = prepared && committed && stats.committed && !stats.committedWithWarning
			&& !stats.quarantineRequired && stats.error.empty()
			&& stats.previousWorldEnded && stats.newWorldPlaying && stats.oldWorldReleased
			&& stats.generation == generationBefore + 1
			&& GL_EDITOR::sharedDocumentGeneration() == generationBefore + 1
			&& engine->activeWorld() != worldBefore
			&& context.engineAttachments.engineWorld == engine->activeWorld();
		projectionOk = stats.cameraPlanned && stats.cameraApplied && stats.lightsPlanned && stats.lightsApplied
			&& stats.activePointIds.size() == 1 && stats.activePointIds.front() == 1
			&& context.cameraLights.boundCameraId == 1
			&& nearlyEqual(liveCamera->mPosition.x, 4.0f)
			&& nearlyEqual(liveCamera->mPosition.y, 2.0f)
			&& nearlyEqual(liveCamera->mPosition.z, 3.0f)
			&& perspective() != nullptr && nearlyEqual(perspective()->getFovy(), 55.0f);
		GLengine::World* worldAfterCommit = engine->activeWorld();
		const std::uint64_t generationAfterCommit = GL_EDITOR::sharedDocumentGeneration();
		// 4) a repeated commit must not touch anything or re-run the lifecycle.
		const bool second = tx.commit();
		const auto& again = tx.stats();
		duplicateRejectedOk = !second && again.duplicateCommit && again.error.find("StaleCommit") != std::string::npos
			&& again.committed && again.committedWithWarning == false;
		duplicateNoLifecycleOk = engine->activeWorld() == worldAfterCommit
			&& GL_EDITOR::sharedDocumentGeneration() == generationAfterCommit
			&& liveCamera->mPosition == glm::vec3(4.0f, 2.0f, 3.0f);
	}
	check(commitOk, "fresh commit swaps exactly once, ends the old world and advances generation by one");
	check(projectionOk, "camera/light projection is applied after the swap (camera pose, fov, bound id, point lights)");
	check(duplicateRejectedOk, "repeated commit is rejected as StaleCommit (duplicateCommit)");
	check(duplicateNoLifecycleOk, "repeated commit does not re-run lifecycle nor change world/generation");

	// --- 5) reloadSceneFromDocument goes through the same plan (docB). ------
	bool reloadOk = false;
	bool reloadProjectionOk = false;
	{
		const std::uint64_t generationBeforeReload = GL_EDITOR::sharedDocumentGeneration();
		const GLengine::World* worldBeforeReload = engine->activeWorld();
		const GL_RUNTIME::SceneDocumentReloadStats reload =
			GL_RUNTIME::reloadSceneFromDocument(context, docB, true, LoadPolicy::EditorStrict);
		reloadOk = reload.ok && reload.generation == generationBeforeReload + 1
			&& reload.cameraPlanned && reload.cameraApplied && reload.lightsPlanned && reload.lightsApplied
			&& !reload.committedWithWarning && !reload.quarantineRequired
			&& engine->activeWorld() != worldBeforeReload;
		reloadProjectionOk = reload.activePointIds.size() == 1 && reload.activePointIds.front() == 1
			&& nearlyEqual(liveCamera->mPosition.x, -1.0f)
			&& nearlyEqual(liveCamera->mPosition.y, 2.0f)
			&& nearlyEqual(liveCamera->mPosition.z, 3.0f)
			&& perspective() != nullptr && nearlyEqual(perspective()->getFovy(), 40.0f);
	}
	check(reloadOk, "reloadSceneFromDocument commits through the transaction and advances generation once");
	check(reloadProjectionOk, "reloadSceneFromDocument applies camera and light projection exactly once");

	// --- 5b) throwing post-commit callback -> CommittedWithWarning + quarantine.
	bool warningOk = false;
	bool warningNoRollbackOk = false;
	{
		const std::uint64_t generationBeforeWarning = GL_EDITOR::sharedDocumentGeneration();
		const GLengine::World* worldBeforeWarning = engine->activeWorld();
		ReloadTransaction tx(context, LoadPolicy::EditorStrict);
		tx.setPostCommitCallback([]() { throw std::runtime_error("injected post-commit failure"); });
		const bool prepared = tx.prepare(docA, true);
		const bool committed = tx.commit();
		const auto& stats = tx.stats();
		warningOk = prepared && committed && stats.committed && stats.committedWithWarning
			&& stats.quarantineRequired
			&& stats.warning.find("post-commit callback failed: injected post-commit failure") != std::string::npos
			&& stats.generation == generationBeforeWarning + 1
			&& GL_EDITOR::sharedDocumentGeneration() == generationBeforeWarning + 1;
		warningNoRollbackOk = engine->activeWorld() != worldBeforeWarning
			&& context.engineAttachments.engineWorld == engine->activeWorld()
			&& stats.newWorldPlaying && stats.cameraApplied && stats.lightsApplied
			&& nearlyEqual(liveCamera->mPosition.x, 4.0f);
		const bool second = tx.commit();
		warningOk = warningOk && !second && tx.stats().duplicateCommit && tx.stats().committedWithWarning;
	}
	check(warningOk, "throwing post-commit callback yields CommittedWithWarning + quarantineRequired, commit stays consumed");
	check(warningNoRollbackOk, "post-commit warning keeps the swapped world and applied projection (no rollback)");

	// --- 6) input quarantine and generation swap cancel. -------------------
	bool quarantineDropsInputOk = false;
	bool quarantineClearsOk = false;
	{
		GL_EDITOR::EditorInputRouter router;
		router.setCaptureState(GL_EDITOR::EditorInputCaptureState{ false, true, true });
		GL_EDITOR::PickFrame frame{};
		frame.valid = true;
		frame.frameId = 1;
		frame.documentGeneration = 6;
		frame.contentWidth = 1280;
		frame.contentHeight = 720;
		frame.dpiScale = 1.0f;
		frame.contentRect = GL_EDITOR::EditorRect{ 0.0, 0.0, 1280.0, 720.0 };
		frame.contentKey = "session-probe";
		router.capturePickFrame(frame);

		// Baseline click works before quarantine.
		const auto down0 = router.onPointerDown(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
		const auto up0 = router.onPointerUp(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
		const bool baselineClick = router.clickCount() == 1 && up0.events.size() == 1
			&& up0.events.front().action == GL_EDITOR::EditorPointerAction::ClickCompleted;
		(void)down0;

		router.setInputQuarantined(true, "post-commit warning");
		const std::uint64_t clicksBefore = router.clickCount();
		const auto qDown = router.onPointerDown(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
		const auto qMove = router.onPointerMove(520.0, 400.0);
		const auto qUp = router.onPointerUp(GL_EDITOR::EditorPointerButton::Left, 520.0, 400.0, 0);
		const auto qWheel = router.onWheel();
		quarantineDropsInputOk = baselineClick && router.inputQuarantined()
			&& router.inputQuarantineReason() == "post-commit warning"
			&& router.clickCount() == clicksBefore
			&& router.state() == GL_EDITOR::EditorInputRouterState::Idle
			&& qDown.events.empty() && qMove.events.empty() && qUp.events.empty() && qWheel.events.empty()
			&& !qDown.forwardToCamera && !qMove.forwardToCamera && !qUp.forwardToCamera && !qWheel.forwardToCamera
			&& qDown.swallowed && qUp.swallowed && qWheel.swallowed
			&& router.quarantinedInputCount() == 4;

		router.clearInputQuarantine();
		const auto afterDown = router.onPointerDown(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
		const auto afterUp = router.onPointerUp(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
		quarantineClearsOk = !router.inputQuarantined() && router.inputQuarantineReason().empty()
			&& afterDown.events.size() == 1 && afterUp.events.size() == 1
			&& afterUp.events.front().action == GL_EDITOR::EditorPointerAction::ClickCompleted
			&& router.clickCount() == clicksBefore + 1
			&& router.quarantinedInputCount() == 4;
	}
	check(quarantineDropsInputOk, "input quarantine drops pointer/wheel input and counts it");
	check(quarantineClearsOk, "clearing the quarantine restores normal pointer routing");

	bool generationCancelOk = false;
	{
		GL_EDITOR::EditorInputRouter router;
		router.setCaptureState(GL_EDITOR::EditorInputCaptureState{ false, true, true });
		GL_EDITOR::PickFrame frame{};
		frame.valid = true;
		frame.frameId = 2;
		frame.documentGeneration = 100;
		frame.contentWidth = 1280;
		frame.contentHeight = 720;
		frame.dpiScale = 1.0f;
		frame.contentRect = GL_EDITOR::EditorRect{ 0.0, 0.0, 1280.0, 720.0 };
		frame.contentKey = "session-probe";
		router.capturePickFrame(frame);

		// Pending click is cancelled by a generation swap; the release is swallowed.
		const auto down1 = router.onPointerDown(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
		const bool pendingBefore = router.state() == GL_EDITOR::EditorInputRouterState::PendingClick;
		router.setDocumentGeneration(101);
		const bool pendingCancelled = router.state() == GL_EDITOR::EditorInputRouterState::Idle
			&& !router.pickFrame().valid && router.cancelCount() == 1;
		const auto up1 = router.onPointerUp(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
		const bool clickSwallowed = up1.swallowed && up1.events.empty() && router.clickCount() == 0;
		(void)down1;

		// Camera drag is cancelled by a later swap; its release is swallowed too.
		frame.documentGeneration = 101;
		router.capturePickFrame(frame);
		router.setDocumentGeneration(101);
		const auto down2 = router.onPointerDown(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
		const auto move2 = router.onPointerMove(520.0, 400.0);
		const bool dragBefore = router.state() == GL_EDITOR::EditorInputRouterState::CameraDrag;
		router.setDocumentGeneration(102);
		const bool dragCancelled = router.state() == GL_EDITOR::EditorInputRouterState::Idle
			&& router.cancelCount() == 2 && !router.pickFrame().valid;
		const auto up2 = router.onPointerUp(GL_EDITOR::EditorPointerButton::Left, 520.0, 400.0, 0);
		const bool dragSwallowed = up2.swallowed && up2.events.empty();
		(void)down2;
		(void)move2;

		generationCancelOk = pendingBefore && pendingCancelled && clickSwallowed
			&& dragBefore && dragCancelled && dragSwallowed && router.dragStartCount() == 1;
	}
	check(generationCancelOk, "generation swap cancels pending click and camera drag, invalidates pick frame and swallows release");

	const bool passed = failures.empty();
	for (const std::string& failure : failures)
	{
		reportLine("World authority session failure: " + failure);
	}
	const int checksTotal = checksPassed + static_cast<int>(failures.size());
	reportLine(std::string("World authority session stats: reload=") + yesNo(commitOk && reloadOk)
		+ ", staleCommit=" + yesNo(staleRejectedOk && stalePreservedOk)
		+ ", strictProjectionRejected=" + yesNo(strictProjectionRejectedOk && strictProjectionPreservedOk)
		+ ", projectionApplied=" + yesNo(projectionOk && reloadProjectionOk)
		+ ", duplicateCommit=" + yesNo(duplicateRejectedOk && duplicateNoLifecycleOk)
		+ ", warning=" + yesNo(warningOk && warningNoRollbackOk)
		+ ", quarantine=" + yesNo(quarantineDropsInputOk && quarantineClearsOk)
		+ ", generationCancel=" + yesNo(generationCancelOk)
		+ ", checks=" + std::to_string(checksPassed) + "/" + std::to_string(checksTotal)
		+ ", passed=" + yesNo(passed));
	if (!passed)
	{
		GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
	}
	return passed;
}
