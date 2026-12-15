	void reportSceneAssetExport()
	{
		using namespace GLengine::Serialization;
		SceneAsset asset{};
		asset.id = "export";
		asset.name = "Canonical";
		for (int id : { 8, 2 })
		{
			auto& row = asset.objects.emplace_back();
			row.id = id;
			row.className = "Object";
			row.name = "Object " + std::to_string(id);
			row.position = { 0.125f, -0.25f, 2.0f };
		}
		const std::string extension = "[vendor.extra]\ncustom=unchanged\n";
		asset.unknownSections.push_back(extension);
		const std::string canonical = asset.toText();
		std::string input = canonical;
		input.insert(input.find('\n') + 1, "futureSceneKey=42\n");
		const auto index = input.find("[scene.object.2]\n");
		if (index != std::string::npos)
		{
			input.insert(input.find('\n', index) + 1, "futureObjectKey=discard\n");
		}
		std::string error;
		SceneAsset parsed{}, reopened{};
		const bool read = SceneAsset::fromText(input, parsed, &error);
		const bool order = index < input.find("[scene.object.8]") && canonical.find('\r') == std::string::npos;
		const bool unknown = read && parsed.unknownSections == asset.unknownSections;
		const bool dropped = read && parsed.toText() == canonical && index != std::string::npos;
		if (read && parsed.objects.size() == 2)
		{
			parsed.objects.front().position.x = 3.125f;
		}
		const auto edited = parsed.toText();
		const bool roundTrip = read && SceneAsset::fromText(edited, reopened, &error)
			&& reopened.objects.size() == 2 && reopened.objects.front().id == 2
			&& reopened.objects.front().position.x == 3.125f && reopened.objects.back().position.x == 0.125f
			&& reopened.toText() == edited && reopened.unknownSections == asset.unknownSections;
		const bool passed = order && unknown && dropped && roundTrip;
		reportLine("Scene asset export stats: canonicalOrder=" + yesNo(order)
			+ ", unknownSection=" + yesNo(unknown) + ", knownSectionUnknownKeyDropped=" + yesNo(dropped)
			+ ", editedRoundTrip=" + yesNo(roundTrip) + ", passed=" + yesNo(passed) + " " + error);
		if (!passed) GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
	}

	bool checkEditorProjection()
	{
		using namespace GLengine::Serialization;
		using namespace GL_EDITOR;
		SceneAsset asset;
		for (int id : {1, 2})
		{
			auto& light = asset.lights.emplace_back();
			light.id = id;
			light.className = "PointLight";
			light.rootPersistentId = "component:fixture:" + std::to_string(id);
			light.name = "Light " + std::to_string(id);
		}
		auto& camera = asset.cameras.emplace_back();
		camera.id = 1;
		camera.className = "PerspectiveCamera";
		camera.rootPersistentId = "component:fixture:camera";
		GLengine::World world("Projection");
		SceneAssetBuildContext build;
		build.loadPolicy = LoadPolicy::EditorStrict;
		std::string error;
		if (!SceneAssetWorldBuilder::build(asset, world, build, nullptr, &error)) return false;
		auto* level = world.getPersistentLevel();
		SelectionContext selection{};
		setSelectionGeneration(selection, sharedDocumentGeneration());
		std::vector<GLengine::Actor*> lights;
		for (const auto& actor : level->getActors())
		{
			auto* root = actor->getRootComponent();
			if (auto* light = dynamic_cast<GLengine::LightComponent*>(root))
			{
				lights.push_back(actor.get());
				selection.selectedComponents.push_back(light);
				light->getLight()->setIntensity(7.5f);
			}
		}
		syncViewportPosition(world, asset.cameras.front(), glm::vec3(8.25f, 0, 0));
		if (lights.size() != 2) return false;
		selection.kind = SelectionKind::Component;
		selection.selectedComponent = selection.selectedComponents.back();
		EditCommandStack stack;
		EditTransactionLog log;
		PendingBatchEdit pending;
		const BatchEditBridge bridge{ &stack, &log, &pending };
		stagePendingBatchField(bridge, selection, &world, true, BatchEditField::LightIntensity, glm::vec3(-1));
		const bool invalid = pending.active && !pending.valid;
		if (!level->removeActor(lights.back())) return false;
		selection.selectedComponents.clear();
		selection.selectedComponent = nullptr;
		selection.kind = SelectionKind::None;
		++selection.selectionVersion;
		const auto outcome = handleBatchSelectionChange(bridge, selection, &world, true);
		const bool safe = invalid && outcome == BatchEditOutcome::Discarded && !pending.active
			&& selection.selectedComponents.empty();
		EditorDocument doc(&log, &stack);
		doc.sceneAsset() = asset;
		doc.setRuntimeHooks([&](SceneAsset& candidate) {
			captureWorldTransformsIntoDocument(world, candidate);
			captureLightAndCameraFieldsIntoDocument(world, candidate);
		}, {}, {});
		selectComponent(selection, lights.front()->getRootComponent(), "Light 1");
		SceneAsset reloaded;
		const std::string file = "out/light_restore.scene";
		const bool restored = deleteEditorSelection(world, true, selection, stack, nullptr).ok
			&& doc.save(file, &error) && doc.sceneAsset().lights.empty()
			&& stack.undo() && doc.snapshot().lights.size() == 1
			&& doc.save(&error) && SceneAsset::read(file, reloaded, &error)
			&& reloaded.lights.size() == 1 && reloaded.lights.front().intensity == 7.5f
			&& reloaded.lights.front().rootPersistentId == "component:fixture:1";
		reportLine("Projection history: restoredAfterSave=" + yesNo(restored) + " " + error);
		captureWorldTransformsIntoDocument(world, asset);
		const auto captured = captureLightAndCameraFieldsIntoDocument(world, asset);
		const bool rows = asset.lights.size() == 1 && captured.lightsSynced == 1
			&& asset.lights.front().intensity == 7.5f && captured.camerasSynced == 1
			&& asset.cameras.front().position.x == 8.25f;
		reportLine("Projection checks: staleFrozenSelection=" + yesNo(safe) + ", typedRows=" + yesNo(rows));
		return safe && rows && restored;
	}

	void reportEditorCommands()
	{
		using namespace GL_EDITOR;
		using GLengine::Serialization::SceneAsset;
		GL_RUNTIME::RuntimeEditorLifecycleState state;
		auto& commands = state.editCommands();
		auto& doc = state.editorDocument();
		std::string error;
		glm::vec3 value{};
		const auto write = [&](const glm::vec3& v) { value = v; };
		const auto push = [&](float n)
		{
			return commands.push(std::make_unique<SetVec3Command>("change", SetVec3Command::Resolver{},
				write, value, glm::vec3(n))).ok;
		};
		const std::string path = "out/command_checkpoint.scene";
		const bool setup = doc.newDocument("checkpoint") && push(1) && doc.save(path, &error);
		const auto saved = commands.getSavedStateRevision();
		const bool branch = setup && !commands.isDirty() && commands.undo() && push(2)
			&& commands.getDepth() == 1 && commands.getStateRevision() != saved && commands.isDirty();
		const bool commandDirty = doc.isDirty();
		state.reconcileDirtyAfterCommandStackChange();
		const auto serial = commands.getOperationSerial();
		const auto revision = commands.getStateRevision();
		const auto before = doc.sceneAsset().toText();
		const auto recent = doc.recentPaths();
		bool preview = true;
		int published = 0;
		doc.setRuntimeHooks([&](SceneAsset& candidate) { candidate.name = "projected"; },
			[](SceneAsset&, std::string* reason)
			{
				if (reason) *reason = "rejected by editor";
				return false;
			}, [&]() { return preview; }, [&](const SceneAsset& committed)
			{
				if (committed.name == "projected" && doc.isClean()) ++published;
			});
		EditorAutosaveConfig config{};
		config.autosaveDirectory = "out/command_autosave";
		config.secondsBetweenAutosaves = 0;
		EditorAutosave autosave(config);
		autosave.clearAutosave(doc);
		autosave.tick(doc, state.editTransactions(), 10.0);
		const bool skips = doc.isDirty() && !autosave.hasAutosave(doc);
		preview = false;
		autosave.tick(doc, state.editTransactions(), 11.0);
		SceneAsset autosaved;
		const bool projected = SceneAsset::read(autosave.autosavePathFor(doc), autosaved, &error)
			&& autosaved.name == "projected" && doc.isDirty();
		autosave.clearAutosave(doc);
		// A regular file cannot be the parent of a second scene, even as administrator.
		const auto fail = performSaveAs(doc, path + "/blocked.scene");
		const bool io = !fail.ok && !fail.error.empty() && doc.sceneAsset().toText() == before
			&& doc.path() == path && doc.recentPaths() == recent && doc.isDirty()
			&& commands.isDirty() && commands.getSavedStateRevision() == saved
			&& commands.getOperationSerial() == serial && commands.getStateRevision() == revision;
		const auto rejected = performOpenDocument(doc, path, UnsavedDecision::Discard);
		const bool guarded = !rejected.ok && rejected.error == "rejected by editor"
			&& doc.sceneAsset().toText() == before && doc.isDirty() && commands.getDepth() == 1;
		// A blocked staging path must leave the previously saved file readable.
		const auto temp = path + ".tmp";
		const bool blocked = std::filesystem::create_directory(temp);
		const auto blockedSave = performSave(doc);
		if (blocked) std::filesystem::remove(temp);
		SceneAsset original;
		const bool diskPreserved = blocked && published == 0 && !blockedSave.ok && doc.isDirty() && commands.isDirty()
			&& SceneAsset::read(path, original, &error) && original.name == "checkpoint";
		const bool retry = performSave(doc).ok && published == 1 && doc.sceneAsset().name == "projected"
			&& !doc.isDirty() && !commands.isDirty() && commands.undo() && value.x == 0
			&& commands.redo() && !commands.isDirty() && value.x == 2;
		EditGesture gesture(commands);
		const bool merge = gesture.beginGesture("change", {}, write, value).ok
			&& gesture.updateGesture(glm::vec3(3)).ok && gesture.updateGesture(glm::vec3(4)).ok
			&& gesture.endGesture().ok && commands.getDepth() == 2 && commands.isDirty()
			&& commands.undo() && value.x == 2 && !commands.isDirty() && commands.redo();
		commands.setCommandLimit(1);
		const bool trim = push(5) && commands.getDepth() == 1 && commands.undo()
			&& commands.isDirty() && value.x == 4 && !commands.canUndo();
		const auto makeStep = [&](float n)
		{
			return std::make_unique<SetVec3Command>("step", SetVec3Command::Resolver{}, write, value, glm::vec3(n));
		};
		commands.beginTransaction();
		const bool transacting = !commands.push(makeStep(7)).ok && value.x == 4;
		commands.endTransaction();
		auto composite = std::make_unique<CompositeCommand>();
		composite->add(makeStep(6));
		composite->add(std::make_unique<SetVec3Command>("reject", SetVec3Command::Resolver{},
			[](const glm::vec3&) { throw 1; }, value, glm::vec3(7)));
		const auto beforeFailure = commands.getStateRevision();
		const auto beforeSerial = commands.getOperationSerial();
		const auto failed = commands.push(std::move(composite));
		const bool unchanged = !failed.ok && commands.getStateRevision() == beforeFailure
			&& commands.getOperationSerial() == beforeSerial;
		const bool partial = !failed.ok && failed.rolledBack && failed.failedIndex == 1
			&& value.x == 4 && commands.getStateRevision() == beforeFailure;
		const bool projection = checkEditorProjection();
		const bool passed = transacting && partial && unchanged && commandDirty && projection && branch && skips && projected && io && guarded && diskPreserved && retry && merge && trim;
		reportLine("Editor commands stats: branchSameDepthDirty=" + yesNo(branch)
			+ ", transactingBlocked=" + yesNo(transacting) + ", compositePartialFailure=" + yesNo(partial)
			+ ", executeFailureNoRevisionBump=" + yesNo(unchanged)
			+ ", commandDirty=" + yesNo(commandDirty)
			+ ", projection=" + yesNo(projection)
			+ ", autosaveSkipsPreview=" + yesNo(skips) + ", autosaveProjection=" + yesNo(projected)
			+ ", writeFailureRollback=" + yesNo(io) + ", failedOpenPreserved=" + yesNo(guarded)
			+ ", diskPreserved=" + yesNo(diskPreserved)
			+ ", retryUndoRedo=" + yesNo(retry) + ", mergeAfterSave=" + yesNo(merge)
			+ ", trimSavepoint=" + yesNo(trim) + ", passed=" + yesNo(passed));
		if (!passed) GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
	}
