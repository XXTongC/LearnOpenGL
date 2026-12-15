// ISS-E42. Run inside reportEditorBatchEdit's persistence fixture after save.
{
	using GLengine::Serialization::SceneAssetBinaryArchive;
	using GL_EDITOR::BatchEditField;
	using GL_EDITOR::BatchEditOutcome;
	using GL_EDITOR::BatchTransformTarget;

	const glm::vec3 editedLocation(1.5f, 2.5f, 3.5f);
	const auto checkLiveValues = [&](GLengine::World& targetWorld, std::size_t depth, bool initializeMirrors)
	{
		for (bool second : { false, true })
		{
			const std::string suffix = second ? " B" : " A";
			auto* mesh = findComponent(targetWorld, "Persist Mesh" + suffix, static_cast<MeshComponent*>(nullptr));
			auto* light = findComponent(targetWorld, "Persist Light" + suffix, static_cast<LightComponent*>(nullptr));
			auto* camera = findComponent(targetWorld, "Persist Camera" + suffix, static_cast<CameraComponent*>(nullptr));
			const glm::vec3 location = depth >= 1 ? editedLocation : glm::vec3(second ? 5.0f : 0.0f, 0.0f, 0.0f);
			const float intensity = depth >= 2 ? 4.5f : (second ? 3.0f : 2.0f);
			const float fov = depth >= 3 ? 70.0f : (second ? 60.0f : 45.0f);
			// As with the text rebuild, the builder restores the authoritative
			// component transform. Initialize the render mirror once on reopen.
			if (!mesh || !light || !camera || !engineVecNear(mesh->getRelativeTransform().location, location)
				|| (initializeMirrors && !GL_EDITOR::syncLegacyRenderMirror(*mesh, mesh->getRelativeTransform()))
				|| !mirrorMatches(mesh->getMesh(), *mesh)
				|| !near(GL_EDITOR::readLightFieldSnapshot(*light).intensity, intensity)
				|| !near(GL_EDITOR::readCameraFieldSnapshot(*camera).fov, fov))
			{
				return false;
			}
		}
		return true;
	};

	const std::string binaryPath = probePath + ".bin";
	std::string binaryError;
	SceneAsset binaryAsset{};
	GLengine::World binaryWorld("Batch Edit Binary Reopen");
	SceneAssetBuildStats binaryStats{};
	batchBinaryReopenOk = locCommitted && lightCommitted && fovCommitted
		&& SceneAssetBinaryArchive::writeFile(asset, binaryPath, &binaryError)
		&& SceneAssetBinaryArchive::isBinaryFile(binaryPath)
		&& SceneAssetBinaryArchive::readFile(binaryPath, binaryAsset, &binaryError)
		&& binaryAsset == asset
		&& SceneAssetWorldBuilder::build(binaryAsset, binaryWorld, persistBuildContext, &binaryStats, &binaryError)
		&& checkLiveValues(binaryWorld, 3, true);
	if (!batchBinaryReopenOk)
	{
		reportLine("Batch binary rebuild failed [" + binaryError + "]");
	}

	// Replay only the commands, just as the coordinator does. Replaying the
	// transaction log as well would write each value twice.
	const auto savedRevision = persistStack.getSavedStateRevision();
	const auto savedSerial = persistStack.getOperationSerial();
	const auto checkHistory = [&](std::size_t depth)
	{
		return persistStack.getDepth() == depth && persistStack.getRedoDepth() == 3u - depth
			&& persistStack.getSavedStateRevision() == savedRevision
			&& (persistStack.getStateRevision() == savedRevision) == (depth == 3)
			&& persistStack.isDirty() == (depth != 3) && document.isDirty() == (depth != 3)
			&& persistTransactions.getDepth() == 3u && document.savedDepth() == 3u
			&& checkLiveValues(persistWorld, depth, false);
	};
	batchUndoRedoAfterSaveOk = saved && checkHistory(3);
	for (std::size_t step = 1; step <= 6 && batchUndoRedoAfterSaveOk; ++step)
	{
		const bool replayed = step <= 3 ? persistStack.undo() : persistStack.redo();
		persistState.reconcileDirtyAfterCommandStackChange();
		batchUndoRedoAfterSaveOk = replayed && persistStack.getOperationSerial() == savedSerial + step
			&& checkHistory(step <= 3 ? 3 - step : step - 3);
	}

	// A late callback must leave even the current field's outcome intact.
	// Re-use the same field so comparing field names alone cannot pass.
	const auto stageFov = [&](float value)
	{
		return GL_EDITOR::stagePendingBatchField(persistBridge, cameraSelection, &persistWorld, true,
			BatchEditField::CameraFov, glm::vec3(value, 0.0f, 0.0f)) == BatchEditOutcome::Staged;
	};
	const bool oldStaged = stageFov(55.0f);
	const auto oldEpoch = persistPending.fieldEpoch;
	const bool restaged = GL_EDITOR::discardPendingBatchEdit(persistBridge) && stageFov(65.0f);
	const auto activeEpoch = persistPending.fieldEpoch;
	const int rejected = persistPending.staleCallbackCount;
	const auto serialBeforeCallback = persistStack.getOperationSerial();
	const auto revisionBeforeCallback = persistTransactions.getStateRevision();
	batchStaleDuringEditOk = oldStaged && restaged && oldEpoch != activeEpoch
		&& GL_EDITOR::finishPendingBatchField(persistBridge, oldEpoch) == BatchEditOutcome::Stale
		&& persistPending.staleCallbackCount == rejected + 1 && persistPending.active
		&& persistPending.fieldEpoch == activeEpoch && persistPending.lastOutcome == BatchEditOutcome::Staged
		&& persistPending.valid && persistPending.changed && near(persistPending.requestedValue.x, 65.0f)
		&& persistStack.getOperationSerial() == serialBeforeCallback
		&& persistTransactions.getStateRevision() == revisionBeforeCallback
		&& checkLiveValues(persistWorld, 3, false);
	GL_EDITOR::discardPendingBatchEdit(persistBridge);

	// selection-design §1. Entering 0 on a mixed X is an explicit edit.
	// Y stays mixed and Z stays common, even across a single undo/redo.
	const Transform originalB = meshCompB->getRelativeTransform();
	const Transform originalA = meshCompA->getRelativeTransform();
	Transform distinctB = originalB;
	distinctB.location = Vector3{ 9.0f, 4.0f, originalA.location.z };
	GL_EDITOR::SelectionContext axisSelection{};
	axisSelection.documentGeneration = persistGeneration;
	GL_EDITOR::selectObject(axisSelection, meshMirrorA);
	GL_EDITOR::toggleObjectSelection(axisSelection, meshMirrorB);
	const bool prepared = GL_EDITOR::applySceneComponentRelativeTransform(*meshCompB, distinctB);
	const auto fields = GL_EDITOR::buildBatchEditFields(collectFor(axisSelection));
	const auto* locationView = findFieldView(fields, BatchEditField::Location);
	const auto axisValuesMatch = [&]()
	{
		return engineVecNear(meshCompA->getRelativeTransform().location,
				glm::vec3(0.0f, originalA.location.y, originalA.location.z))
			&& engineVecNear(meshCompB->getRelativeTransform().location, glm::vec3(0.0f, 4.0f, originalA.location.z))
			&& mirrorMatches(meshMirrorA, *meshCompA) && mirrorMatches(meshMirrorB, *meshCompB);
	};
	batchAxisEditOk = prepared && locationView && locationView->mixedAxes.x
		&& locationView->mixedAxes.y && !locationView->mixedAxes.z
		&& GL_EDITOR::stagePendingBatchField(bridge, axisSelection, &world, true,
			BatchEditField::Location, glm::vec3(0.0f), 0) == BatchEditOutcome::Staged
		&& GL_EDITOR::finishPendingBatchField(bridge, pending.fieldEpoch) == BatchEditOutcome::Committed
		&& stack.getDepth() == 1 && transactions.getDepth() == 1 && axisValuesMatch()
		&& stack.undo() && GL_EDITOR::relativeTransformsEqual(meshCompA->getRelativeTransform(), originalA, eps)
		&& GL_EDITOR::relativeTransformsEqual(meshCompB->getRelativeTransform(), distinctB, eps)
		&& stack.redo() && axisValuesMatch();
	resetSession();
	GL_EDITOR::applySceneComponentRelativeTransform(*meshCompA, originalA);
	GL_EDITOR::applySceneComponentRelativeTransform(*meshCompB, originalB);

	// While undo restores C, remove B. A must still roll back. A subsequent
	// redo must refuse the missing B and undo the partial write to A.
	GLengine::World releaseWorld("Batch Release During Undo");
	auto* releaseLevel = releaseWorld.getPersistentLevel();
	if (!releaseLevel)
	{
		releaseLevel = &releaseWorld.createPersistentLevel();
	}
	std::vector<BatchTransformTarget> targets;
	for (const char* id : { "A", "B", "C" })
	{
		Actor& actor = releaseLevel->spawnActor<Actor>(id);
		auto& root = actor.createComponent<SceneComponent>(id);
		actor.setRootComponent(&root);
		root.setPersistentId(id);
		const Transform before = root.getRelativeTransform();
		Transform after = before;
		after.location.x = 8.0f;
		targets.push_back({ id, id, &root, before, after, root.getObjectId() });
	}
	bool undoing = false;
	bool removed = false;
	std::string restored;
	const auto releaseWriter = [&](SceneComponent& component, const Transform& transform)
	{
		if (undoing)
		{
			restored += component.getPersistentId();
			if (component.getPersistentId() == "C")
			{
				removed = releaseLevel->removeActor(targets[1].fallback->getOwner());
			}
		}
		component.setRelativeTransform(transform);
		return true;
	};
	GL_EDITOR::EditCommandStack releaseStack{};
	const bool pushed = releaseStack.push(std::make_unique<GL_EDITOR::EditorBatchSetRelativeTransformCommand>(
		"Release during undo", &releaseWorld, persistGeneration, targets, releaseWriter)).ok;
	undoing = true;
	const bool undone = pushed && releaseStack.undo();
	undoing = false;
	const auto restoredValues = [&]()
	{
		return GL_EDITOR::relativeTransformsEqual(targets[0].fallback->getRelativeTransform(), targets[0].before, eps)
			&& GL_EDITOR::relativeTransformsEqual(targets[2].fallback->getRelativeTransform(), targets[2].before, eps);
	};
	const auto serial = releaseStack.getOperationSerial();
	batchReleaseDuringUndoOk = undone && removed && restored == "CA" && restoredValues()
		&& !releaseStack.redo() && restoredValues() && !releaseStack.isDirty()
		&& !releaseStack.canUndo() && releaseStack.canRedo() && releaseStack.getOperationSerial() == serial;

	// Simulate a removed ID-less target using live storage from another
	// World, then simulate a recycled address with a different object ID.
	const auto rejectsFallback = [&](SceneComponent* fallback, std::uint64_t objectId)
	{
		auto stale = targets.front();
		stale.fallback = fallback;
		stale.objectId = objectId;
		stale.persistentId.clear();
		bool wrote = false;
		GL_EDITOR::EditorBatchSetRelativeTransformCommand command(
			"Released fallback", &releaseWorld, persistGeneration, { stale },
			[&](SceneComponent&, const Transform&) { wrote = true; return true; });
		return command.undoChecked() && !command.apply().ok && !wrote;
	};
	batchReleaseDuringUndoOk = batchReleaseDuringUndoOk
		&& rejectsFallback(plainComp, plainComp->getObjectId())
		&& rejectsFallback(targets[0].fallback, targets[1].objectId);
}
