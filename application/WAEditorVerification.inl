// World-authority plan, EDITOR track: W1 (identity / permission table) + W2
// (single write path: direct setters -> commands, snapshot, gizmo, batches).
// Requirements: world-authority/docs/06-verification.md V01-V04 editor parts,
// V13-V15 editor parts. Owner: e41-impl. Runs inside reportWorldAuthority
// (anonymous namespace of RuntimeSceneGeometrySourceVerification.cpp, after all
// editor inl files): reportLine / yesNo / GL_EDITOR / GLengine are available.
//
// Contract: print exactly one "World authority editor stats: ..." line whose
// last fields are ", passed=yes" or ", passed=no", return that boolean, and call
// GL_RUNTIME::RuntimeVerificationOutcome::markFailed() when false.
//
// The checks exercise the real types added for W1/W2 (WorldIndex, the object
// transform route, buildWorldObjectTransformPropertySchema and the command
// aware snapshot apply); they are not mirrored flags.
bool reportWAEditor(GLframework::AppRuntimeContext& context)
{
	(void)context;
	using GL_EDITOR::DocumentGeneration;
	using GL_EDITOR::EditCommandStack;
	using GL_EDITOR::PropertyBuilder;
	using GL_EDITOR::PropertyDescriptor;
	using GL_EDITOR::PropertyKind;
	using GL_EDITOR::WorldCommitStamp;
	using GL_EDITOR::WorldEntityKind;
	using GL_EDITOR::WorldIndex;
	using GL_EDITOR::WorldKey;
	using GL_EDITOR::WorldObjectField;
	using GL_EDITOR::WorldObjectTransformRoute;
	using GL_EDITOR::WorldObjectWriteResult;
	using GL_EDITOR::WorldPickStamp;
	using GL_EDITOR::WorldResolvedTarget;
	using GL_EDITOR::WorldResolveOutcome;

	const DocumentGeneration generation = GL_EDITOR::sharedDocumentGeneration();
	const auto near = [](float left, float right, float epsilon = 1.0e-4f) -> bool
	{
		const float delta = left > right ? left - right : right - left;
		return delta <= epsilon;
	};
	const auto matricesNear = [&near](const glm::mat4& left, const glm::mat4& right) -> bool
	{
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				if (!near(left[column][row], right[column][row], 1.0e-4f))
				{
					return false;
				}
			}
		}
		return true;
	};
	const auto findActorByNameInWorld = [](const GLengine::World& world, const std::string& name) -> GLengine::Actor*
	{
		GLengine::Level* level = world.getPersistentLevel();
		if (level == nullptr)
		{
			return nullptr;
		}
		for (const auto& actorPtr : level->getActors())
		{
			if (actorPtr != nullptr && actorPtr->getName() == name)
			{
				return actorPtr.get();
			}
		}
		return nullptr;
	};
	const auto findVec3Property = [](const PropertyBuilder& schema, const std::string& label, PropertyKind kind) -> const PropertyDescriptor*
	{
		for (const PropertyDescriptor& descriptor : schema.getProperties())
		{
			if (descriptor.label == label && descriptor.kind == kind)
			{
				return &descriptor;
			}
		}
		return nullptr;
	};

	// =====================================================================
	// W1: stable identity index, permission table, commit/revision/generation
	// gating and delete+undo restore (V01/V02).
	// =====================================================================
	bool identityIndexOk = false;
	bool sameNameDistinctIdOk = false;
	bool readOnlyTableOk = false;
	bool unmappedAmbiguousOk = false;
	bool commitRevisionOk = false;
	bool stalePickRejectedOk = false;
	bool generationScopedOk = false;
	{
		GLengine::World waWorld("WA Editor Identity Probe World");
		GLengine::Level* waLevel = waWorld.getPersistentLevel();
		if (waLevel != nullptr)
		{
			const std::string twinAActorId = "actor:editor-created:wa-probe:twin-a";
			const std::string twinARootId = "component:editor-created:wa-probe:twin-a:root";
			const std::string twinBActorId = "actor:editor-created:wa-probe:twin-b";
			const std::string twinBRootId = "component:editor-created:wa-probe:twin-b:root";
			const std::string sharedAActorId = "actor:editor-created:wa-probe:shared-a";
			const std::string sharedARootId = "component:editor-created:wa-probe:shared-a:root";
			const std::string sharedBActorId = "actor:editor-created:wa-probe:shared-b";
			const std::string sharedBRootId = "component:editor-created:wa-probe:shared-b:root";
			const std::string plainActorId = "actor:editor-created:wa-probe:plain";
			const std::string plainRootId = "component:editor-created:wa-probe:plain:root";
			const std::string unmappedActorId = "actor:editor-created:wa-probe:unmapped";
			const std::string unmappedRootId = "component:editor-created:wa-probe:unmapped:root";

			const std::shared_ptr<GLframework::Object> objA = std::make_shared<GLframework::Object>();
			const std::shared_ptr<GLframework::Object> objB = std::make_shared<GLframework::Object>();
			const std::shared_ptr<GLframework::Object> sharedObj = std::make_shared<GLframework::Object>();
			const std::shared_ptr<GLframework::Object> strayObj = std::make_shared<GLframework::Object>();

			const auto spawnLegacyHost = [waLevel](
				const std::string& actorName,
				const std::string& actorPersistentId,
				const std::string& rootPersistentId,
				const std::shared_ptr<GLframework::Object>& object
			) -> GLengine::Actor&
			{
				GLengine::Actor& actor = waLevel->spawnActor<GLengine::Actor>(actorName);
				GLengine::LegacyObjectComponent& legacy = actor.createComponent<GLengine::LegacyObjectComponent>(object, actorName + " Root");
				legacy.setPersistentId(rootPersistentId);
				actor.setRootComponent(&legacy);
				actor.setPersistentId(actorPersistentId);
				return actor;
			};
			GLengine::Actor& twinA = spawnLegacyHost("Twin", twinAActorId, twinARootId, objA);
			GLengine::Actor& twinB = spawnLegacyHost("Twin", twinBActorId, twinBRootId, objB);
			GLengine::Actor& sharedA = spawnLegacyHost("Shared A", sharedAActorId, sharedARootId, sharedObj);
			GLengine::Actor& sharedB = spawnLegacyHost("Shared B", sharedBActorId, sharedBRootId, sharedObj);
			(void)sharedA;
			(void)sharedB;
			GLengine::Actor& plainActor = waLevel->spawnActor<GLengine::Actor>("Plain Actor");
			GLengine::SceneComponent& plainRoot = plainActor.createComponent<GLengine::SceneComponent>("Plain Root");
			plainRoot.setPersistentId(plainRootId);
			plainActor.setRootComponent(&plainRoot);
			plainActor.setPersistentId(plainActorId);
			GLengine::Actor& unmappedActor = waLevel->spawnActor<GLengine::Actor>("Unmapped Root Actor");
			GLengine::SceneComponent& unmappedRoot = unmappedActor.createComponent<GLengine::SceneComponent>("Unmapped Root");
			unmappedRoot.setPersistentId(unmappedRootId);
			unmappedActor.setRootComponent(&unmappedRoot);
			unmappedActor.setPersistentId(unmappedActorId);
			(void)plainRootId;
			(void)unmappedRootId;

			EditCommandStack waStack{};
			const WorldCommitStamp commitBefore = GL_EDITOR::makeWorldCommitStamp(generation, &waStack);
			const GL_EDITOR::WorldSessionAccess accessEditable = GL_EDITOR::makeWorldSessionAccess(true, GL_EDITOR::WorldSceneOrigin::Document, true);
			const WorldIndex indexBefore = WorldIndex::build(waWorld, commitBefore, accessEditable);

			WorldResolvedTarget resolvedTwinA{};
			const bool resolveTwinA = indexBefore.resolve(WorldKey{ generation, WorldEntityKind::Actor, twinAActorId }, &resolvedTwinA) == WorldResolveOutcome::Hit
				&& resolvedTwinA.actor == &twinA;
			WorldKey keyA{};
			WorldKey keyB{};
			const bool mapA = indexBefore.keyForObject(objA.get(), &keyA) && keyA.generation == generation
				&& keyA.kind == WorldEntityKind::Component && keyA.persistentId == twinARootId;
			const bool mapB = indexBefore.keyForObject(objB.get(), &keyB) && keyB.generation == generation
				&& keyB.kind == WorldEntityKind::Component && keyB.persistentId == twinBRootId;
			const WorldPickStamp pickBefore = GL_EDITOR::makeWorldPickStamp(commitBefore, 10, "editor-scene");
			WorldResolvedTarget pickTwinA{};
			WorldResolvedTarget pickTwinB{};
			const bool pickA = indexBefore.fromPick(objA.get(), pickBefore, &pickTwinA) == WorldResolveOutcome::Hit
				&& pickTwinA.actor == &twinA && pickTwinA.component == twinA.getRootComponent();
			const bool pickB = indexBefore.fromPick(objB.get(), pickBefore, &pickTwinB) == WorldResolveOutcome::Hit
				&& pickTwinB.actor == &twinB && pickTwinB.component == twinB.getRootComponent();
			const bool sameName = twinA.getName() == "Twin" && twinB.getName() == "Twin" && twinA.getName() == twinB.getName();
			const bool distinctIds = twinAActorId != twinBActorId && twinARootId != twinBRootId
				&& pickTwinA.key.persistentId == twinARootId && pickTwinB.key.persistentId == twinBRootId
				&& pickTwinA.key.persistentId != pickTwinB.key.persistentId;
			identityIndexOk = indexBefore.built() && indexBefore.entryCount() == 12 && resolveTwinA && mapA && mapB;
			sameNameDistinctIdOk = sameName && distinctIds && pickA && pickB;

			// V01: non-editable session still resolves (viewable) but reports ReadOnly.
			const GL_EDITOR::WorldSessionAccess readOnlyAccess = GL_EDITOR::makeWorldSessionAccess(false, GL_EDITOR::WorldSceneOrigin::Document, true);
			const WorldIndex readOnlyIndex = WorldIndex::build(waWorld, commitBefore, readOnlyAccess);
			WorldResolvedTarget readOnlyTarget{};
			const bool readOnlyAccessOutcome = readOnlyIndex.access(WorldKey{ generation, WorldEntityKind::Component, twinARootId }, &readOnlyTarget) == WorldResolveOutcome::ReadOnly
				&& readOnlyTarget.actor == &twinA;
			const bool readOnlyPickOutcome = readOnlyIndex.fromPick(objA.get(), pickBefore, nullptr) == WorldResolveOutcome::ReadOnly;
			const bool readOnlyResolveHit = readOnlyIndex.resolve(WorldKey{ generation, WorldEntityKind::Actor, twinAActorId }, nullptr) == WorldResolveOutcome::Hit;
			const bool nonEditableRole = !readOnlyAccess.editable && readOnlyAccess.reason == "World is read-only"
				&& readOnlyAccess.origin == GL_EDITOR::WorldSceneOrigin::Document;
			readOnlyTableOk = readOnlyAccessOutcome && readOnlyPickOutcome && readOnlyResolveHit && nonEditableRole;

			// V02: unmapped render object -> Miss; one render object claimed by two entities -> Invalid.
			WorldKey strayKey{};
			const bool strayUnmapped = !indexBefore.keyForObject(strayObj.get(), &strayKey)
				&& indexBefore.fromPick(strayObj.get(), pickBefore, nullptr) == WorldResolveOutcome::Miss;
			WorldKey sharedKey{};
			const bool sharedRejected = indexBefore.isObjectSerialAmbiguous(sharedObj.get())
				&& !indexBefore.keyForObject(sharedObj.get(), &sharedKey)
				&& indexBefore.fromPick(sharedObj.get(), pickBefore, nullptr) == WorldResolveOutcome::Invalid;
			unmappedAmbiguousOk = strayUnmapped && sharedRejected && indexBefore.ambiguousCount() == 0;

			// A committed edit advances the world commit stamp; old pick frames and old generations are stale.
			GLengine::SceneComponent* twinARoot = twinA.getRootComponent();
			if (twinARoot != nullptr)
			{
				const GLengine::Transform beforeMove = twinARoot->getRelativeTransform();
				GLengine::Transform afterMove = beforeMove;
				afterMove.location = GLengine::Vector3{ 2.0f, 0.0f, 0.0f };
				std::unique_ptr<GL_EDITOR::EditCommand> moveCommand = GL_EDITOR::makeSetRelativeTransformCommand(
					*twinARoot,
					generation,
					GL_EDITOR::RelativeTransformField::Location,
					beforeMove,
					afterMove
				);
				const GL_EDITOR::CommandApplyResult pushed = waStack.push(std::move(moveCommand));
				const WorldCommitStamp commitAfter = GL_EDITOR::makeWorldCommitStamp(generation, &waStack);
				const WorldIndex indexAfter = WorldIndex::build(waWorld, commitAfter, accessEditable);
				const WorldPickStamp pickAfter = GL_EDITOR::makeWorldPickStamp(commitAfter, 10, "editor-scene");
				WorldResolvedTarget afterTarget{};
				const bool afterResolve = indexAfter.resolve(WorldKey{ generation, WorldEntityKind::Actor, twinAActorId }, &afterTarget) == WorldResolveOutcome::Hit
					&& afterTarget.actor == &twinA;
				const bool commitAdvanced = pushed.ok && commitAfter.generation == generation
					&& commitAfter.stateRevision != commitBefore.stateRevision;
				commitRevisionOk = commitAdvanced
					&& indexBefore.matchesCommit(commitAfter) == false
					&& indexAfter.matchesCommit(commitAfter) == true
					&& afterResolve
					&& indexAfter.fromPick(objA.get(), pickAfter, nullptr) == WorldResolveOutcome::Hit;
				stalePickRejectedOk = indexAfter.fromPick(objA.get(), pickBefore, nullptr) == WorldResolveOutcome::Stale
					&& indexBefore.fromPick(objA.get(), pickAfter, nullptr) == WorldResolveOutcome::Stale
					&& indexBefore.fromPick(objA.get(), pickBefore, nullptr) == WorldResolveOutcome::Hit;

				const WorldKey oldGenerationKey{ generation + 1, WorldEntityKind::Component, twinARootId };
				const WorldCommitStamp oldGenerationCommit = GL_EDITOR::makeWorldCommitStamp(generation + 1, &waStack);
				const WorldPickStamp oldGenerationPick = GL_EDITOR::makeWorldPickStamp(oldGenerationCommit, 10, "editor-scene");
				generationScopedOk = indexAfter.resolve(oldGenerationKey, nullptr) == WorldResolveOutcome::Stale
					&& indexAfter.fromPick(objA.get(), oldGenerationPick, nullptr) == WorldResolveOutcome::Stale
					&& indexAfter.fromPick(objA.get(), pickAfter, nullptr) == WorldResolveOutcome::Hit;
				(void)waStack.undo();
			}
		}
	}

	// V02: delete the entity, then undo: the same logical persistent id is
	// restored, old pick frames stay stale, and an older command re-resolves
	// the restored target by persistent id.
	bool deleteUndoIdentityOk = false;
	{
		GLengine::World delWorld("WA Editor Delete Undo Probe World");
		GLengine::Level* delLevel = delWorld.getPersistentLevel();
		if (delLevel != nullptr)
		{
			const std::string originActorId = "actor:editor-created:wa-probe:delete-origin";
			const std::string originRootId = "component:editor-created:wa-probe:delete-origin:root";
			const std::shared_ptr<GLframework::Object> objD = std::make_shared<GLframework::Object>();
			GLengine::Actor& origin = delLevel->spawnActor<GLengine::Actor>("Delete Origin");
			GLengine::LegacyObjectComponent& originRoot = origin.createComponent<GLengine::LegacyObjectComponent>(objD, "Delete Origin Root");
			originRoot.setPersistentId(originRootId);
			origin.setRootComponent(&originRoot);
			origin.setPersistentId(originActorId);

			EditCommandStack delStack{};
			const GL_EDITOR::WorldSessionAccess delAccess = GL_EDITOR::makeWorldSessionAccess(true, GL_EDITOR::WorldSceneOrigin::Document, true);
			const GLengine::Transform beforeMove = originRoot.getRelativeTransform();
			GLengine::Transform afterMove = beforeMove;
			afterMove.location = GLengine::Vector3{ 7.0f, 0.0f, 0.0f };
			std::unique_ptr<GL_EDITOR::EditCommand> oldMoveCommand = GL_EDITOR::makeSetRelativeTransformCommand(
				originRoot,
				generation,
				GL_EDITOR::RelativeTransformField::Location,
				beforeMove,
				afterMove
			);
			const GL_EDITOR::CommandApplyResult pushedOld = delStack.push(std::move(oldMoveCommand));
			const WorldCommitStamp commitBeforeDelete = GL_EDITOR::makeWorldCommitStamp(generation, &delStack);
			const WorldIndex indexBeforeDelete = WorldIndex::build(delWorld, commitBeforeDelete, delAccess);
			const WorldPickStamp pickBeforeDelete = GL_EDITOR::makeWorldPickStamp(commitBeforeDelete, 5, "editor-scene");
			const bool pickBeforeHit = indexBeforeDelete.fromPick(objD.get(), pickBeforeDelete, nullptr) == WorldResolveOutcome::Hit;

			std::string error;
			std::unique_ptr<GL_EDITOR::EditCommand> deleteCommand = GL_EDITOR::makeDeleteEditorActorCommand(delWorld, generation, origin, nullptr, &error);
			bool deleteOk = false;
			if (deleteCommand)
			{
				const GL_EDITOR::CommandApplyResult appliedDelete = delStack.push(std::move(deleteCommand));
				deleteOk = appliedDelete.ok;
			}
			const WorldCommitStamp commitAfterDelete = GL_EDITOR::makeWorldCommitStamp(generation, &delStack);
			const WorldIndex indexAfterDelete = WorldIndex::build(delWorld, commitAfterDelete, delAccess);
			const WorldPickStamp pickAfterDelete = GL_EDITOR::makeWorldPickStamp(commitAfterDelete, 5, "editor-scene");
			const bool goneChecks = deleteOk
				&& GL_EDITOR::findEditorActorByPersistentId(delWorld, originActorId) == nullptr
				&& indexAfterDelete.resolve(WorldKey{ generation, WorldEntityKind::Actor, originActorId }, nullptr) == WorldResolveOutcome::Miss
				&& indexAfterDelete.fromPick(objD.get(), pickBeforeDelete, nullptr) == WorldResolveOutcome::Stale
				&& indexAfterDelete.fromPick(objD.get(), pickAfterDelete, nullptr) == WorldResolveOutcome::Miss
				&& indexBeforeDelete.matchesCommit(commitAfterDelete) == false;

			const bool undoDelete = delStack.undo();
			GLengine::Actor* restored = GL_EDITOR::findEditorActorByPersistentId(delWorld, originActorId);
			const WorldCommitStamp commitAfterUndo = GL_EDITOR::makeWorldCommitStamp(generation, &delStack);
			const WorldIndex indexAfterUndo = WorldIndex::build(delWorld, commitAfterUndo, delAccess);
			const WorldPickStamp pickAfterUndo = GL_EDITOR::makeWorldPickStamp(commitAfterUndo, 5, "editor-scene");
			WorldResolvedTarget restoredTarget{};
			const bool restoredChecks = undoDelete && restored != nullptr
				&& restored->getName() == "Delete Origin"
				&& restored->getRootComponent() != nullptr
				&& restored->getRootComponent()->getPersistentId() == originRootId
				&& indexAfterUndo.resolve(WorldKey{ generation, WorldEntityKind::Actor, originActorId }, &restoredTarget) == WorldResolveOutcome::Hit
				&& restoredTarget.actor == restored
				&& indexAfterUndo.fromPick(objD.get(), pickAfterUndo, nullptr) == WorldResolveOutcome::Hit
				&& indexAfterUndo.fromPick(objD.get(), pickBeforeDelete, nullptr) == WorldResolveOutcome::Stale;
			const bool restoredAtSeven = restored != nullptr && restored->getRootComponent() != nullptr
				&& near(restored->getRootComponent()->getRelativeTransform().location.x, 7.0f);
			const bool oldCommandUndo = delStack.undo()
				&& restored != nullptr && restored->getRootComponent() != nullptr
				&& near(restored->getRootComponent()->getRelativeTransform().location.x, 0.0f)
				&& near(restored->getRootComponent()->getRelativeTransform().location.y, 0.0f)
				&& near(restored->getRootComponent()->getRelativeTransform().location.z, 0.0f);
			const bool oldCommandRedo = delStack.redo()
				&& restored != nullptr && restored->getRootComponent() != nullptr
				&& near(restored->getRootComponent()->getRelativeTransform().location.x, 7.0f);
			deleteUndoIdentityOk = pushedOld.ok && pickBeforeHit && goneChecks && restoredChecks
				&& restoredAtSeven && oldCommandUndo && oldCommandRedo;
		}
	}

	// =====================================================================
	// W2: single write path. Inspector Object fields go through the owning
	// World SceneComponent + one command per edit; direct Object setters are
	// read-only fallbacks that cannot move the authority or the history.
	// =====================================================================
	bool routeEditableOk = false;
	bool inspectorSchemaOk = false;
	bool singleWritePathOk = false;
	bool objectOnlyIsolationOk = false;
	bool nonFiniteRejectedOk = false;
	bool readOnlyRouteOk = false;
	bool unmappedRouteOk = false;
	bool staleRouteRejectedOk = false;
	bool snapshotCommandOk = false;
	bool snapshotDirtyPreservedOk = false;
	bool snapshotNonFiniteOk = false;
	{
		GLengine::World w2World("WA Editor Write Path Probe World");
		GLengine::Level* w2Level = w2World.getPersistentLevel();
		if (w2Level != nullptr)
		{
			const std::string authorActorId = "actor:editor-created:wa-probe:author";
			const std::string authorRootId = "component:editor-created:wa-probe:author:root";
			const std::shared_ptr<GLframework::Object> obj = std::make_shared<GLframework::Object>();
			obj->setName("WA Object Author Mirror");
			GLengine::Actor& author = w2Level->spawnActor<GLengine::Actor>("Object Author");
			GLengine::LegacyObjectComponent& authorRoot = author.createComponent<GLengine::LegacyObjectComponent>(obj, "Object Author Root");
			authorRoot.setPersistentId(authorRootId);
			author.setRootComponent(&authorRoot);
			author.setPersistentId(authorActorId);

			EditCommandStack w2Stack{};
			WorldObjectTransformRoute route = GL_EDITOR::makeWorldObjectTransformRoute(&w2World, obj, &w2Stack, generation, true);
			routeEditableOk = route.resolved && route.editable && route.actorPersistentId == authorActorId
				&& route.actorName == "Object Author" && route.key.generation == generation
				&& route.key.kind == WorldEntityKind::Component && route.key.persistentId == authorRootId
				&& authorRoot.getPersistentId() == route.key.persistentId && route.readOnlyReason.empty();

			const std::uint64_t depth0 = w2Stack.getDepth();
			const std::uint64_t rev0 = w2Stack.getStateRevision();
			const PropertyBuilder schema = GL_EDITOR::buildWorldObjectTransformPropertySchema(obj, route);
			const PropertyDescriptor* positionDescriptor = findVec3Property(schema, "Position", PropertyKind::Vec3);
			const PropertyDescriptor* rotationDescriptor = findVec3Property(schema, "Rotation", PropertyKind::SliderVec3);
			const PropertyDescriptor* scaleDescriptor = findVec3Property(schema, "Scale", PropertyKind::Vec3);
			const bool descriptorsPresent = positionDescriptor != nullptr && rotationDescriptor != nullptr && scaleDescriptor != nullptr
				&& !positionDescriptor->readOnly && !rotationDescriptor->readOnly && !scaleDescriptor->readOnly
				&& positionDescriptor->getVec3 != nullptr && positionDescriptor->setVec3 != nullptr
				&& rotationDescriptor->getVec3 != nullptr && rotationDescriptor->setVec3 != nullptr
				&& scaleDescriptor->getVec3 != nullptr && scaleDescriptor->setVec3 != nullptr;

			bool schemaReadsAuthority = false;
			bool writePathOk = false;
			bool isolationOk = false;
			if (descriptorsPresent)
			{
				const glm::vec3 initialPosition = positionDescriptor->getVec3();
				const glm::vec3 initialRotation = rotationDescriptor->getVec3();
				const glm::vec3 initialScale = scaleDescriptor->getVec3();
				schemaReadsAuthority = near(initialPosition.x, 0.0f) && near(initialPosition.y, 0.0f) && near(initialPosition.z, 0.0f)
					&& near(initialRotation.x, 0.0f) && near(initialRotation.y, 0.0f) && near(initialRotation.z, 0.0f)
					&& near(initialScale.x, 1.0f) && near(initialScale.y, 1.0f) && near(initialScale.z, 1.0f);

				// No-op write: no history record, no revision change, no dirty star.
				positionDescriptor->setVec3(positionDescriptor->getVec3());
				const bool noOpClean = w2Stack.getDepth() == depth0 && w2Stack.getStateRevision() == rev0
					&& !w2Stack.isDirty() && route.lastWrite.ok && !route.lastWrite.changed && !route.lastWrite.rejected
					&& near(authorRoot.getRelativeTransform().location.x, 0.0f);

				// One Inspector write -> component TRS changes, render mirror follows, one command enters history.
				positionDescriptor->setVec3(glm::vec3(1.0f, 2.0f, 3.0f));
				const GLengine::Transform& written = authorRoot.getRelativeTransform();
				const bool componentWritten = near(written.location.x, 1.0f) && near(written.location.y, 2.0f) && near(written.location.z, 3.0f);
				const bool mirrorSynced = matricesNear(obj->getModelMatrix(), authorRoot.getWorldMatrix());
				const bool oneCommandPushed = w2Stack.getDepth() == depth0 + 1 && w2Stack.getStateRevision() == rev0 + 1
					&& w2Stack.isDirty() && route.lastWrite.ok && route.lastWrite.changed && !route.lastWrite.rejected;

				// V02/V13: the old direct Object setter no longer moves the authority or history;
				// the routed getter still reads the World SceneComponent value.
				obj->setPosition(glm::vec3(9.0f, 9.0f, 9.0f));
				const bool componentUntouched = near(authorRoot.getRelativeTransform().location.x, 1.0f)
					&& near(authorRoot.getRelativeTransform().location.y, 2.0f) && near(authorRoot.getRelativeTransform().location.z, 3.0f);
				const bool historyUntouched = w2Stack.getDepth() == depth0 + 1 && w2Stack.getStateRevision() == rev0 + 1;
				const glm::vec3 getterAfterLegacySetter = positionDescriptor->getVec3();
				const bool getterReadsAuthority = near(getterAfterLegacySetter.x, 1.0f) && near(getterAfterLegacySetter.y, 2.0f)
					&& near(getterAfterLegacySetter.z, 3.0f);
				isolationOk = componentUntouched && historyUntouched && getterReadsAuthority && noOpClean;

				// Undo/redo restore the component and re-sync the render mirror.
				const bool undoOne = w2Stack.undo()
					&& near(authorRoot.getRelativeTransform().location.x, 0.0f) && near(authorRoot.getRelativeTransform().location.y, 0.0f)
					&& near(authorRoot.getRelativeTransform().location.z, 0.0f)
					&& w2Stack.getDepth() == depth0 && !w2Stack.isDirty()
					&& matricesNear(obj->getModelMatrix(), authorRoot.getWorldMatrix());
				const bool redoOne = w2Stack.redo()
					&& near(authorRoot.getRelativeTransform().location.x, 1.0f) && near(authorRoot.getRelativeTransform().location.y, 2.0f)
					&& near(authorRoot.getRelativeTransform().location.z, 3.0f)
					&& w2Stack.getDepth() == depth0 + 1 && w2Stack.isDirty()
					&& matricesNear(obj->getModelMatrix(), authorRoot.getWorldMatrix());

				// Rotation and Scale take the same path; each write is one record.
				rotationDescriptor->setVec3(glm::vec3(0.0f, 45.0f, 0.0f));
				scaleDescriptor->setVec3(glm::vec3(2.0f, 2.0f, 2.0f));
				const GLengine::Transform& multi = authorRoot.getRelativeTransform();
				const bool fieldsWritten = near(multi.rotation.x, 0.0f) && near(multi.rotation.y, 45.0f) && near(multi.rotation.z, 0.0f)
					&& near(multi.scale.x, 2.0f) && near(multi.scale.y, 2.0f) && near(multi.scale.z, 2.0f)
					&& near(multi.location.x, 1.0f) && near(multi.location.y, 2.0f) && near(multi.location.z, 3.0f)
					&& w2Stack.getDepth() == depth0 + 3 && matricesNear(obj->getModelMatrix(), authorRoot.getWorldMatrix());
				writePathOk = schemaReadsAuthority && componentWritten && mirrorSynced && oneCommandPushed
					&& undoOne && redoOne && fieldsWritten;

				while (w2Stack.getDepth() > depth0)
				{
					if (!w2Stack.undo())
					{
						break;
					}
				}
			}
			inspectorSchemaOk = descriptorsPresent && schemaReadsAuthority;
			singleWritePathOk = writePathOk;
			objectOnlyIsolationOk = isolationOk;

			// V04: non-finite value rejects the whole write before touching the component/history.
			const std::uint64_t depthBeforeNan = w2Stack.getDepth();
			const std::uint64_t revBeforeNan = w2Stack.getStateRevision();
			const GLengine::Transform transformBeforeNan = authorRoot.getRelativeTransform();
			glm::vec3 nanVector{ 0.0f, 0.0f, 0.0f };
			nanVector.x = std::nanf("0");
			const WorldObjectWriteResult nanWrite = GL_EDITOR::writeWorldObjectTransformField(route, WorldObjectField::Location, nanVector);
			nonFiniteRejectedOk = nanWrite.rejected && !nanWrite.ok && !nanWrite.changed
				&& nanWrite.reason == "non-finite transform value rejected"
				&& route.lastWrite.rejected && route.lastWrite.reason == "non-finite transform value rejected"
				&& w2Stack.getDepth() == depthBeforeNan && w2Stack.getStateRevision() == revBeforeNan
				&& near(authorRoot.getRelativeTransform().location.x, transformBeforeNan.location.x)
				&& near(authorRoot.getRelativeTransform().location.y, transformBeforeNan.location.y)
				&& near(authorRoot.getRelativeTransform().location.z, transformBeforeNan.location.z);

			// V01: read-only session -> route read-only, Inspector fields read-only, write rejected, nothing changes.
			WorldObjectTransformRoute readOnlyRoute = GL_EDITOR::makeWorldObjectTransformRoute(&w2World, obj, &w2Stack, generation, false);
			const WorldObjectWriteResult readOnlyWrite = GL_EDITOR::writeWorldObjectTransformField(readOnlyRoute, WorldObjectField::Location, glm::vec3(4.0f, 0.0f, 0.0f));
			const PropertyBuilder readOnlySchema = GL_EDITOR::buildWorldObjectTransformPropertySchema(obj, readOnlyRoute);
			int readOnlyTransformFieldCount = 0;
			bool readOnlyFieldsLocked = true;
			for (const PropertyDescriptor& descriptor : readOnlySchema.getProperties())
			{
				if (descriptor.getVec3 != nullptr)
				{
					++readOnlyTransformFieldCount;
					if (!descriptor.readOnly)
					{
						readOnlyFieldsLocked = false;
					}
				}
			}
			readOnlyRouteOk = !readOnlyRoute.resolved && !readOnlyRoute.editable && readOnlyRoute.readOnlyReason == "World is read-only"
				&& readOnlyWrite.rejected && readOnlyWrite.reason == "World is read-only"
				&& w2Stack.getDepth() == depthBeforeNan && w2Stack.getStateRevision() == revBeforeNan
				&& near(authorRoot.getRelativeTransform().location.x, 0.0f)
				&& readOnlyTransformFieldCount == 3 && readOnlyFieldsLocked;

			// No command stack -> direct object setters are disabled (reason is explicit).
			WorldObjectTransformRoute noCommandsRoute = GL_EDITOR::makeWorldObjectTransformRoute(&w2World, obj, nullptr, generation, true);
			const WorldObjectWriteResult noCommandsWrite = GL_EDITOR::writeWorldObjectTransformField(noCommandsRoute, WorldObjectField::Location, glm::vec3(4.0f, 0.0f, 0.0f));
			const bool noCommandsOk = !noCommandsRoute.resolved && !noCommandsRoute.editable
				&& noCommandsRoute.readOnlyReason == "no command stack: direct object setters are disabled"
				&& noCommandsWrite.rejected && noCommandsWrite.reason == noCommandsRoute.readOnlyReason;

			// Unmapped render object -> read-only route with an explicit reason.
			const std::shared_ptr<GLframework::Object> strayObj = std::make_shared<GLframework::Object>();
			WorldObjectTransformRoute unmappedRoute = GL_EDITOR::makeWorldObjectTransformRoute(&w2World, strayObj, &w2Stack, generation, true);
			const WorldObjectWriteResult unmappedWrite = GL_EDITOR::writeWorldObjectTransformField(unmappedRoute, WorldObjectField::Location, glm::vec3(4.0f, 0.0f, 0.0f));
			unmappedRouteOk = !unmappedRoute.resolved && !unmappedRoute.editable
				&& unmappedRoute.readOnlyReason == "render object is not bound to a live World entity"
				&& unmappedWrite.rejected && unmappedWrite.reason == unmappedRoute.readOnlyReason;

			// Stale generation mapping: route points at an old generation, write is rejected.
			WorldObjectTransformRoute staleRoute = GL_EDITOR::makeWorldObjectTransformRoute(&w2World, obj, &w2Stack, generation + 1, true);
			const std::uint64_t depthBeforeStale = w2Stack.getDepth();
			const WorldObjectWriteResult staleWrite = GL_EDITOR::writeWorldObjectTransformField(staleRoute, WorldObjectField::Location, glm::vec3(5.0f, 0.0f, 0.0f));
			staleRouteRejectedOk = staleRoute.resolved && staleRoute.editable && staleRoute.generation == generation + 1
				&& staleWrite.rejected && staleWrite.reason == "object mapping belongs to an older document generation"
				&& w2Stack.getDepth() == depthBeforeStale && w2Stack.getStateRevision() == revBeforeNan
				&& near(authorRoot.getRelativeTransform().location.x, 0.0f);

			// V04: snapshot export never moves the saved baseline; apply is one
			// undoable command; non-finite snapshot is rejected atomically.
			if (descriptorsPresent && w2Stack.getDepth() == depth0)
			{
				positionDescriptor->setVec3(glm::vec3(1.0f, 2.0f, 3.0f));
				rotationDescriptor->setVec3(glm::vec3(0.0f, 30.0f, 0.0f));
				w2Stack.markSaved();
				const std::uint64_t authoredDepth = w2Stack.getDepth();
				const std::uint64_t authoredSavedRev = w2Stack.getSavedStateRevision();
				const std::string snapshotPathAuthored = "out/wa_editor_snapshot_authored.ini";
				const std::string snapshotPathDirty = "out/wa_editor_snapshot_dirty.ini";
				const GL_EDITOR::SceneTransformSnapshotResult snapshotAuthored = GL_EDITOR::saveSceneTransformSnapshot(w2World, snapshotPathAuthored);
				const bool snapshotSavedOk = snapshotAuthored.saved && snapshotAuthored.actorCount >= 1 && snapshotAuthored.sceneComponentCount >= 1
					&& w2Stack.getDepth() == authoredDepth && w2Stack.getSavedStateRevision() == authoredSavedRev && !w2Stack.isDirty();

				// Dirty the pose; exporting another snapshot must keep the dirty star and saved baseline.
				positionDescriptor->setVec3(glm::vec3(4.0f, 5.0f, 6.0f));
				rotationDescriptor->setVec3(glm::vec3(0.0f, 60.0f, 0.0f));
				const std::uint64_t dirtyDepth = w2Stack.getDepth();
				const std::uint64_t dirtyRev = w2Stack.getStateRevision();
				const GL_EDITOR::SceneTransformSnapshotResult snapshotDirty = GL_EDITOR::saveSceneTransformSnapshot(w2World, snapshotPathDirty);
				snapshotDirtyPreservedOk = snapshotSavedOk && snapshotDirty.saved
					&& w2Stack.isDirty() && w2Stack.getSavedStateRevision() == authoredSavedRev
					&& w2Stack.getDepth() == dirtyDepth && w2Stack.getStateRevision() == dirtyRev;

				const GL_EDITOR::SceneTransformSnapshotApplyResult applyAuthored = GL_EDITOR::applySceneTransformSnapshot(w2World, snapshotPathAuthored, &w2Stack, generation);
				const GLengine::Transform& afterApply = authorRoot.getRelativeTransform();
				const bool applyOk = applyAuthored.applied && applyAuthored.matchedSceneComponentCount >= 1
					&& applyAuthored.changedSceneComponentCount >= 1
					&& w2Stack.getDepth() == dirtyDepth + 1 && w2Stack.getStateRevision() == dirtyRev + 1
					&& near(afterApply.location.x, 1.0f) && near(afterApply.location.y, 2.0f) && near(afterApply.location.z, 3.0f)
					&& near(afterApply.rotation.x, 0.0f) && near(afterApply.rotation.y, 30.0f) && near(afterApply.rotation.z, 0.0f)
					&& near(afterApply.scale.x, 1.0f) && near(afterApply.scale.y, 1.0f) && near(afterApply.scale.z, 1.0f)
					&& matricesNear(obj->getModelMatrix(), authorRoot.getWorldMatrix())
					&& w2Stack.isDirty() && w2Stack.getSavedStateRevision() == authoredSavedRev;
				const bool undoApply = w2Stack.undo() && w2Stack.getDepth() == dirtyDepth
					&& near(authorRoot.getRelativeTransform().location.x, 4.0f) && near(authorRoot.getRelativeTransform().location.y, 5.0f)
					&& near(authorRoot.getRelativeTransform().location.z, 6.0f)
					&& near(authorRoot.getRelativeTransform().rotation.y, 60.0f)
					&& matricesNear(obj->getModelMatrix(), authorRoot.getWorldMatrix());
				const bool redoApply = w2Stack.redo() && w2Stack.getDepth() == dirtyDepth + 1
					&& near(authorRoot.getRelativeTransform().location.x, 1.0f) && near(authorRoot.getRelativeTransform().location.y, 2.0f)
					&& near(authorRoot.getRelativeTransform().location.z, 3.0f)
					&& near(authorRoot.getRelativeTransform().rotation.y, 30.0f)
					&& matricesNear(obj->getModelMatrix(), authorRoot.getWorldMatrix());
				snapshotCommandOk = applyOk && undoApply && redoApply;

				// Non-finite snapshot: same file with one locationX turned into nan; must reject
				// the whole snapshot (the rotation in the file differs from the current pose too).
				std::string authoredText;
				{
					std::ifstream input(snapshotPathAuthored, std::ios::binary);
					std::string line;
					while (std::getline(input, line))
					{
						authoredText += line;
						authoredText += '\n';
					}
				}
				const std::string locationToken = "locationX=1.000000";
				const std::size_t tokenPos = authoredText.find(locationToken);
				std::string nanText = authoredText;
				if (tokenPos != std::string::npos)
				{
					nanText.replace(tokenPos, locationToken.size(), "locationX=nan");
				}
				const std::string snapshotPathNan = "out/wa_editor_snapshot_nan.ini";
				{
					std::ofstream output(snapshotPathNan, std::ios::binary | std::ios::trunc);
					output << nanText;
				}
				const bool undoToDirty = w2Stack.undo()
					&& near(authorRoot.getRelativeTransform().location.x, 4.0f) && near(authorRoot.getRelativeTransform().rotation.y, 60.0f);
				const std::uint64_t depthBeforeNanApply = w2Stack.getDepth();
				const std::uint64_t revBeforeNanApply = w2Stack.getStateRevision();
				const GL_EDITOR::SceneTransformSnapshotApplyResult nanApply = GL_EDITOR::applySceneTransformSnapshot(w2World, snapshotPathNan, &w2Stack, generation);
				snapshotNonFiniteOk = tokenPos != std::string::npos && undoToDirty && !nanApply.applied
					&& nanApply.error == "non-finite transform value rejected" && nanApply.appliedSceneComponentCount == 0
					&& w2Stack.getDepth() == depthBeforeNanApply && w2Stack.getStateRevision() == revBeforeNanApply
					&& near(authorRoot.getRelativeTransform().location.x, 4.0f) && near(authorRoot.getRelativeTransform().location.y, 5.0f)
					&& near(authorRoot.getRelativeTransform().location.z, 6.0f) && near(authorRoot.getRelativeTransform().rotation.y, 60.0f);

				// Applying a snapshot identical to the current pose pushes no command and keeps the dirty star.
				const std::uint64_t depthBeforeNoChange = w2Stack.getDepth();
				const std::uint64_t revBeforeNoChange = w2Stack.getStateRevision();
				const GL_EDITOR::SceneTransformSnapshotApplyResult noChangeApply = GL_EDITOR::applySceneTransformSnapshot(w2World, snapshotPathDirty, &w2Stack, generation);
				const bool noChangeOk = noChangeApply.applied && noChangeApply.changedSceneComponentCount == 0
					&& w2Stack.getDepth() == depthBeforeNoChange && w2Stack.getStateRevision() == revBeforeNoChange
					&& w2Stack.isDirty() && w2Stack.getSavedStateRevision() == authoredSavedRev;
				snapshotDirtyPreservedOk = snapshotDirtyPreservedOk && noChangeOk;
				(void)depthBeforeStale;
			}
			(void)noCommandsOk;
		}
	}

	// =====================================================================
	// W1 (task-22): hierarchy tree / panel row selection resolves through the
	// displayed-frame WorldIndex. Tree clicks, viewport picks and the object
	// write route share one identity path; Miss/Invalid/Stale rows are
	// rejected without touching the selection or the history.
	// =====================================================================
	bool treeRouteOk = false;
	bool treeSameNameDistinctOk = false;
	bool treeStaleRejectedOk = false;
	bool treeDeleteUndoOk = false;
	bool treeReadOnlyOk = false;
	bool treeMissRejectedOk = false;
	{
		GLengine::World treeWorld("WA Editor Tree Selection Probe World");
		GLengine::Level* treeLevel = treeWorld.getPersistentLevel();
		if (treeLevel != nullptr)
		{
			const std::string treeTwinAActorId = "actor:editor-created:wa-tree:twin-a";
			const std::string treeTwinARootId = "component:editor-created:wa-tree:twin-a:root";
			const std::string treeTwinBActorId = "actor:editor-created:wa-tree:twin-b";
			const std::string treeTwinBRootId = "component:editor-created:wa-tree:twin-b:root";
			const std::string treeTwinBExtraId = "component:editor-created:wa-tree:twin-b:extra";

			const std::shared_ptr<GLframework::Object> treeObjA = std::make_shared<GLframework::Object>();
			const std::shared_ptr<GLframework::Object> treeObjB = std::make_shared<GLframework::Object>();
			const auto spawnTreeLegacyHost = [treeLevel](
				const std::string& actorName,
				const std::string& actorPersistentId,
				const std::string& rootPersistentId,
				const std::shared_ptr<GLframework::Object>& object
			) -> GLengine::Actor&
			{
				GLengine::Actor& actor = treeLevel->spawnActor<GLengine::Actor>(actorName);
				GLengine::LegacyObjectComponent& legacy = actor.createComponent<GLengine::LegacyObjectComponent>(object, actorName + " Root");
				legacy.setPersistentId(rootPersistentId);
				actor.setRootComponent(&legacy);
				actor.setPersistentId(actorPersistentId);
				return actor;
			};
			GLengine::Actor& treeTwinA = spawnTreeLegacyHost("Tree Twin", treeTwinAActorId, treeTwinARootId, treeObjA);
			GLengine::Actor& treeTwinB = spawnTreeLegacyHost("Tree Twin", treeTwinBActorId, treeTwinBRootId, treeObjB);
			GLengine::SceneComponent& treeExtra = treeTwinB.createComponent<GLengine::SceneComponent>("Tree Extra");
			treeExtra.setPersistentId(treeTwinBExtraId);
			treeExtra.attachTo(treeTwinB.getRootComponent());

			EditCommandStack treeStack{};
			const GL_EDITOR::WorldSessionAccess treeAccess = GL_EDITOR::makeWorldSessionAccess(true, GL_EDITOR::WorldSceneOrigin::Document, true);
			const WorldCommitStamp treeCommit0 = GL_EDITOR::makeWorldCommitStamp(generation, &treeStack);
			const WorldIndex treeIndex0 = WorldIndex::build(treeWorld, treeCommit0, treeAccess);
			GLengine::ActorComponent* treeARoot = treeTwinA.getRootComponent();
			GLengine::ActorComponent* treeBRoot = treeTwinB.getRootComponent();

			GL_EDITOR::SelectionContext treeSelection{};

			// Miss: no displayed mapping yet (explicit empty index and the
			// runtime accessor before the first frame) leaves the selection
			// untouched and produces no command.
			const std::uint64_t treeEmptyVersion = treeSelection.selectionVersion;
			const WorldIndex emptyTreeIndex{};
			const GL_EDITOR::HierarchySelectionApplyResult treeEmptyApply = GL_EDITOR::applyHierarchyActorSelection(
				emptyTreeIndex, treeCommit0, treeTwinA, treeSelection, "Tree Twin");
			bool treeGlobalMissingOk = true;
			const WorldIndex& treeGlobalIndex = GL_EDITOR::displayedWorldIndex();
			if (!treeGlobalIndex.built())
			{
				const GL_EDITOR::HierarchySelectionApplyResult treeGlobalApply = GL_EDITOR::applyHierarchyActorSelection(
					treeGlobalIndex, treeCommit0, treeTwinA, treeSelection, "Tree Twin");
				treeGlobalMissingOk = !treeGlobalApply.selected && treeGlobalApply.outcome == WorldResolveOutcome::Miss
					&& treeGlobalApply.reason == "displayed world mapping is not available";
			}
			const bool treeEmptyRejected = !treeEmptyApply.selected && treeEmptyApply.outcome == WorldResolveOutcome::Miss
				&& treeEmptyApply.reason == "displayed world mapping is not available"
				&& treeSelection.kind == GL_EDITOR::SelectionKind::None && treeSelection.selectedActor == nullptr
				&& treeSelection.selectionVersion == treeEmptyVersion && treeGlobalMissingOk;

			// Hit: actor row, component row and Ctrl-toggle all select the
			// entity resolved by the displayed-frame index.
			const GL_EDITOR::HierarchySelectionApplyResult treeActorA = GL_EDITOR::applyHierarchyActorSelection(
				treeIndex0, treeCommit0, treeTwinA, treeSelection, "Tree Twin");
			const bool treeActorOk = treeActorA.selected && !treeActorA.readOnly && treeActorA.outcome == WorldResolveOutcome::Hit
				&& treeSelection.kind == GL_EDITOR::SelectionKind::Actor
				&& GL_EDITOR::getSelectedActor(treeSelection) == &treeTwinA
				&& treeSelection.selectedActor == &treeTwinA
				&& treeSelection.label == "Tree Twin";
			const GL_EDITOR::HierarchySelectionApplyResult treeCompA = GL_EDITOR::applyHierarchyComponentSelection(
				treeIndex0, treeCommit0, *treeARoot, treeSelection, "Twin Root A", false);
			const bool treeCompOk = treeCompA.selected && !treeCompA.readOnly && treeCompA.outcome == WorldResolveOutcome::Hit
				&& treeSelection.kind == GL_EDITOR::SelectionKind::Component
				&& GL_EDITOR::getSelectedComponent(treeSelection) == treeARoot
				&& treeSelection.selectedComponent == treeARoot
				&& treeSelection.selectedComponents.size() == 1u && treeSelection.selectedComponents[0] == treeARoot;
			const GL_EDITOR::HierarchySelectionApplyResult treeCompToggle = GL_EDITOR::applyHierarchyComponentSelection(
				treeIndex0, treeCommit0, *treeBRoot, treeSelection, "Twin Root B", true);
			const bool treeToggleOk = treeCompToggle.selected && treeSelection.kind == GL_EDITOR::SelectionKind::Component
				&& treeSelection.selectedComponents.size() == 2u
				&& GL_EDITOR::isComponentMultiSelected(treeSelection, treeARoot)
				&& GL_EDITOR::isComponentMultiSelected(treeSelection, treeBRoot)
				&& GL_EDITOR::getSelectedComponent(treeSelection) == treeBRoot;
			const GL_EDITOR::HierarchySelectionApplyResult treeExtraApply = GL_EDITOR::applyHierarchyComponentSelection(
				treeIndex0, treeCommit0, treeExtra, treeSelection, "Tree Extra", false);
			const bool treeExtraOk = treeExtraApply.selected && treeExtraApply.outcome == WorldResolveOutcome::Hit
				&& treeSelection.kind == GL_EDITOR::SelectionKind::Component
				&& GL_EDITOR::getSelectedComponent(treeSelection) == &treeExtra
				&& treeSelection.selectedComponents.size() == 1u && treeSelection.selectedComponents[0] == &treeExtra;
			treeRouteOk = treeActorOk && treeCompOk && treeToggleOk && treeExtraOk;

			// Same-name actors: tree selection, viewport picking and the
			// object write route all agree on the persistent id of each twin.
			const WorldPickStamp treePick = GL_EDITOR::makeWorldPickStamp(treeCommit0, 5, "editor-scene");
			WorldResolvedTarget pickTreeA{};
			WorldResolvedTarget pickTreeB{};
			const bool pickTreeAOk = treeIndex0.fromPick(treeObjA.get(), treePick, &pickTreeA) == WorldResolveOutcome::Hit
				&& pickTreeA.actor == &treeTwinA && pickTreeA.component == treeARoot;
			const bool pickTreeBOk = treeIndex0.fromPick(treeObjB.get(), treePick, &pickTreeB) == WorldResolveOutcome::Hit
				&& pickTreeB.actor == &treeTwinB && pickTreeB.component == treeBRoot;
			GL_EDITOR::applyHierarchyActorSelection(treeIndex0, treeCommit0, treeTwinA, treeSelection, "Tree Twin");
			const std::string treeSelectedAId = treeSelection.selectedActor != nullptr ? treeSelection.selectedActor->getPersistentId() : std::string{};
			const bool treeTwinASelected = treeSelection.kind == GL_EDITOR::SelectionKind::Actor
				&& GL_EDITOR::getSelectedActor(treeSelection) == &treeTwinA
				&& treeSelectedAId == treeTwinAActorId && treeSelectedAId != treeTwinBActorId;
			GL_EDITOR::applyHierarchyActorSelection(treeIndex0, treeCommit0, treeTwinB, treeSelection, "Tree Twin");
			const std::string treeSelectedBId = treeSelection.selectedActor != nullptr ? treeSelection.selectedActor->getPersistentId() : std::string{};
			const bool treeTwinBSelected = treeSelection.kind == GL_EDITOR::SelectionKind::Actor
				&& GL_EDITOR::getSelectedActor(treeSelection) == &treeTwinB
				&& treeSelectedBId == treeTwinBActorId && treeSelectedBId != treeTwinAActorId;
			WorldKey treeKeyA{};
			WorldKey treeKeyB{};
			const bool treeKeyMap = treeIndex0.keyForObject(treeObjA.get(), &treeKeyA) && treeKeyA.persistentId == treeTwinARootId
				&& treeIndex0.keyForObject(treeObjB.get(), &treeKeyB) && treeKeyB.persistentId == treeTwinBRootId
				&& treeKeyA.persistentId != treeKeyB.persistentId;
			const WorldObjectTransformRoute treeRouteA = GL_EDITOR::makeWorldObjectTransformRoute(&treeWorld, treeObjA, &treeStack, generation, true);
			const WorldObjectTransformRoute treeRouteB = GL_EDITOR::makeWorldObjectTransformRoute(&treeWorld, treeObjB, &treeStack, generation, true);
			treeSameNameDistinctOk = pickTreeAOk && pickTreeBOk && treeTwinASelected && treeTwinBSelected && treeKeyMap
				&& treeTwinA.getName() == "Tree Twin" && treeTwinB.getName() == "Tree Twin"
				&& treeRouteA.resolved && treeRouteA.editable && treeRouteA.key.persistentId == treeTwinARootId
				&& treeRouteA.actorPersistentId == treeTwinAActorId && treeRouteA.actorPersistentId == treeSelectedAId
				&& treeRouteB.resolved && treeRouteB.editable && treeRouteB.key.persistentId == treeTwinBRootId
				&& treeRouteB.actorPersistentId == treeTwinBActorId && treeRouteB.actorPersistentId == treeSelectedBId
				&& treeRouteA.actorPersistentId != treeRouteB.actorPersistentId;

			// Stale: a committed edit advances the world commit; the mapping
			// built for the previous displayed frame is rejected.
			GLengine::SceneComponent* treeMoveRoot = treeTwinB.getRootComponent();
			const GLengine::Transform treeBeforeMove = treeMoveRoot->getRelativeTransform();
			GLengine::Transform treeAfterMove = treeBeforeMove;
			treeAfterMove.location = GLengine::Vector3{ 4.0f, 0.0f, 0.0f };
			const GL_EDITOR::CommandApplyResult treeMovePushed = treeStack.push(GL_EDITOR::makeSetRelativeTransformCommand(
				*treeMoveRoot, generation, GL_EDITOR::RelativeTransformField::Location, treeBeforeMove, treeAfterMove));
			const WorldCommitStamp treeCommitAfterMove = GL_EDITOR::makeWorldCommitStamp(generation, &treeStack);
			const std::uint64_t treeVersionBeforeStale = treeSelection.selectionVersion;
			const std::uintptr_t treePtrBeforeStale = reinterpret_cast<std::uintptr_t>(treeSelection.selectedActor);
			const GL_EDITOR::HierarchySelectionApplyResult treeStaleActor = GL_EDITOR::applyHierarchyActorSelection(
				treeIndex0, treeCommitAfterMove, treeTwinA, treeSelection, "Tree Twin");
			const GL_EDITOR::HierarchySelectionApplyResult treeStaleComp = GL_EDITOR::applyHierarchyComponentSelection(
				treeIndex0, treeCommitAfterMove, *treeARoot, treeSelection, "Twin Root A", false);
			const WorldCommitStamp treeOtherGenerationCommit = GL_EDITOR::makeWorldCommitStamp(generation + 1, &treeStack);
			const GL_EDITOR::HierarchySelectionApplyResult treeStaleGeneration = GL_EDITOR::applyHierarchyActorSelection(
				treeIndex0, treeOtherGenerationCommit, treeTwinA, treeSelection, "Tree Twin");
			const bool treeStaleUnchanged = treeSelection.selectionVersion == treeVersionBeforeStale
				&& reinterpret_cast<std::uintptr_t>(treeSelection.selectedActor) == treePtrBeforeStale
				&& treeSelection.kind == GL_EDITOR::SelectionKind::Actor;
			treeStaleRejectedOk = treeMovePushed.ok && treeCommitAfterMove.stateRevision != treeCommit0.stateRevision
				&& !treeStaleActor.selected && treeStaleActor.outcome == WorldResolveOutcome::Stale
				&& treeStaleActor.reason == "displayed world mapping belongs to an older world commit"
				&& !treeStaleComp.selected && treeStaleComp.outcome == WorldResolveOutcome::Stale
				&& treeStaleComp.reason == "displayed world mapping belongs to an older world commit"
				&& !treeStaleGeneration.selected && treeStaleGeneration.outcome == WorldResolveOutcome::Stale
				&& treeStaleUnchanged;

			// Delete -> undo: before the delete the tree row resolves; after it
			// the saved identity misses and the old frame is stale; undo
			// restores the same persistent id and the tree row selects it.
			const WorldCommitStamp treeCommitBeforeDelete = GL_EDITOR::makeWorldCommitStamp(generation, &treeStack);
			const WorldIndex treeIndexBeforeDelete = WorldIndex::build(treeWorld, treeCommitBeforeDelete, treeAccess);
			const GL_EDITOR::HierarchySelectionApplyResult treeSelectBeforeDelete = GL_EDITOR::applyHierarchyActorSelection(
				treeIndexBeforeDelete, treeCommitBeforeDelete, treeTwinA, treeSelection, "Tree Twin");
			const bool treeBeforeDeleteOk = treeSelectBeforeDelete.selected && treeSelection.selectedActor == &treeTwinA;
			std::string treeDeleteError;
			std::unique_ptr<GL_EDITOR::EditCommand> treeDeleteCommand = GL_EDITOR::makeDeleteEditorActorCommand(
				treeWorld, generation, treeTwinA, nullptr, &treeDeleteError);
			bool treeDeletePushed = false;
			if (treeDeleteCommand)
			{
				treeDeletePushed = treeStack.push(std::move(treeDeleteCommand)).ok;
			}
			const WorldCommitStamp treeCommitAfterDelete = GL_EDITOR::makeWorldCommitStamp(generation, &treeStack);
			const WorldIndex treeIndexAfterDelete = WorldIndex::build(treeWorld, treeCommitAfterDelete, treeAccess);
			const GL_EDITOR::HierarchySelectionResult treeDeletedActorKey = GL_EDITOR::resolveHierarchyActorKey(
				treeIndexAfterDelete, treeCommitAfterDelete, treeTwinAActorId);
			const GL_EDITOR::HierarchySelectionResult treeDeletedRootKey = GL_EDITOR::resolveHierarchyComponentKey(
				treeIndexAfterDelete, treeCommitAfterDelete, treeTwinARootId);
			const std::uint64_t treeVersionAtDelete = treeSelection.selectionVersion;
			const std::uintptr_t treeDeletedSelection = reinterpret_cast<std::uintptr_t>(treeSelection.selectedActor);
			const GL_EDITOR::HierarchySelectionApplyResult treeOldFrameActor = GL_EDITOR::applyHierarchyActorSelection(
				treeIndexBeforeDelete, treeCommitAfterDelete, treeTwinB, treeSelection, "Tree Twin");
			const GL_EDITOR::HierarchySelectionApplyResult treeOldFrameComp = GL_EDITOR::applyHierarchyComponentSelection(
				treeIndexBeforeDelete, treeCommitAfterDelete, *treeBRoot, treeSelection, "Twin Root B", false);
			const bool treeAfterDeleteOk = treeDeletePushed
				&& GL_EDITOR::findEditorActorByPersistentId(treeWorld, treeTwinAActorId) == nullptr
				&& treeDeletedActorKey.outcome == WorldResolveOutcome::Miss && !treeDeletedActorKey.selectable()
				&& treeDeletedRootKey.outcome == WorldResolveOutcome::Miss && !treeDeletedRootKey.selectable()
				&& !treeIndexBeforeDelete.matchesCommit(treeCommitAfterDelete)
				&& !treeOldFrameActor.selected && treeOldFrameActor.outcome == WorldResolveOutcome::Stale
				&& !treeOldFrameComp.selected && treeOldFrameComp.outcome == WorldResolveOutcome::Stale
				&& treeSelection.selectionVersion == treeVersionAtDelete
				&& reinterpret_cast<std::uintptr_t>(treeSelection.selectedActor) == treeDeletedSelection;
			const bool treeUndoRestored = treeStack.undo();
			GLengine::Actor* treeRestored = GL_EDITOR::findEditorActorByPersistentId(treeWorld, treeTwinAActorId);
			const WorldCommitStamp treeCommitAfterUndo = GL_EDITOR::makeWorldCommitStamp(generation, &treeStack);
			const WorldIndex treeIndexAfterUndo = WorldIndex::build(treeWorld, treeCommitAfterUndo, treeAccess);
			const GL_EDITOR::HierarchySelectionResult treeRestoredKey = GL_EDITOR::resolveHierarchyActorKey(
				treeIndexAfterUndo, treeCommitAfterUndo, treeTwinAActorId);
			GL_EDITOR::HierarchySelectionApplyResult treeRestoredApply{};
			GL_EDITOR::HierarchySelectionApplyResult treeOldUndoFrameApply{};
			bool treeRestoredShapeOk = false;
			if (treeRestored != nullptr && treeRestored->getRootComponent() != nullptr)
			{
				treeRestoredApply = GL_EDITOR::applyHierarchyActorSelection(
					treeIndexAfterUndo, treeCommitAfterUndo, *treeRestored, treeSelection, "Tree Twin");
				treeOldUndoFrameApply = GL_EDITOR::applyHierarchyActorSelection(
					treeIndexAfterDelete, treeCommitAfterUndo, *treeRestored, treeSelection, "Tree Twin");
				const GL_EDITOR::HierarchySelectionResult treeRestoredRootResult = GL_EDITOR::resolveHierarchyComponentSelection(
					treeIndexAfterUndo, treeCommitAfterUndo, *treeRestored->getRootComponent());
				treeRestoredShapeOk = treeRestored->getName() == "Tree Twin"
					&& treeRestored->getRootComponent()->getPersistentId() == treeTwinARootId
					&& treeRestoredRootResult.selectable();
			}
			const bool treeUndoOk = treeUndoRestored && treeRestored != nullptr
				&& treeRestoredKey.outcome == WorldResolveOutcome::Hit
				&& treeRestoredApply.selected && treeSelection.kind == GL_EDITOR::SelectionKind::Actor
				&& GL_EDITOR::getSelectedActor(treeSelection) == treeRestored
				&& treeSelection.selectedActor->getPersistentId() == treeTwinAActorId
				&& treeRestoredShapeOk
				&& !treeOldUndoFrameApply.selected && treeOldUndoFrameApply.outcome == WorldResolveOutcome::Stale
				&& !treeIndexAfterDelete.matchesCommit(treeCommitAfterUndo);
			treeDeleteUndoOk = treeBeforeDeleteOk && treeAfterDeleteOk && treeUndoOk;

			// Read-only: the tree row is still viewable/selectable, but the
			// fields stay read-only and no command is produced.
			const WorldCommitStamp treeCommitReadOnly = GL_EDITOR::makeWorldCommitStamp(generation, &treeStack);
			const WorldIndex treeReadOnlyIndex = WorldIndex::build(
				treeWorld,
				treeCommitReadOnly,
				GL_EDITOR::makeWorldSessionAccess(false, GL_EDITOR::WorldSceneOrigin::Document, true)
			);
			if (treeRestored != nullptr && treeRestored->getRootComponent() != nullptr)
			{
				const std::uint64_t treeDepthBeforeReadOnly = treeStack.getDepth();
				const std::uint64_t treeRevBeforeReadOnly = treeStack.getStateRevision();
				const GL_EDITOR::HierarchySelectionApplyResult treeRoActor = GL_EDITOR::applyHierarchyActorSelection(
					treeReadOnlyIndex, treeCommitReadOnly, *treeRestored, treeSelection, "Tree Twin");
				const bool treeReadOnlyActorOk = treeRoActor.selected && treeRoActor.readOnly
					&& treeRoActor.outcome == WorldResolveOutcome::ReadOnly
					&& treeSelection.kind == GL_EDITOR::SelectionKind::Actor
					&& GL_EDITOR::getSelectedActor(treeSelection) == treeRestored
					&& treeSelection.selectedActor->getPersistentId() == treeTwinAActorId;
				const GL_EDITOR::HierarchySelectionApplyResult treeRoComp = GL_EDITOR::applyHierarchyComponentSelection(
					treeReadOnlyIndex, treeCommitReadOnly, *treeRestored->getRootComponent(), treeSelection, "Twin Root A", false);
				const bool treeReadOnlyCompOk = treeRoComp.selected && treeRoComp.readOnly
					&& treeRoComp.outcome == WorldResolveOutcome::ReadOnly
					&& treeSelection.kind == GL_EDITOR::SelectionKind::Component
					&& GL_EDITOR::getSelectedComponent(treeSelection) == treeRestored->getRootComponent();
				const WorldObjectTransformRoute treeReadOnlyRoute = GL_EDITOR::makeWorldObjectTransformRoute(
					&treeWorld, treeObjA, &treeStack, generation, false);
				const bool treeReadOnlyRouteOk = !treeReadOnlyRoute.editable && !treeReadOnlyRoute.resolved
					&& treeReadOnlyRoute.readOnlyReason == "World is read-only";
				treeReadOnlyOk = treeReadOnlyActorOk && treeReadOnlyCompOk && treeReadOnlyRouteOk
					&& treeStack.getDepth() == treeDepthBeforeReadOnly && treeStack.getStateRevision() == treeRevBeforeReadOnly;
			}

			// Miss / Invalid: a row that is not in the displayed mapping (late
			// spawn), an empty mapping, and rows without persistent ids are
			// rejected without touching the selection or the history.
			const WorldCommitStamp treeCommitNow = GL_EDITOR::makeWorldCommitStamp(generation, &treeStack);
			const std::uint64_t treeVersionBeforeMiss = treeSelection.selectionVersion;
			const std::uintptr_t treeActorBeforeMiss = reinterpret_cast<std::uintptr_t>(treeSelection.selectedActor);
			const std::uintptr_t treeCompBeforeMiss = reinterpret_cast<std::uintptr_t>(treeSelection.selectedComponent);
			const GL_EDITOR::SelectionKind treeKindBeforeMiss = treeSelection.kind;
			const std::uint64_t treeDepthBeforeMiss = treeStack.getDepth();
			const std::uint64_t treeRevBeforeMiss = treeStack.getStateRevision();

			GLengine::Actor& treeLateActor = treeLevel->spawnActor<GLengine::Actor>("Tree Late Actor");
			GLengine::SceneComponent& treeLateRoot = treeLateActor.createComponent<GLengine::SceneComponent>("Tree Late Root");
			treeLateRoot.setPersistentId("component:editor-created:wa-tree:late:root");
			treeLateActor.setRootComponent(&treeLateRoot);
			treeLateActor.setPersistentId("actor:editor-created:wa-tree:late");
			const GL_EDITOR::HierarchySelectionApplyResult treeLateApply = GL_EDITOR::applyHierarchyActorSelection(
				treeIndexAfterUndo, treeCommitNow, treeLateActor, treeSelection, "Tree Late Actor");
			const bool treeLateRejected = treeIndexAfterUndo.matchesCommit(treeCommitNow)
				&& !treeLateApply.selected && treeLateApply.outcome == WorldResolveOutcome::Miss
				&& treeLateApply.reason == "no live World entity has this persistent id";

			GLengine::Actor& treeNoIdActor = treeLevel->spawnActor<GLengine::Actor>("Tree No Id Actor");
			GLengine::SceneComponent& treeNoIdRoot = treeNoIdActor.createComponent<GLengine::SceneComponent>("Tree No Id Root");
			treeNoIdActor.setRootComponent(&treeNoIdRoot);
			const GL_EDITOR::HierarchySelectionApplyResult treeNoIdActorApply = GL_EDITOR::applyHierarchyActorSelection(
				treeIndexAfterUndo, treeCommitNow, treeNoIdActor, treeSelection, "Tree No Id Actor");
			const GL_EDITOR::HierarchySelectionApplyResult treeNoIdCompApply = GL_EDITOR::applyHierarchyComponentSelection(
				treeIndexAfterUndo, treeCommitNow, treeNoIdRoot, treeSelection, "Tree No Id Root", false);
			const bool treeNoIdRejected = !treeNoIdActorApply.selected && treeNoIdActorApply.outcome == WorldResolveOutcome::Invalid
				&& treeNoIdActorApply.reason == "hierarchy actor has no persistent id"
				&& treeNoIdActor.getPersistentId().empty()
				&& !treeNoIdCompApply.selected && treeNoIdCompApply.outcome == WorldResolveOutcome::Invalid
				&& treeNoIdCompApply.reason == "hierarchy component has no persistent id"
				&& treeNoIdRoot.getPersistentId().empty();
			const bool treeMissUnchanged = treeSelection.selectionVersion == treeVersionBeforeMiss
				&& reinterpret_cast<std::uintptr_t>(treeSelection.selectedActor) == treeActorBeforeMiss
				&& reinterpret_cast<std::uintptr_t>(treeSelection.selectedComponent) == treeCompBeforeMiss
				&& treeSelection.kind == treeKindBeforeMiss
				&& treeStack.getDepth() == treeDepthBeforeMiss && treeStack.getStateRevision() == treeRevBeforeMiss;
			treeMissRejectedOk = treeEmptyRejected && treeLateRejected && treeNoIdRejected && treeMissUnchanged;
		}
	}

	// =====================================================================
	// W7 (task-23): legacy renderer-object Light/Camera inspectors (B1/B2).
	// Inside an editable World-authority session they are display-only: every
	// field is read-only with a no-op setter and a hint pointing at the Engine
	// World Light/Camera component (WorldResolved commands). Legacy scenes (no
	// World, or a non-editable session) keep the original writable inspectors.
	// =====================================================================
	bool legacyLightInspectorReadOnlyOk = false;
	bool legacyCameraInspectorReadOnlyOk = false;
	bool legacyInspectorLegacyEditableOk = false;
	{
		GLengine::World legacyPolicyWorld("WA Editor Legacy Inspector Probe World");
		// The panel-facing overload is a one-line delegate to this predicate
		// (EditorPanelContext.h cannot be included from inside this anonymous
		// namespace include site without nesting its forward declarations).
		const bool legacyNoWorldEditable = GL_EDITOR::legacyInspectorEditable(static_cast<const GLengine::World*>(nullptr), false);
		const bool legacyNoWorldStillEditable = GL_EDITOR::legacyInspectorEditable(static_cast<const GLengine::World*>(nullptr), true);
		const bool legacyWorldReadOnlyEditable = GL_EDITOR::legacyInspectorEditable(&legacyPolicyWorld, false);
		const bool legacyWorldEditableReadOnly = !GL_EDITOR::legacyInspectorEditable(&legacyPolicyWorld, true);

		// --- legacy PointLight: read-only in an editable World session ---
		const auto legacyLight = std::make_shared<GLframework::PointLight>();
		const float legacyLightIntensityBefore = legacyLight->getIntensity();
		const glm::vec3 legacyLightColorBefore = legacyLight->getColor();
		const float legacyLightSpecularBefore = legacyLight->getSpecularIntensity();
		const float legacyLightK0Before = legacyLight->getK0();
		const float legacyLightK1Before = legacyLight->getK1();
		const float legacyLightK2Before = legacyLight->getK2();
		const PropertyBuilder legacyLightRo = GL_EDITOR::buildLightPropertySchema(legacyLight, false);
		bool legacyLightAllReadOnly = !legacyLightRo.getProperties().empty();
		for (const PropertyDescriptor& descriptor : legacyLightRo.getProperties())
		{
			if (descriptor.kind == PropertyKind::Section)
			{
				continue;
			}
			if (!descriptor.readOnly)
			{
				legacyLightAllReadOnly = false;
			}
			// Every read-only setter is a no-op; invoking them must not write.
			if (descriptor.setFloat != nullptr) descriptor.setFloat(7.25f);
			if (descriptor.setVec3 != nullptr) descriptor.setVec3(glm::vec3(9.0f, 8.0f, 7.0f));
			if (descriptor.setBool != nullptr) descriptor.setBool(true);
			if (descriptor.setInt != nullptr) descriptor.setInt(42);
			if (descriptor.setText != nullptr) descriptor.setText("edited");
		}
		const PropertyDescriptor* legacyLightHint = findVec3Property(legacyLightRo, "Hint", PropertyKind::String);
		const bool legacyLightReadOnlyOk = legacyWorldEditableReadOnly && legacyLightAllReadOnly
			&& legacyLightHint != nullptr && legacyLightHint->readOnly
			&& legacyLightHint->getText != nullptr
			&& legacyLightHint->getText() == GL_EDITOR::legacyLightInspectorReadOnlyHint()
			&& std::string(GL_EDITOR::legacyLightInspectorReadOnlyHint()).find("Engine World Light component") != std::string::npos
			&& legacyLight->getIntensity() == legacyLightIntensityBefore
			&& legacyLight->getColor() == legacyLightColorBefore
			&& legacyLight->getSpecularIntensity() == legacyLightSpecularBefore
			&& legacyLight->getK0() == legacyLightK0Before
			&& legacyLight->getK1() == legacyLightK1Before
			&& legacyLight->getK2() == legacyLightK2Before;

		// --- legacy PointLight: writable without an editable World session ---
		const PropertyBuilder legacyLightRw = GL_EDITOR::buildLightPropertySchema(legacyLight, true);
		const PropertyDescriptor* legacyLightIntensity = findVec3Property(legacyLightRw, "Intensity", PropertyKind::Float);
		const PropertyDescriptor* legacyLightColor = findVec3Property(legacyLightRw, "Light Color", PropertyKind::Color3);
		const bool legacyLightWritableOk = legacyLightIntensity != nullptr && !legacyLightIntensity->readOnly
			&& legacyLightIntensity->getFloat != nullptr && legacyLightIntensity->setFloat != nullptr
			&& legacyLightColor != nullptr && !legacyLightColor->readOnly
			&& legacyLightColor->getVec3 != nullptr && legacyLightColor->setVec3 != nullptr;
		bool legacyLightWritableApplied = false;
		if (legacyLightWritableOk)
		{
			legacyLightIntensity->setFloat(legacyLightIntensityBefore + 0.75f);
			legacyLightWritableApplied = legacyLight->getIntensity() > legacyLightIntensityBefore + 0.5f;
			legacyLightIntensity->setFloat(legacyLightIntensityBefore);
		}

		// --- legacy PerspectiveCamera: read-only in an editable World session ---
		const auto legacyCamera = std::make_shared<PerspectiveCamera>(glm::vec3(0.0f, 0.0f, 5.0f));
		const glm::vec3 legacyCameraPositionBefore = legacyCamera->mPosition;
		const glm::vec3 legacyCameraUpBefore = legacyCamera->mUp;
		const glm::vec3 legacyCameraRightBefore = legacyCamera->mRight;
		const float legacyCameraNearBefore = legacyCamera->mNear;
		const float legacyCameraFarBefore = legacyCamera->mFar;
		const float legacyCameraFovyBefore = legacyCamera->getFovy();
		const float legacyCameraAspectBefore = legacyCamera->getAspect();
		const PropertyBuilder legacyCameraRo = GL_EDITOR::buildCameraPropertySchema(legacyCamera.get(), false);
		bool legacyCameraAllReadOnly = !legacyCameraRo.getProperties().empty();
		for (const PropertyDescriptor& descriptor : legacyCameraRo.getProperties())
		{
			if (descriptor.kind == PropertyKind::Section)
			{
				continue;
			}
			if (!descriptor.readOnly)
			{
				legacyCameraAllReadOnly = false;
			}
			if (descriptor.setFloat != nullptr) descriptor.setFloat(7.25f);
			if (descriptor.setVec3 != nullptr) descriptor.setVec3(glm::vec3(9.0f, 8.0f, 7.0f));
			if (descriptor.setBool != nullptr) descriptor.setBool(true);
			if (descriptor.setInt != nullptr) descriptor.setInt(42);
			if (descriptor.setText != nullptr) descriptor.setText("edited");
		}
		const PropertyDescriptor* legacyCameraHint = findVec3Property(legacyCameraRo, "Hint", PropertyKind::String);
		const bool legacyCameraReadOnlyOk = legacyWorldEditableReadOnly && legacyCameraAllReadOnly
			&& legacyCameraHint != nullptr && legacyCameraHint->readOnly
			&& legacyCameraHint->getText != nullptr
			&& legacyCameraHint->getText() == GL_EDITOR::legacyCameraInspectorReadOnlyHint()
			&& std::string(GL_EDITOR::legacyCameraInspectorReadOnlyHint()).find("Engine World Camera component") != std::string::npos
			&& legacyCamera->mPosition == legacyCameraPositionBefore
			&& legacyCamera->mUp == legacyCameraUpBefore
			&& legacyCamera->mRight == legacyCameraRightBefore
			&& legacyCamera->mNear == legacyCameraNearBefore
			&& legacyCamera->mFar == legacyCameraFarBefore
			&& legacyCamera->getFovy() == legacyCameraFovyBefore
			&& legacyCamera->getAspect() == legacyCameraAspectBefore;

		// --- legacy PerspectiveCamera: writable without an editable World session ---
		const PropertyBuilder legacyCameraRw = GL_EDITOR::buildCameraPropertySchema(legacyCamera.get(), true);
		const PropertyDescriptor* legacyCameraNear = findVec3Property(legacyCameraRw, "Near", PropertyKind::InputFloat);
		const PropertyDescriptor* legacyCameraPosition = findVec3Property(legacyCameraRw, "Position", PropertyKind::Vec3);
		const bool legacyCameraWritableOk = legacyCameraNear != nullptr && !legacyCameraNear->readOnly
			&& legacyCameraNear->getFloat != nullptr && legacyCameraNear->setFloat != nullptr
			&& legacyCameraPosition != nullptr && !legacyCameraPosition->readOnly
			&& legacyCameraPosition->getVec3 != nullptr && legacyCameraPosition->setVec3 != nullptr;
		bool legacyCameraWritableApplied = false;
		if (legacyCameraWritableOk)
		{
			legacyCameraNear->setFloat(legacyCameraNearBefore + 0.25f);
			legacyCameraWritableApplied = legacyCamera->mNear > legacyCameraNearBefore + 0.1f;
			legacyCameraNear->setFloat(legacyCameraNearBefore);
		}

		legacyLightInspectorReadOnlyOk = legacyLightReadOnlyOk;
		legacyCameraInspectorReadOnlyOk = legacyCameraReadOnlyOk;
		legacyInspectorLegacyEditableOk = legacyNoWorldEditable && legacyNoWorldStillEditable
			&& legacyWorldReadOnlyEditable && legacyLightWritableOk && legacyLightWritableApplied
			&& legacyCameraWritableOk && legacyCameraWritableApplied;
	}

	const bool passed = identityIndexOk && sameNameDistinctIdOk && readOnlyTableOk && unmappedAmbiguousOk
		&& commitRevisionOk && stalePickRejectedOk && generationScopedOk && deleteUndoIdentityOk
		&& routeEditableOk && inspectorSchemaOk && singleWritePathOk && objectOnlyIsolationOk
		&& nonFiniteRejectedOk && readOnlyRouteOk && unmappedRouteOk && staleRouteRejectedOk
		&& snapshotCommandOk && snapshotDirtyPreservedOk && snapshotNonFiniteOk
		&& treeRouteOk && treeSameNameDistinctOk && treeStaleRejectedOk && treeDeleteUndoOk
		&& treeReadOnlyOk && treeMissRejectedOk
		&& legacyLightInspectorReadOnlyOk && legacyCameraInspectorReadOnlyOk && legacyInspectorLegacyEditableOk;
	reportLine(std::string("World authority editor stats: identityIndex=") + yesNo(identityIndexOk)
		+ ", sameNameDistinctId=" + yesNo(sameNameDistinctIdOk)
		+ ", readOnlyTable=" + yesNo(readOnlyTableOk)
		+ ", unmappedAmbiguous=" + yesNo(unmappedAmbiguousOk)
		+ ", commitRevision=" + yesNo(commitRevisionOk)
		+ ", stalePickRejected=" + yesNo(stalePickRejectedOk)
		+ ", generationScoped=" + yesNo(generationScopedOk)
		+ ", deleteUndoIdentity=" + yesNo(deleteUndoIdentityOk)
		+ ", routeEditable=" + yesNo(routeEditableOk)
		+ ", inspectorSchema=" + yesNo(inspectorSchemaOk)
		+ ", singleWritePath=" + yesNo(singleWritePathOk)
		+ ", objectOnlyIsolation=" + yesNo(objectOnlyIsolationOk)
		+ ", nonFiniteRejected=" + yesNo(nonFiniteRejectedOk)
		+ ", readOnlyRoute=" + yesNo(readOnlyRouteOk)
		+ ", unmappedRoute=" + yesNo(unmappedRouteOk)
		+ ", staleRouteRejected=" + yesNo(staleRouteRejectedOk)
		+ ", snapshotCommand=" + yesNo(snapshotCommandOk)
		+ ", snapshotDirtyPreserved=" + yesNo(snapshotDirtyPreservedOk)
		+ ", snapshotNonFinite=" + yesNo(snapshotNonFiniteOk)
		+ ", treeRoute=" + yesNo(treeRouteOk)
		+ ", treeSameNameDistinct=" + yesNo(treeSameNameDistinctOk)
		+ ", treeStaleRejected=" + yesNo(treeStaleRejectedOk)
		+ ", treeDeleteUndo=" + yesNo(treeDeleteUndoOk)
		+ ", treeReadOnly=" + yesNo(treeReadOnlyOk)
		+ ", treeMissRejected=" + yesNo(treeMissRejectedOk)
		+ ", legacyLightInspectorReadOnly=" + yesNo(legacyLightInspectorReadOnlyOk)
		+ ", legacyCameraInspectorReadOnly=" + yesNo(legacyCameraInspectorReadOnlyOk)
		+ ", legacyInspectorLegacyEditable=" + yesNo(legacyInspectorLegacyEditableOk)
		+ ", passed=" + yesNo(passed));
	if (!passed)
	{
		GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
	}
	return passed;
}
