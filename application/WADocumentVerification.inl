// World-authority plan, DOCUMENT track: W5 (structure snapshot, export/save
// separation, session takeover) + W6 (entry unification). Requirements:
// world-authority/docs/06-verification.md V08-V12 document parts, V14.
// Owner: save-p1. Runs inside reportWorldAuthority (anonymous namespace of
// RuntimeSceneGeometrySourceVerification.cpp): reportLine / yesNo / GL_EDITOR /
// GLengine are available.
//
// Contract: print exactly one "World authority document stats: ..." line whose
// last fields are ", passed=yes" or ", passed=no", return that boolean, and call
// GL_RUNTIME::RuntimeVerificationOutcome::markFailed() when false.
bool reportWADocument(GLframework::AppRuntimeContext& context)
{
	(void)context;
	using GL_EDITOR::EditorAutosave;
	using GL_EDITOR::EditorAutosaveConfig;
	using GL_EDITOR::EditorDocument;
	using GL_EDITOR::EditorExportCandidate;
	using GL_EDITOR::EditorSaveMode;
	using GL_EDITOR::EditorSaveReceipt;
	using GL_EDITOR::EditCommandStack;
	using GL_EDITOR::EditTransactionLog;
	using GLengine::Serialization::ProjectPaths;
	using GLengine::Serialization::SceneAsset;
	using GLengine::Serialization::SceneAssetCamera;
	using GLengine::Serialization::SceneAssetLight;
	using GLengine::Serialization::SceneAssetObject;
	using GLengine::Serialization::SceneDocument;

	const auto approx = [](float a, float b, float eps = 1e-4f)
	{
		return std::fabs(a - b) <= eps;
	};
	const auto regularFile = [](const std::string& path)
	{
		std::error_code code;
		return std::filesystem::is_regular_file(path, code) && !code;
	};
	const auto directoryExists = [](const std::string& path)
	{
		std::error_code code;
		return std::filesystem::is_directory(path, code) && !code;
	};
	const auto readAll = [](const std::string& path)
	{
		std::string text{};
		ProjectPaths::readTextFile(path, &text);
		return text;
	};
	const auto field = [](const char* name, bool value)
	{
		return std::string(name) + "=" + (value ? "yes" : "no") + ", ";
	};

	std::error_code cleanCode{};
	const std::string probeDir = "out/wa_document_probe";
	std::filesystem::remove_all(probeDir, cleanCode);
	cleanCode.clear();
	std::filesystem::create_directories(probeDir, cleanCode);
	const std::string basePath = probeDir + "/probe.scene";
	const std::string saveAsPath = probeDir + "/probe_saveas.scene";

	GLengine::World world("WA Document Probe World");
	GLengine::Level* level = world.getPersistentLevel();
	if (level == nullptr || cleanCode)
	{
		reportLine("World authority document stats: probeWorld=no, passed=no");
		GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		return false;
	}
	const GL_EDITOR::DocumentGeneration generation = GL_EDITOR::sharedDocumentGeneration();

	// ------------------------------------------------------------------
	// Live World: Root (legacy object) <- Child, a sibling, and one light.
	// All rows are project-able through the same hooks the editor uses.
	// ------------------------------------------------------------------
	const std::string rootActorId = "actor:editor-created:wa-doc:root";
	const std::string rootRootId = "component:editor-created:wa-doc:root:root";
	const std::string childActorId = "actor:editor-created:wa-doc:child";
	const std::string childRootId = "component:editor-created:wa-doc:child:root";
	const std::string siblingActorId = "actor:editor-created:wa-doc:sibling";
	const std::string siblingRootId = "component:editor-created:wa-doc:sibling:root";
	const std::string lightActorId = "actor:wa-doc:light";
	const std::string lightRootId = "component:wa-doc:light:root";

	std::shared_ptr<GLframework::Object> rootMirror = std::make_shared<GLframework::Object>();
	rootMirror->setName("Root");
	std::shared_ptr<GLframework::Object> childMirror = std::make_shared<GLframework::Object>();
	childMirror->setName("Child");
	std::shared_ptr<GLframework::Object> siblingMirror = std::make_shared<GLframework::Object>();
	siblingMirror->setName("Sibling");
	std::shared_ptr<GLframework::PointLight> lightMirror = std::make_shared<GLframework::PointLight>();
	lightMirror->setName("Key Light");
	lightMirror->setColor(glm::vec3(1.0f, 0.8f, 0.6f));
	lightMirror->setIntensity(2.0f);
	lightMirror->setK(0.5f, 0.25f, 1.0f);
	lightMirror->setCastShadow(false);

	GLengine::Actor* rootActor = nullptr;
	GLengine::Actor* childActor = nullptr;
	GLengine::Actor* siblingActor = nullptr;
	GLengine::Actor* lightActor = nullptr;
	GLengine::SceneComponent* rootComponent = nullptr;
	bool worldSetupOk = false;
	{
		GLengine::Actor& root = level->spawnActor<GLengine::Actor>("Root");
		root.setPersistentId(rootActorId);
		GLengine::LegacyObjectComponent& rootNode = root.createComponent<GLengine::LegacyObjectComponent>(rootMirror, "Root");
		rootNode.setPersistentId(rootRootId);
		root.setRootComponent(&rootNode);
		GLengine::Transform transform = rootNode.getRelativeTransform();
		transform.location = GLengine::Vector3{ 1.0f, 2.0f, 3.0f };
		rootNode.setRelativeTransform(transform);
		rootActor = &root;
		rootComponent = &rootNode;

		GLengine::Actor& child = level->spawnActor<GLengine::Actor>("Child");
		child.setPersistentId(childActorId);
		GLengine::LegacyObjectComponent& childNode = child.createComponent<GLengine::LegacyObjectComponent>(childMirror, "Child");
		childNode.setPersistentId(childRootId);
		child.setRootComponent(&childNode);
		transform = childNode.getRelativeTransform();
		transform.location = GLengine::Vector3{ 0.5f, 0.0f, 0.0f };
		childNode.setRelativeTransform(transform);
		const bool attached = rootComponent != nullptr && childNode.attachTo(rootComponent);
		childActor = &child;

		GLengine::Actor& sibling = level->spawnActor<GLengine::Actor>("Sibling");
		sibling.setPersistentId(siblingActorId);
		GLengine::LegacyObjectComponent& siblingNode = sibling.createComponent<GLengine::LegacyObjectComponent>(siblingMirror, "Sibling");
		siblingNode.setPersistentId(siblingRootId);
		sibling.setRootComponent(&siblingNode);
		transform = siblingNode.getRelativeTransform();
		transform.location = GLengine::Vector3{ -2.0f, 0.0f, 1.0f };
		siblingNode.setRelativeTransform(transform);
		siblingActor = &sibling;

		GLengine::Actor& light = level->spawnActor<GLengine::Actor>("Key Light");
		light.setPersistentId(lightActorId);
		GLengine::LightComponent& lightNode = light.createComponent<GLengine::LightComponent>(lightMirror, "Key Light");
		lightNode.setPersistentId(lightRootId);
		light.setRootComponent(&lightNode);
		transform = lightNode.getRelativeTransform();
		transform.location = GLengine::Vector3{ 4.0f, 5.0f, 6.0f };
		lightNode.setRelativeTransform(transform);
		lightActor = &light;

		worldSetupOk = attached && rootActor != nullptr && childActor != nullptr && siblingActor != nullptr && lightActor != nullptr;
	}

	bool baselineOk = false;
	bool stableExportOk = false;
	bool deleteSaveOk = false;
	bool undoRestoresAssetOk = false;
	bool saveAsReopenOk = false;
	bool autosaveWrittenOk = false;
	bool autosaveStateOk = false;
	bool autosavePreviewKeepsOld = false;
	bool autosaveHooksClearedOk = false;
	bool autosaveRecoveryOk = false;
	bool autosaveRecoveryFailureOk = false;
	SceneAsset baselineAsset{};

	EditCommandStack stack{};
	EditorDocument document(nullptr, &stack);
	bool previewFlag = false;
	const EditorDocument::Projection project = [&world](SceneAsset& candidate)
	{
		GL_EDITOR::captureWorldTransformsIntoDocument(world, candidate);
		GL_EDITOR::captureLightAndCameraFieldsIntoDocument(world, candidate);
	};
	document.setRuntimeHooks(project, {}, [&previewFlag]() { return previewFlag; }, {});
	document.newDocument("WA Document Probe");
	{
		SceneAssetLight lightRow{};
		lightRow.id = 1;
		lightRow.className = "PointLight";
		lightRow.name = "Key Light";
		lightRow.actorPersistentId = lightActorId;
		lightRow.rootPersistentId = lightRootId;
		document.sceneAsset().lights.push_back(lightRow);
	}

	// ------------------------------------------------------------------
	// V10: export projects the committed World only; two consecutive exports
	// are text-identical and consume no scene ids; Save As adopts the path
	// only after the file was written and re-read.
	// ------------------------------------------------------------------
	{
		EditorExportCandidate first{};
		EditorExportCandidate second{};
		std::string error;
		const std::uint64_t tokenBefore = document.exportStateToken();
		const bool exportedFirst = document.exportCommitted(basePath, &first, &error);
		const bool exportedSecond = document.exportCommitted(basePath, &second, &error);
		const std::uint64_t tokenAfter = document.exportStateToken();
		const bool objectsOk = exportedFirst
			&& first.asset.objects.size() == 3
			&& first.asset.lights.size() == 1
			&& first.asset.objects[0].id == 1
			&& first.asset.objects[0].name == "Root"
			&& first.asset.objects[0].parent == 0
			&& approx(first.asset.objects[0].position.x, 1.0f)
			&& approx(first.asset.objects[0].position.y, 2.0f)
			&& approx(first.asset.objects[0].position.z, 3.0f)
			&& first.asset.objects[1].id == 2
			&& first.asset.objects[1].name == "Child"
			&& first.asset.objects[1].parent == 1
			&& approx(first.asset.objects[1].position.x, 0.5f)
			&& first.asset.objects[2].id == 3
			&& first.asset.objects[2].name == "Sibling"
			&& first.asset.objects[2].parent == 0
			&& first.asset.lights[0].id == 1
			&& first.asset.lights[0].name == "Key Light"
			&& first.asset.lights[0].className == "PointLight"
			&& approx(first.asset.lights[0].position.x, 4.0f)
			&& approx(first.asset.lights[0].position.y, 5.0f)
			&& approx(first.asset.lights[0].position.z, 6.0f)
			&& approx(first.asset.lights[0].color.x, 1.0f)
			&& approx(first.asset.lights[0].color.y, 0.8f)
			&& approx(first.asset.lights[0].color.z, 0.6f)
			&& approx(first.asset.lights[0].intensity, 2.0f)
			&& approx(first.asset.lights[0].k0, 1.0f)
			&& approx(first.asset.lights[0].k1, 0.25f)
			&& approx(first.asset.lights[0].k2, 0.5f)
			&& first.asset.lights[0].castShadow == false
			&& first.asset.hasIds
			&& first.asset.ids.nextObject == 4
			&& first.asset.ids.nextLight == 2
			&& first.asset.ids.nextCamera == 1;
		const bool stable = exportedFirst && exportedSecond
			&& first.asset == second.asset
			&& first.asset.toText() == second.asset.toText()
			&& second.serial != first.serial
			&& tokenBefore == tokenAfter
			&& !document.isDirty();
		const EditorSaveReceipt receipt = document.commitCandidate(second, basePath, EditorSaveMode::SaveAs, &error);
		SceneAsset onDisk{};
		std::string readError;
		const bool adopted = receipt.ok
			&& SceneAsset::read(basePath, onDisk, &readError)
			&& onDisk == first.asset
			&& document.path() == basePath
			&& document.hasPath()
			&& !document.isDirty()
			&& document.recentPaths().size() == 1
			&& document.recentPaths().front() == basePath
			&& document.savedDepth() == stack.getDepth();
		if (adopted)
		{
			baselineAsset = onDisk;
		}
		baselineOk = worldSetupOk && objectsOk && adopted && regularFile(basePath);
		stableExportOk = stable;
	}

	// ------------------------------------------------------------------
	// V08: delete Root (with Child) and the light, save, undo both deletions
	// (rows come back at their original indexes), Save As and reopen.
	// ------------------------------------------------------------------
	{
		std::string error;
		std::unique_ptr<GL_EDITOR::EditCommand> deleteRoot = GL_EDITOR::makeDeleteEditorActorCommand(world, generation, *rootActor, nullptr, &error);
		std::unique_ptr<GL_EDITOR::EditCommand> deleteLight = GL_EDITOR::makeDeleteEditorActorCommand(world, generation, *lightActor, nullptr, &error);
		bool deleted = false;
		if (deleteRoot && deleteLight)
		{
			const GL_EDITOR::CommandApplyResult appliedRoot = stack.push(std::move(deleteRoot));
			const GL_EDITOR::CommandApplyResult appliedLight = stack.push(std::move(deleteLight));
			deleted = appliedRoot.ok && appliedLight.ok;
		}
		const bool worldAfterDelete = deleted
			&& GL_EDITOR::findEditorActorByPersistentId(world, rootActorId) == nullptr
			&& GL_EDITOR::findEditorActorByPersistentId(world, childActorId) == nullptr
			&& GL_EDITOR::findEditorActorByPersistentId(world, lightActorId) == nullptr
			&& GL_EDITOR::findEditorActorByPersistentId(world, siblingActorId) != nullptr;
		const bool dirtyAfterDelete = document.isDirty() && stack.getDepth() == 2;

		EditorExportCandidate deletedCandidate{};
		const bool exported = document.exportCommitted(basePath, &deletedCandidate, &error);
		const bool deletedAssetOk = exported
			&& deletedCandidate.asset.objects.size() == 1
			&& deletedCandidate.asset.objects[0].id == 3
			&& deletedCandidate.asset.objects[0].name == "Sibling"
			&& deletedCandidate.asset.objects[0].parent == 0
			&& deletedCandidate.asset.lights.empty()
			&& deletedCandidate.asset.hasIds
			&& deletedCandidate.asset.ids.nextObject == 4
			&& deletedCandidate.asset.ids.nextLight == 2
			&& deletedCandidate.asset.ids.nextCamera == 1;
		const EditorSaveReceipt saveReceipt = document.commitCandidate(deletedCandidate, basePath, EditorSaveMode::Save, &error);
		SceneAsset deletedOnDisk{};
		const bool diskOk = saveReceipt.ok
			&& SceneAsset::read(basePath, deletedOnDisk, &error)
			&& deletedOnDisk == deletedCandidate.asset
			&& !document.isDirty()
			&& document.path() == basePath
			&& document.savedDepth() == 0;
		deleteSaveOk = worldAfterDelete && dirtyAfterDelete && deletedAssetOk && diskOk;

		const bool undoLight = stack.undo();
		const bool undoRoot = stack.undo();
		const bool restoredWorld = undoLight && undoRoot
			&& GL_EDITOR::findEditorActorByPersistentId(world, rootActorId) != nullptr
			&& GL_EDITOR::findEditorActorByPersistentId(world, childActorId) != nullptr
			&& GL_EDITOR::findEditorActorByPersistentId(world, lightActorId) != nullptr
			&& GL_EDITOR::findEditorActorByPersistentId(world, siblingActorId) != nullptr;

		EditorExportCandidate undoCandidate{};
		const bool exportedUndo = document.exportCommitted(saveAsPath, &undoCandidate, &error);
		const bool orderOk = exportedUndo
			&& undoCandidate.asset.objects.size() == 3
			&& undoCandidate.asset.objects[0].name == "Root"
			&& undoCandidate.asset.objects[0].id == 1
			&& undoCandidate.asset.objects[0].parent == 0
			&& undoCandidate.asset.objects[1].name == "Child"
			&& undoCandidate.asset.objects[1].id == 2
			&& undoCandidate.asset.objects[1].parent == 1
			&& undoCandidate.asset.objects[2].name == "Sibling"
			&& undoCandidate.asset.objects[2].id == 3
			&& undoCandidate.asset.lights.size() == 1
			&& undoCandidate.asset.lights[0].id == 1
			&& undoCandidate.asset.lights[0].actorPersistentId == lightActorId;
		const bool exactRestore = exportedUndo && undoCandidate.asset == baselineAsset
			&& baselineAsset.objects.size() == 3;

		const EditorSaveReceipt saveAsReceipt = document.commitCandidate(undoCandidate, saveAsPath, EditorSaveMode::SaveAs, &error);
		const bool saveAsOk = restoredWorld && orderOk && saveAsReceipt.ok
			&& document.path() == saveAsPath
			&& document.recentPaths().size() == 2
			&& document.recentPaths().front() == saveAsPath
			&& document.recentPaths().back() == basePath
			&& !document.isDirty()
			&& document.savedDepth() == 0
			&& regularFile(saveAsPath);
		SceneAsset oldPathAsset{};
		const bool oldPathKept = SceneAsset::read(basePath, oldPathAsset, &error) && oldPathAsset.objects.size() == 1;
		undoRestoresAssetOk = restoredWorld && orderOk && exactRestore && oldPathKept;

		EditTransactionLog reopenedLog{};
		EditCommandStack reopenedStack{};
		EditorDocument reopened(&reopenedLog, &reopenedStack);
		std::string reopenError;
		saveAsReopenOk = saveAsOk
			&& reopened.open(saveAsPath, &reopenError)
			&& !reopened.isDirty()
			&& reopened.path() == saveAsPath
			&& reopened.sceneAsset() == undoCandidate.asset
			&& reopened.sceneAsset().objects.size() == 3
			&& reopened.sceneAsset().objects[1].parent == 1;
	}

	// ------------------------------------------------------------------
	// V10: a required binding missing / duplicate row id are rejected before
	// anything is written; a failed commit leaves file, path, save point and
	// history untouched.
	// ------------------------------------------------------------------
	bool missingBindingOk = false;
	bool duplicateIdOk = false;
	bool tmpWriteFailOk = false;
	bool replaceFailOk = false;
	bool stampChangedOk = false;
	bool staleStateOk = false;
	bool previewExportOk = false;
	bool doubleCommitOk = false;
	bool targetMismatchOk = false;
	bool emptyPathOk = false;
	{
		{
			EditCommandStack invalidStack{};
			EditorDocument invalid(nullptr, &invalidStack);
			invalid.newDocument("WA Missing Binding Probe");
			SceneAssetObject meshRow{};
			meshRow.id = 1;
			meshRow.className = "Mesh";
			meshRow.name = "Unbound Mesh";
			meshRow.geometry = 99;
			invalid.sceneAsset().objects.push_back(meshRow);
			const std::string invalidPath = probeDir + "/invalid_binding.scene";
			EditorExportCandidate candidate{};
			std::string error;
			const bool exported = invalid.exportCommitted(invalidPath, &candidate, &error);
			missingBindingOk = !exported && !regularFile(invalidPath) && error.find("missing geometry 99") != std::string::npos;
		}
		{
			EditCommandStack invalidStack{};
			EditorDocument invalid(nullptr, &invalidStack);
			invalid.newDocument("WA Duplicate Id Probe");
			SceneAssetObject a{};
			a.id = 1;
			a.className = "Object";
			a.name = "A";
			SceneAssetObject b = a;
			b.name = "B";
			invalid.sceneAsset().objects.push_back(a);
			invalid.sceneAsset().objects.push_back(b);
			const std::string invalidPath = probeDir + "/invalid_duplicate.scene";
			EditorExportCandidate candidate{};
			std::string error;
			const bool exported = invalid.exportCommitted(invalidPath, &candidate, &error);
			duplicateIdOk = !exported && !regularFile(invalidPath) && error.find("duplicated") != std::string::npos;
		}
		{
			// Temporary file blocked by a directory of the same name: the old
			// file at the Save As target stays byte-identical and the path is
			// not adopted.
			EditCommandStack failStack{};
			EditorDocument fail(nullptr, &failStack);
			fail.newDocument("WA Temporary Write Failure Probe");
			SceneAssetObject row{};
			row.id = 1;
			row.className = "Object";
			row.name = "Kept";
			fail.sceneAsset().objects.push_back(row);
			const std::string target = probeDir + "/tmpfail.scene";
			const std::string oldText = "old-file-must-survive\n";
			ProjectPaths::writeTextAtomically(target, oldText, false);
			const std::string blocker = target + ".tmp";
			std::filesystem::create_directories(blocker, cleanCode);
			SceneAssetObject row2 = row;
			row2.id = 2;
			row2.name = "Edited";
			fail.sceneAsset().objects.push_back(row2);
			fail.markDirty();
			const bool dirtyBefore = fail.isDirty();
			const std::size_t depthBefore = failStack.getDepth();
			const std::size_t recentBefore = fail.recentPaths().size();
			EditorExportCandidate candidate{};
			std::string error;
			const bool exported = fail.exportCommitted(target, &candidate, &error);
			const EditorSaveReceipt receipt = fail.commitCandidate(candidate, target, EditorSaveMode::SaveAs, &error);
			const std::string afterText = readAll(target);
			tmpWriteFailOk = exported && !receipt.ok && !error.empty()
				&& afterText == oldText
				&& fail.path().empty() && !fail.hasPath()
				&& fail.isDirty() && dirtyBefore
				&& failStack.getDepth() == depthBefore
				&& fail.recentPaths().size() == recentBefore;
			std::filesystem::remove_all(blocker, cleanCode);
		}
		{
			// Replacement fails because the target path is a directory: the
			// document must not pretend it saved.
			EditCommandStack failStack{};
			EditorDocument fail(nullptr, &failStack);
			fail.newDocument("WA Replace Failure Probe");
			SceneAssetObject row{};
			row.id = 1;
			row.className = "Object";
			row.name = "Edited";
			fail.sceneAsset().objects.push_back(row);
			fail.markDirty();
			const std::string target = probeDir + "/replacefail.scene";
			std::filesystem::create_directories(target, cleanCode);
			EditorExportCandidate candidate{};
			std::string error;
			const bool exported = fail.exportCommitted(target, &candidate, &error);
			const EditorSaveReceipt receipt = fail.commitCandidate(candidate, target, EditorSaveMode::SaveAs, &error);
			replaceFailOk = exported && !receipt.ok && !error.empty()
				&& directoryExists(target)
				&& fail.path().empty() && fail.isDirty()
				&& !regularFile(target);
			std::filesystem::remove_all(target, cleanCode);
		}
		{
			// Another writer changes the target between export and commit.
			EditCommandStack failStack{};
			EditorDocument fail(nullptr, &failStack);
			fail.newDocument("WA Stamp Changed Probe");
			SceneAssetObject row{};
			row.id = 1;
			row.className = "Object";
			row.name = "Edited";
			fail.sceneAsset().objects.push_back(row);
			fail.markDirty();
			const std::string target = probeDir + "/stampchanged.scene";
			ProjectPaths::writeTextAtomically(target, "version-one\n", false);
			EditorExportCandidate candidate{};
			std::string error;
			const bool exported = fail.exportCommitted(target, &candidate, &error);
			const std::string foreignText = "version-two-written-by-another-writer\n";
			ProjectPaths::writeTextAtomically(target, foreignText, false);
			const EditorSaveReceipt receipt = fail.commitCandidate(candidate, target, EditorSaveMode::SaveAs, &error);
			stampChangedOk = exported && !receipt.ok
				&& error.find("stale-target") != std::string::npos
				&& readAll(target) == foreignText
				&& fail.path().empty() && fail.isDirty();
		}
		{
			// The document changes after the export candidate was produced.
			EditTransactionLog txn{};
			EditorDocument fail(&txn);
			fail.newDocument("WA Stale State Probe");
			SceneAssetObject row{};
			row.id = 1;
			row.className = "Object";
			row.name = "Edited";
			fail.sceneAsset().objects.push_back(row);
			const std::string target = probeDir + "/stale_state.scene";
			EditorExportCandidate candidate{};
			std::string error;
			const bool exported = fail.exportCommitted(target, &candidate, &error);
			txn.recordVec3("Stale", "Actor", 1u, 0u, nullptr, "position", glm::vec3{ 0.0f }, glm::vec3{ 1.0f, 0.0f, 0.0f });
			const EditorSaveReceipt receipt = fail.commitCandidate(candidate, target, EditorSaveMode::Save, &error);
			staleStateOk = exported && !receipt.ok
				&& error.find("stale-state") != std::string::npos
				&& !regularFile(target)
				&& fail.path().empty() && fail.isDirty();
		}
		{
			// An active preview edit blocks export entirely.
			EditCommandStack failStack{};
			EditorDocument fail(nullptr, &failStack);
			bool preview = true;
			fail.setRuntimeHooks({}, {}, [&preview]() { return preview; }, {});
			fail.newDocument("WA Preview Probe");
			const std::string target = probeDir + "/preview.scene";
			EditorExportCandidate candidate{};
			std::string error;
			const bool exported = fail.exportCommitted(target, &candidate, &error);
			previewExportOk = !exported
				&& error.find("PreviewActive") != std::string::npos
				&& !regularFile(target);
		}
		{
			// One candidate can be committed only once.
			EditCommandStack failStack{};
			EditorDocument fail(nullptr, &failStack);
			fail.newDocument("WA Double Commit Probe");
			const std::string target = probeDir + "/double.scene";
			EditorExportCandidate candidate{};
			std::string error;
			const bool exported = fail.exportCommitted(target, &candidate, &error);
			const EditorSaveReceipt firstReceipt = fail.commitCandidate(candidate, target, EditorSaveMode::SaveAs, &error);
			const std::string firstText = readAll(target);
			const EditorSaveReceipt secondReceipt = fail.commitCandidate(candidate, target, EditorSaveMode::Save, &error);
			doubleCommitOk = exported && firstReceipt.ok && regularFile(target)
				&& !secondReceipt.ok && error.find("invalid-candidate") != std::string::npos
				&& readAll(target) == firstText;
		}
		{
			// The candidate names one target path; committing it elsewhere fails.
			EditCommandStack failStack{};
			EditorDocument fail(nullptr, &failStack);
			fail.newDocument("WA Target Mismatch Probe");
			const std::string exportTarget = probeDir + "/mismatch_a.scene";
			const std::string otherTarget = probeDir + "/mismatch_b.scene";
			EditorExportCandidate candidate{};
			std::string error;
			const bool exported = fail.exportCommitted(exportTarget, &candidate, &error);
			const EditorSaveReceipt receipt = fail.commitCandidate(candidate, otherTarget, EditorSaveMode::SaveAs, &error);
			targetMismatchOk = exported && !receipt.ok
				&& error.find("candidate-target-mismatch") != std::string::npos
				&& !regularFile(exportTarget) && !regularFile(otherTarget);
		}
		{
			EditCommandStack failStack{};
			EditorDocument fail(nullptr, &failStack);
			fail.newDocument("WA Empty Path Probe");
			EditorExportCandidate candidate{};
			std::string error;
			const bool exported = fail.exportCommitted("", &candidate, &error);
			const EditorSaveReceipt receipt = fail.commitCandidate(candidate, "", EditorSaveMode::Save, &error);
			emptyPathOk = !receipt.ok && error.find("empty") != std::string::npos && fail.path().empty();
			(void)exported;
		}
	}

	// ------------------------------------------------------------------
	// V11: autosave is the same export -> commit pipeline with Autosave
	// mode: it writes a copy only and never touches path, save point, recent
	// list or dirty; previews and write failures keep the old copy.
	// ------------------------------------------------------------------
	{
		std::string error;
		std::unique_ptr<GL_EDITOR::EditCommand> rename = GL_EDITOR::makeRenameEditorActorCommand(world, generation, *siblingActor, "Sibling Renamed", &error);
		bool renamed = false;
		if (rename)
		{
			const GL_EDITOR::CommandApplyResult applied = stack.push(std::move(rename));
			renamed = applied.ok && document.isDirty();
		}
		const std::string pathBefore = document.path();
		const std::size_t savedDepthBefore = document.savedDepth();
		const std::size_t recentBefore = document.recentPaths().size();
		const std::string recentFrontBefore = document.recentPaths().empty() ? std::string{} : document.recentPaths().front();
		const std::size_t depthBefore = stack.getDepth();

		EditorAutosaveConfig config{};
		config.autosaveDirectory = probeDir + "/autosave";
		config.sessionMarkerPath = probeDir + "/autosave/session.local.ini";
		EditorAutosave autosave(config);

		EditorExportCandidate expected{};
		const std::string autosavePath = autosave.autosavePathFor(document);
		const bool exportedExpected = document.exportCommitted(autosavePath, &expected, &error);
		const bool written = autosave.writeAutosave(document, 100.0, &error);
		SceneAsset onDisk{};
		const bool readBack = written && SceneAsset::read(autosavePath, onDisk, &error);
		const bool contentOk = exportedExpected && readBack
			&& onDisk == expected.asset
			&& onDisk.objects.size() == 3
			&& onDisk.objects[2].name == "Sibling Renamed"
			&& onDisk.lights.size() == 1;
		const bool stateOk = written
			&& document.path() == pathBefore
			&& document.hasPath()
			&& document.savedDepth() == savedDepthBefore
			&& document.recentPaths().size() == recentBefore
			&& (document.recentPaths().empty() || document.recentPaths().front() == recentFrontBefore)
			&& stack.getDepth() == depthBefore
			&& document.isDirty();
		autosaveWrittenOk = renamed && written && contentOk;
		autosaveStateOk = stateOk && document.isAutosavePending() && autosave.hasAutosave(document);

		// Active preview: the previous copy is kept byte-identical.
		const std::string copyBefore = readAll(autosavePath);
		previewFlag = true;
		std::string previewError;
		const bool previewWrite = autosave.writeAutosave(document, 101.0, &previewError);
		previewFlag = false;
		autosavePreviewKeepsOld = !previewWrite
			&& previewError.find("PreviewActive") != std::string::npos
			&& readAll(autosavePath) == copyBefore
			&& document.isDirty();

		// Runtime hooks released: the autosave is still the committed document.
		document.setRuntimeHooks({}, {}, {});
		const bool plainWrite = autosave.writeAutosave(document, 102.0, &error);
		SceneAsset plainCopy{};
		autosaveHooksClearedOk = plainWrite
			&& SceneAsset::read(autosavePath, plainCopy, &error)
			&& plainCopy == document.sceneAsset()
			&& document.isDirty()
			&& document.path() == pathBefore;

		// Source file missing: recovery from the copy yields an unsaved document.
		document.setRuntimeHooks(project, {}, [&previewFlag]() { return previewFlag; }, {});
		const bool finalWrite = autosave.writeAutosave(document, 103.0, &error);
		SceneAsset latestCopy{};
		const bool latestRead = finalWrite && SceneAsset::read(autosavePath, latestCopy, &error);
		std::error_code removeCode{};
		std::filesystem::remove(saveAsPath, removeCode);
		EditTransactionLog recoveredLog{};
		EditCommandStack recoveredStack{};
		EditorDocument recovered(&recoveredLog, &recoveredStack);
		std::string recoverError;
		const bool recoveredOk = autosave.recover(recovered, &recoverError);
		autosaveRecoveryOk = latestRead && !regularFile(saveAsPath) && recoveredOk
			&& recovered.isDirty()
			&& !recovered.hasPath()
			&& recovered.sceneAsset() == latestCopy
			&& recovered.sceneAsset().objects.size() == 3;

		// Corrupt copy: recovery reports failure and never deletes the only copy.
		const std::string corrupt = "this is not a scene file\n";
		ProjectPaths::writeTextAtomically(autosavePath, corrupt, false);
		EditTransactionLog failedLog{};
		EditCommandStack failedStack{};
		EditorDocument failedRecovery(&failedLog, &failedStack);
		std::string failedError;
		const bool failedOk = autosave.recover(failedRecovery, &failedError);
		autosaveRecoveryFailureOk = !failedOk && !failedError.empty()
			&& readAll(autosavePath) == corrupt
			&& failedRecovery.sceneAsset().objects.empty();
	}

	document.setRuntimeHooks({}, {}, {});

	const bool passed = baselineOk && stableExportOk && deleteSaveOk && undoRestoresAssetOk && saveAsReopenOk
		&& missingBindingOk && duplicateIdOk && tmpWriteFailOk && replaceFailOk && stampChangedOk
		&& staleStateOk && previewExportOk && doubleCommitOk && targetMismatchOk && emptyPathOk
		&& autosaveWrittenOk && autosaveStateOk && autosavePreviewKeepsOld && autosaveHooksClearedOk
		&& autosaveRecoveryOk && autosaveRecoveryFailureOk;

	std::string line = "World authority document stats: ";
	line += field("exportSync", baselineOk);
	line += field("exportStable", stableExportOk);
	line += field("deleteSave", deleteSaveOk);
	line += field("undoRestoresAsset", undoRestoresAssetOk);
	line += field("saveAsReopen", saveAsReopenOk);
	line += field("missingBinding", missingBindingOk);
	line += field("duplicateId", duplicateIdOk);
	line += field("tmpWriteFail", tmpWriteFailOk);
	line += field("replaceFail", replaceFailOk);
	line += field("stampChanged", stampChangedOk);
	line += field("staleState", staleStateOk);
	line += field("previewExport", previewExportOk);
	line += field("doubleCommit", doubleCommitOk);
	line += field("targetMismatch", targetMismatchOk);
	line += field("emptyPath", emptyPathOk);
	line += field("autosaveWritten", autosaveWrittenOk);
	line += field("autosaveState", autosaveStateOk);
	line += field("autosavePreviewKeepsOld", autosavePreviewKeepsOld);
	line += field("autosaveHooksCleared", autosaveHooksClearedOk);
	line += field("autosaveRecovery", autosaveRecoveryOk);
	line += field("autosaveRecoveryFailure", autosaveRecoveryFailureOk);
	line += std::string("passed=") + (passed ? "yes" : "no");
	reportLine(line);
	if (!passed)
	{
		GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
	}
	return passed;
}
