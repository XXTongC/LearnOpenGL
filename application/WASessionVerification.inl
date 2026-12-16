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

	// --- 7) A02: the document session (rows + both edit histories) switches to
	//        the new candidate before the World is adopted. Observed from the
	//        real file-menu chain (performOpenDocument -> open -> replace ->
	//        adopt hook -> reloadEditorSceneFromDocument) during endPlay and
	//        beginPlay: document, histories, selection generation and the
	//        replacement World are all the new ones. A session edit between
	//        prepare and commit is rejected as StaleCommit and the previous
	//        document, histories, World and generation are restored verbatim.
	//        A warning receipt's quarantine gates editor input and save until
	//        the next clean open/commit. -----------------------------------
	bool a02OrderOk = false;
	bool a02StaleRollbackOk = false;
	bool a02SaveGateOk = false;
	bool a02EditGateOk = false;
	{
		std::error_code a02Code{};
		const std::string a02Dir = "out/wa_session_a02";
		std::filesystem::remove_all(a02Dir, a02Code);
		a02Code.clear();
		std::filesystem::create_directories(a02Dir, a02Code);

		const auto a02Write = [&makeSessionDocument](const char* id, const char* lightName, const char* cameraName,
			float lightIntensity, float cameraX, float cameraFov, const std::string& path) -> bool
		{
			SceneAsset document = makeSessionDocument(id, lightName, cameraName, lightIntensity, cameraX, cameraFov);
			document.schema = "engine.scene";
			document.version = SceneAsset::kVersion;
			std::string writeError{};
			return document.write(path, &writeError);
		};
		const std::string a02PathA = a02Dir + "/a02_a.scene";
		const std::string a02PathB = a02Dir + "/a02_b.scene";
		const std::string a02PathC = a02Dir + "/a02_c.scene";
		const std::string a02PathSaved = a02Dir + "/a02_saved.scene";
		const std::string a02PathAfterWarning = a02Dir + "/a02_after_warning.scene";
		const bool a02FilesOk = a02Write("wa-session-a02-a", "A02 Light A", "A02 Camera A", 3.0f, 6.0f, 50.0f, a02PathA)
			&& a02Write("wa-session-a02-b", "A02 Light B", "A02 Camera B", 1.25f, -2.5f, 44.0f, a02PathB)
			&& a02Write("wa-session-a02-c", "A02 Light C", "A02 Camera C", 4.5f, 4.5f, 38.0f, a02PathC);

		GL_EDITOR::SelectionContext a02Selection{};
		GL_EDITOR::EditCommandStack a02Stack{};
		GL_EDITOR::EditTransactionLog a02Log{};
		GL_EDITOR::EditorDocument a02Doc(&a02Log, &a02Stack);
		const bool a02DocStarted = a02Doc.open(a02PathA)
			&& a02Doc.isClean() && a02Doc.sceneAsset().id == "wa-session-a02-a" && a02Doc.path() == a02PathA;
		a02Log.recordVec3("A02 Probe", "Transform", 0, 0, nullptr, "position", glm::vec3(0.0f), glm::vec3(1.0f, 2.0f, 3.0f));
		const bool a02HistoryBefore = a02Log.getDepth() == 1 && a02Log.isDirty() && a02Doc.isDirty();
		const std::uint64_t a02GenerationBefore = GL_EDITOR::sharedDocumentGeneration();
		const GLengine::World* a02WorldBeforeOpen = engine->activeWorld();

		// 7a) Real chain: open B through performOpenDocument with the adopt hook
		//     and the lifecycle observer wired like the editor coordinator.
		bool a02AdoptOrderOk = false;
		bool a02AdoptReloadOk = false;
		std::uint64_t a02ReloadGeneration = 0;
		int a02LifecyclePhases = 0;
		bool a02LifecycleConsistent = true;
		GL_RUNTIME::setEditorReloadVerificationHooks(GL_RUNTIME::EditorReloadVerificationHooks{
			[&](const char* phase)
			{
				++a02LifecyclePhases;
				const bool consistent = a02Doc.sceneAsset().id == "wa-session-a02-b"
					&& a02Doc.path() == a02PathB
					&& a02Log.getDepth() == 0 && a02Log.getStateRevision() == 1
					&& a02Stack.getDepth() == 0
					&& GL_EDITOR::sharedDocumentGeneration() != a02GenerationBefore
					&& GL_EDITOR::selectionGeneration(a02Selection) == GL_EDITOR::sharedDocumentGeneration()
					&& engine->activeWorld() != a02WorldBeforeOpen;
				a02LifecycleConsistent = a02LifecycleConsistent && consistent;
				(void)phase;
			},
			{}
		});
		a02Doc.setRuntimeHooks(
			[](SceneAsset&) {},
			[&](SceneAsset& candidate, std::string* error) -> bool
			{
				a02AdoptOrderOk = candidate.id == "wa-session-a02-b"
					&& a02Doc.sceneAsset().id == "wa-session-a02-b"
					&& a02Doc.path() == a02PathB
					&& a02Log.getDepth() == 0 && a02Log.getStateRevision() == 1 && !a02Log.isDirty()
					&& a02Stack.getDepth() == 0 && a02Stack.getStateRevision() == 1
					&& GL_EDITOR::sharedDocumentGeneration() == a02GenerationBefore
					&& engine->activeWorld() == a02WorldBeforeOpen;
				GL_RUNTIME::EditorSessionHistorySource session{};
				session.commands = &a02Stack;
				session.transactions = &a02Log;
				session.selection = &a02Selection;
				const GL_RUNTIME::SceneDocumentReloadStats reload = GL_RUNTIME::reloadEditorSceneFromDocument(context, candidate, session, true);
				a02ReloadGeneration = reload.generation;
				a02AdoptReloadOk = a02AdoptOrderOk && reload.ok && !reload.committedWithWarning
					&& reload.generation == a02GenerationBefore + 1
					&& GL_EDITOR::selectionGeneration(a02Selection) == reload.generation
					&& engine->activeWorld() != a02WorldBeforeOpen
					&& nearlyEqual(liveCamera->mPosition.x, -2.5f) && nearlyEqual(liveCamera->mPosition.y, 2.0f) && nearlyEqual(liveCamera->mPosition.z, 3.0f)
					&& perspective() != nullptr && nearlyEqual(perspective()->getFovy(), 44.0f);
				if (!reload.ok) { if (error != nullptr) *error = reload.error; return false; }
				return true;
			},
			[]() { return false; }
		);
		const GL_EDITOR::EditorFileActionResult a02OpenB = GL_EDITOR::performOpenDocument(a02Doc, a02PathB, GL_EDITOR::UnsavedDecision::Discard, nullptr);
		GL_RUNTIME::setEditorReloadVerificationHooks({});
		const bool a02AfterOpen = a02OpenB.ok && a02OpenB.error.empty()
			&& a02Doc.path() == a02PathB && a02Doc.sceneAsset().id == "wa-session-a02-b"
			&& a02Doc.isClean() && !a02Doc.isDirty() && !a02Doc.saveQuarantined()
			&& a02Log.getDepth() == 0 && a02Log.getStateRevision() == 1 && !a02Log.isDirty()
			&& a02Stack.getDepth() == 0 && a02Stack.getStateRevision() == 1
			&& GL_EDITOR::sharedDocumentGeneration() == a02ReloadGeneration
			&& a02LifecyclePhases == 4 && a02LifecycleConsistent;
		a02OrderOk = a02FilesOk && a02DocStarted && a02HistoryBefore && a02AdoptOrderOk && a02AdoptReloadOk && a02AfterOpen;

		// 7b) A session edit between prepare and commit: StaleCommit, and the
		//     old document, histories, World, generation and camera stay.
		bool a02StaleRejected = false;
		a02Doc.setRuntimeHooks(
			[](SceneAsset&) {},
			[&](SceneAsset& candidate, std::string* error) -> bool
			{
				GL_RUNTIME::EditorSessionHistorySource session{};
				session.commands = &a02Stack;
				session.transactions = &a02Log;
				session.selection = &a02Selection;
				const GL_RUNTIME::SceneDocumentReloadStats reload = GL_RUNTIME::reloadEditorSceneFromDocument(context, candidate, session, true);
				a02StaleRejected = !reload.ok && reload.staleRejected;
				if (!reload.ok) { if (error != nullptr) *error = reload.error; return false; }
				return true;
			},
			[]() { return false; }
		);
		a02Log.recordVec3("A02 Stale Probe", "Transform", 0, 0, nullptr, "position", glm::vec3(0.0f), glm::vec3(4.0f));
		const std::size_t a02LogDepthBeforeStale = a02Log.getDepth();
		const std::uint64_t a02LogRevisionBeforeStale = a02Log.getStateRevision();
		const std::uint64_t a02LogSerialBeforeStale = a02Log.getOperationSerial();
		const std::uint64_t a02GenerationBeforeStale = GL_EDITOR::sharedDocumentGeneration();
		const GLengine::World* a02WorldBeforeStale = engine->activeWorld();
		GL_RUNTIME::setEditorReloadVerificationHooks(GL_RUNTIME::EditorReloadVerificationHooks{
			{},
			[&a02Log]()
			{
				// The live session edits itself after prepare recorded the stamp.
				a02Log.recordVec3("A02 Interleaved Edit", "Transform", 0, 0, nullptr, "position", glm::vec3(0.0f), glm::vec3(7.0f));
			}
		});
		const GL_EDITOR::EditorFileActionResult a02OpenC = GL_EDITOR::performOpenDocument(a02Doc, a02PathC, GL_EDITOR::UnsavedDecision::Discard, nullptr);
		GL_RUNTIME::setEditorReloadVerificationHooks({});
		a02StaleRollbackOk = a02LogDepthBeforeStale == 1
			&& !a02OpenC.ok && a02OpenC.error.find("StaleCommit") != std::string::npos && a02StaleRejected
			&& a02Doc.path() == a02PathB && a02Doc.sceneAsset().id == "wa-session-a02-b"
			&& a02Log.getDepth() == a02LogDepthBeforeStale
			&& a02Log.getStateRevision() == a02LogRevisionBeforeStale
			&& a02Log.getOperationSerial() == a02LogSerialBeforeStale
			&& a02Log.isDirty() && a02Doc.isDirty()
			&& a02Stack.getDepth() == 0
			&& GL_EDITOR::sharedDocumentGeneration() == a02GenerationBeforeStale
			&& engine->activeWorld() == a02WorldBeforeStale
			&& nearlyEqual(liveCamera->mPosition.x, -2.5f) && nearlyEqual(liveCamera->mPosition.y, 2.0f) && nearlyEqual(liveCamera->mPosition.z, 3.0f)
			&& !a02Doc.saveQuarantined();

		// 7c) Warning quarantine: save/export is refused (with the reason) and
		//     no bytes are written; the next clean open lifts the block.
		bool a02SaveBlocked = false;
		bool a02SaveRecovered = false;
		{
			std::string exportError{};
			GL_EDITOR::EditorExportCandidate blockedCandidate{};
			const std::uint64_t serialBefore = a02Log.getOperationSerial();
			a02Doc.setSaveQuarantined(true, "reload-warning-probe");
			const bool exportRefused = !a02Doc.exportCommitted(a02PathSaved, &blockedCandidate, &exportError)
				&& exportError.find("SaveQuarantined") != std::string::npos
				&& exportError.find("reload-warning-probe") != std::string::npos;
			std::string saveError{};
			const bool saveRefused = !a02Doc.save(a02PathSaved, &saveError)
				&& saveError.find("SaveQuarantined") != std::string::npos
				&& !std::filesystem::exists(a02PathSaved);
			a02SaveBlocked = exportRefused && saveRefused
				&& a02Doc.saveQuarantined() && a02Doc.saveQuarantineReason() == "reload-warning-probe"
				&& a02Log.getOperationSerial() == serialBefore;
			const GL_EDITOR::EditorFileActionResult openA = GL_EDITOR::performOpenDocument(a02Doc, a02PathA, GL_EDITOR::UnsavedDecision::Discard, nullptr);
			std::string saveErrorAfter{};
			a02SaveRecovered = openA.ok && !a02Doc.saveQuarantined()
				&& a02Doc.save(a02PathSaved, &saveErrorAfter) && std::filesystem::exists(a02PathSaved)
				&& a02Doc.isClean();
		}
		a02SaveGateOk = a02SaveBlocked && a02SaveRecovered;

		// 7d) A real warning receipt (throwing post-commit callback) drives the
		//     same quarantine state the coordinator's adopt hook installs for
		//     CommittedWithWarning: editor input and save are refused until a
		//     clean state is restored.
		GL_EDITOR::EditorInputRouter a02Router{};
		a02Router.setCaptureState(GL_EDITOR::EditorInputCaptureState{ false, true, true });
		GL_EDITOR::PickFrame a02Frame{};
		a02Frame.valid = true;
		a02Frame.frameId = 9;
		a02Frame.documentGeneration = GL_EDITOR::sharedDocumentGeneration();
		a02Frame.contentWidth = 1280;
		a02Frame.contentHeight = 720;
		a02Frame.dpiScale = 1.0f;
		a02Frame.contentRect = GL_EDITOR::EditorRect{ 0.0, 0.0, 1280.0, 720.0 };
		a02Frame.contentKey = "a02-probe";
		a02Router.capturePickFrame(a02Frame);
		const auto a02BaseDown = a02Router.onPointerDown(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
		const auto a02BaseUp = a02Router.onPointerUp(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
		const bool a02RouterBaseline = a02BaseUp.events.size() == 1 && a02Router.clickCount() == 1;
		(void)a02BaseDown;

		ReloadTransaction a02Tx(context, LoadPolicy::EditorStrict);
		a02Tx.setPostCommitCallback([]() { throw std::runtime_error("injected post-commit failure"); });
		const bool a02TxPrepared = a02Tx.prepare(docA, true);
		const bool a02TxCommitted = a02Tx.commit();
		const auto& a02TxStats = a02Tx.stats();
		const bool a02WarningReceipt = a02TxPrepared && a02TxCommitted && a02TxStats.committedWithWarning
			&& a02TxStats.quarantineRequired && a02TxStats.warning.find("injected post-commit failure") != std::string::npos;
		bool a02InputDropped = false;
		bool a02InputRestored = false;
		bool a02SaveBlockedAfterWarning = false;
		bool a02SaveRestored = false;
		if (a02WarningReceipt)
		{
			// The two calls the coordinator's adopt hook makes for this receipt.
			a02Router.setInputQuarantined(a02TxStats.quarantineRequired, a02TxStats.warning);
			a02Doc.setSaveQuarantined(a02TxStats.quarantineRequired, a02TxStats.warning);
			const std::uint64_t clicksBefore = a02Router.clickCount();
			const auto qDown = a02Router.onPointerDown(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
			const auto qUp = a02Router.onPointerUp(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
			const auto qWheel = a02Router.onWheel();
			a02InputDropped = a02Router.inputQuarantined()
				&& a02Router.inputQuarantineReason().find("injected post-commit failure") != std::string::npos
				&& a02Router.clickCount() == clicksBefore
				&& qDown.events.empty() && qUp.events.empty() && qWheel.events.empty()
				&& qUp.swallowed && qWheel.swallowed;
			std::string warningSaveError{};
			GL_EDITOR::EditorExportCandidate warningCandidate{};
			a02SaveBlockedAfterWarning = a02Doc.saveQuarantined()
				&& !a02Doc.exportCommitted(a02PathAfterWarning, &warningCandidate, &warningSaveError)
				&& warningSaveError.find("SaveQuarantined") != std::string::npos
				&& !std::filesystem::exists(a02PathAfterWarning);
			a02Router.clearInputQuarantine();
			a02Doc.setSaveQuarantined(false);
			const auto rDown = a02Router.onPointerDown(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
			const auto rUp = a02Router.onPointerUp(GL_EDITOR::EditorPointerButton::Left, 500.0, 400.0, 0);
			std::string restoredError{};
			a02InputRestored = !a02Router.inputQuarantined() && rDown.events.size() == 1 && rUp.events.size() == 1
				&& a02Router.clickCount() == clicksBefore + 1;
			a02SaveRestored = !a02Doc.saveQuarantined() && a02Doc.save(a02PathAfterWarning, &restoredError)
				&& std::filesystem::exists(a02PathAfterWarning) && a02Doc.isClean();
		}
		a02EditGateOk = a02RouterBaseline && a02WarningReceipt && a02InputDropped && a02InputRestored
			&& a02SaveBlockedAfterWarning && a02SaveRestored;
	}
	check(a02OrderOk, "A02: real open chain switches document + histories before World adoption; endPlay/beginPlay see one new session and selection generation");
	check(a02StaleRollbackOk, "A02: a session edit between prepare and commit rejects as StaleCommit and restores document, histories, World and generation");
	check(a02SaveGateOk, "A02: warning quarantine blocks save/export with the reason and writes nothing; a clean open lifts it");
	check(a02EditGateOk, "A02: a CommittedWithWarning receipt quarantines editor input and save; clearing restores both");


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
		+ ", a02Order=" + yesNo(a02OrderOk)
		+ ", a02StaleRollback=" + yesNo(a02StaleRollbackOk)
		+ ", a02SaveGate=" + yesNo(a02SaveGateOk)
		+ ", a02EditGate=" + yesNo(a02EditGateOk)
		+ ", checks=" + std::to_string(checksPassed) + "/" + std::to_string(checksTotal)
		+ ", passed=" + yesNo(passed));
	if (!passed)
	{
		GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
	}
	return passed;
}
