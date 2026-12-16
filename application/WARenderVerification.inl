// World-authority plan, RENDER track: W3 (pre-authority render projection) + W4
// (light/camera target input, candidate failure keeps old authority and
// display, camera/browse state). Requirements:
// world-authority/docs/06-verification.md V05-V08 render parts, V12, V14.
// Owner: save-p2. Runs inside reportWorldAuthority (anonymous namespace of
// RuntimeSceneGeometrySourceVerification.cpp): reportLine / yesNo / GL_EDITOR /
// GLengine are available.
//
// Contract: print exactly one "World authority render stats: ..." line whose
// last fields are ", passed=yes" or ", passed=no", return that boolean, and call
// GL_RUNTIME::RuntimeVerificationOutcome::markFailed() when false.
//
// W3 part (this file, V05/V06): the projection is derived from the engine World
// alone (stage), validated, then published into a render Scene. Every matrix
// below is compared against an independent composition (parentWorld * T * S *
// Rx * Ry * Rz, the documented column-vector convention of SceneComponent), not
// against the builder's own result. A fault injected into the second visited
// node must leave the previously published scene, its matrices, its parent
// links, its resource identity and the projection version untouched.
bool reportWARender(GLframework::AppRuntimeContext& context)
{
	using GL_SCENE::WorldProjectionStageOptions;
	using GL_SCENE::WorldProjectionStageResult;
	using GL_SCENE::WorldSceneBuildStats;

	const auto near = [](float left, float right, float epsilon = 1.0e-5f) -> bool
	{
		return std::isfinite(left) && std::isfinite(right) && std::fabs(left - right) <= epsilon;
	};
	const auto matricesNear = [&near](const glm::mat4& left, const glm::mat4& right) -> bool
	{
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				if (!near(left[column][row], right[column][row]))
				{
					return false;
				}
			}
		}
		return true;
	};
	const auto matricesExact = [](const glm::mat4& left, const glm::mat4& right) -> bool
	{
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				if (!(left[column][row] == right[column][row]))
				{
					return false;
				}
			}
		}
		return true;
	};

	// Independent reference: parentWorld * T * S * Rx * Ry * Rz.
	const auto localMatrix = [](
		const GLengine::Vector3& location,
		const GLengine::Vector3& rotationDegrees,
		const GLengine::Vector3& scale) -> glm::mat4
	{
		glm::mat4 matrix = glm::translate(glm::mat4(1.0f), glm::vec3(location.x, location.y, location.z));
		matrix = glm::scale(matrix, glm::vec3(scale.x, scale.y, scale.z));
		matrix = glm::rotate(matrix, glm::radians(rotationDegrees.x), glm::vec3(1.0f, 0.0f, 0.0f));
		matrix = glm::rotate(matrix, glm::radians(rotationDegrees.y), glm::vec3(0.0f, 1.0f, 0.0f));
		matrix = glm::rotate(matrix, glm::radians(rotationDegrees.z), glm::vec3(0.0f, 0.0f, 1.0f));
		return matrix;
	};
	const auto makeTransform = [](
		const GLengine::Vector3& location,
		const GLengine::Vector3& rotationDegrees,
		const GLengine::Vector3& scale) -> GLengine::Transform
	{
		GLengine::Transform transform{};
		transform.location = location;
		transform.rotation = rotationDegrees;
		transform.scale = scale;
		return transform;
	};

	struct SceneNodeState
	{
		const GLframework::Object* object{ nullptr };
		const GLframework::Object* parent{ nullptr };
		glm::mat4 model{ 1.0f };
	};
	const auto flattenScene = [](const std::shared_ptr<GLframework::Scene>& scene) -> std::vector<SceneNodeState>
	{
		std::vector<SceneNodeState> nodes{};
		if (!scene)
		{
			return nodes;
		}
		const auto walk = [&nodes](auto&& self, const std::shared_ptr<GLframework::Object>& object, const GLframework::Object* parent) -> void
		{
			if (!object)
			{
				return;
			}
			nodes.push_back(SceneNodeState{ object.get(), parent, object->getModelMatrix() });
			const std::vector<std::shared_ptr<GLframework::Object>> children = object->getChildren();
			for (const std::shared_ptr<GLframework::Object>& child : children)
			{
				self(self, child, object.get());
			}
		};
		const std::vector<std::shared_ptr<GLframework::Object>> roots = scene->getChildren();
		for (const std::shared_ptr<GLframework::Object>& root : roots)
		{
			walk(walk, root, scene.get());
		}
		return nodes;
	};
	const auto sameSceneState = [&matricesExact](const std::vector<SceneNodeState>& left, const std::vector<SceneNodeState>& right) -> bool
	{
		if (left.size() != right.size())
		{
			return false;
		}
		for (std::size_t i = 0; i < left.size(); ++i)
		{
			if (left[i].object != right[i].object || left[i].parent != right[i].parent
				|| !matricesExact(left[i].model, right[i].model))
			{
				return false;
			}
		}
		return true;
	};
	const auto countOccurrences = [](const std::vector<SceneNodeState>& nodes, const GLframework::Object* object) -> int
	{
		int count = 0;
		for (const SceneNodeState& node : nodes)
		{
			if (node.object == object)
			{
				++count;
			}
		}
		return count;
	};

	bool matrixConventionOk = false;
	bool emptyParentTransformOk = false;
	bool nestedChainOk = false;
	bool nonUniformScaleOk = false;
	bool singularPreservedOk = false;
	bool stageMatchesExpectedOk = false;
	bool publishMatchesStageOk = false;
	bool eachNodeOnceOk = false;
	bool republishIdentityOk = false;
	bool subtreeMoveOk = false;
	bool reparentOk = false;
	bool independentUntouchedOk = false;
	bool faultRejectedOk = false;
	bool faultKeepsTreeOk = false;
	bool faultKeepsOldVersionOk = false;
	bool faultReleasesCandidateOk = false;
	bool foreignParentRejectedOk = false;
	bool displayRecordedOk = false;
	bool displayFrameAdvancesOk = false;
	bool displayMatchesPublishedOk = false;
	bool displayDeterministicOk = false;

	GLengine::World waWorld("WA Render Projection Probe World");
	GLengine::Level* waLevel = waWorld.getPersistentLevel();
	const std::shared_ptr<GLframework::Scene> waScene = std::make_shared<GLframework::Scene>();

	const GLengine::Vector3 zeroRotation{ 0.0f, 0.0f, 0.0f };
	const GLengine::Vector3 zeroLocation{ 0.0f, 0.0f, 0.0f };
	const GLengine::Vector3 unitScale{ 1.0f, 1.0f, 1.0f };
	const GLengine::Vector3 pLocation{ 3.0f, 0.0f, 0.0f };
	const GLengine::Vector3 pMovedLocation{ 5.0f, 0.0f, 0.0f };
	const GLengine::Vector3 pRotation{ 0.0f, 0.0f, 90.0f };
	const GLengine::Vector3 pScale{ 2.0f, 1.0f, 1.0f };
	const GLengine::Vector3 aLocation{ 1.0f, 0.0f, 0.0f };
	const GLengine::Vector3 a2Location{ 0.0f, 1.0f, 0.0f };
	const GLengine::Vector3 a2Rotation{ 0.0f, 45.0f, 0.0f };
	const GLengine::Vector3 a2Scale{ 1.5f, 0.5f, 1.0f };
	const GLengine::Vector3 bLocation{ -2.0f, 0.5f, 1.0f };
	const GLengine::Vector3 bRotation{ 0.0f, 30.0f, 0.0f };
	const GLengine::Vector3 sScale{ 0.0f, 0.0f, 0.0f };

	const std::string keyP = "component:wa-render:p:root";
	const std::string keyA = "component:wa-render:a:root";
	const std::string keyA2 = "component:wa-render:a2:root";
	const std::string keyB = "component:wa-render:b:root";
	const std::string keyS = "component:wa-render:s:root";

	GLengine::SceneComponent* compP = nullptr;
	GLengine::SceneComponent* compA = nullptr;
	GLengine::SceneComponent* compB = nullptr;
	std::shared_ptr<GLframework::Object> objA{};
	std::shared_ptr<GLframework::Object> objA2{};
	std::shared_ptr<GLframework::Object> objB{};
	std::shared_ptr<GLframework::Object> objS{};

	// ------------------------------------------------------------------
	// Probe world: P is an EMPTY parent (no render object), A and A2 are
	// rendered nodes two levels below it, B is an independent rendered branch,
	// S carries a singular (zero) scale.
	// ------------------------------------------------------------------
	if (waLevel != nullptr)
	{
		const auto spawnLegacy = [waLevel](
			const std::string& actorName,
			const std::string& actorId,
			const std::string& componentId,
			const std::shared_ptr<GLframework::Object>& object) -> GLengine::Actor&
		{
			GLengine::Actor& actor = waLevel->spawnActor<GLengine::Actor>(actorName);
			GLengine::LegacyObjectComponent& legacy = actor.createComponent<GLengine::LegacyObjectComponent>(object, actorName + " Root");
			legacy.setPersistentId(componentId);
			actor.setRootComponent(&legacy);
			actor.setPersistentId(actorId);
			return actor;
		};

		GLengine::Actor& actorP = waLevel->spawnActor<GLengine::Actor>("WA P");
		compP = &actorP.createComponent<GLengine::SceneComponent>("WA P Root");
		compP->setPersistentId(keyP);
		compP->setRelativeTransform(makeTransform(pLocation, pRotation, pScale));
		actorP.setPersistentId("actor:wa-render:p");
		actorP.setRootComponent(compP);

		objA = std::make_shared<GLframework::Object>();
		objA2 = std::make_shared<GLframework::Object>();
		objB = std::make_shared<GLframework::Object>();
		objS = std::make_shared<GLframework::Object>();

		GLengine::Actor& actorA = spawnLegacy("WA A", "actor:wa-render:a", keyA, objA);
		compA = actorA.getRootComponent();
		compA->attachTo(compP);
		compA->setRelativeTransform(makeTransform(aLocation, zeroRotation, unitScale));

		GLengine::Actor& actorA2 = spawnLegacy("WA A2", "actor:wa-render:a2", keyA2, objA2);
		actorA2.getRootComponent()->attachTo(compA);
		actorA2.getRootComponent()->setRelativeTransform(makeTransform(a2Location, a2Rotation, a2Scale));

		GLengine::Actor& actorB = spawnLegacy("WA B", "actor:wa-render:b", keyB, objB);
		compB = actorB.getRootComponent();
		compB->setRelativeTransform(makeTransform(bLocation, bRotation, unitScale));

		GLengine::Actor& actorS = spawnLegacy("WA S", "actor:wa-render:s", keyS, objS);
		actorS.getRootComponent()->setRelativeTransform(makeTransform(zeroLocation, zeroRotation, sScale));
	}

	const glm::mat4 localP = localMatrix(pLocation, pRotation, pScale);
	const glm::mat4 localA = localMatrix(aLocation, zeroRotation, unitScale);
	const glm::mat4 localA2 = localMatrix(a2Location, a2Rotation, a2Scale);
	const glm::mat4 localB = localMatrix(bLocation, bRotation, unitScale);
	const glm::mat4 localS = localMatrix(zeroLocation, zeroRotation, sScale);

	const glm::mat4 expectedA = localP * localA;
	const glm::mat4 expectedA2 = expectedA * localA2;
	const glm::mat4 expectedB = localB;
	const glm::mat4 expectedS = localS;

	const std::uint64_t versionStart = GL_SCENE::worldProjectionVersion();
	std::uint64_t versionAfterPublish = versionStart;

	const auto findNode = [](const WorldProjectionStageResult& staged, const std::string& key) -> const GL_SCENE::WorldProjectionNode*
	{
		const auto found = staged.nodeIndex.find(key);
		if (found == staged.nodeIndex.end() || found->second >= staged.nodes.size())
		{
			return nullptr;
		}
		return &staged.nodes[found->second];
	};

	// ------------------------------------------------------------------
	// V05: stage the world and compare with the independent composition.
	// ------------------------------------------------------------------
	{
		const WorldProjectionStageResult staged = GL_SCENE::stageWorldProjection(waWorld);
		const GL_SCENE::WorldProjectionNode* nodeA = findNode(staged, keyA);
		const GL_SCENE::WorldProjectionNode* nodeA2 = findNode(staged, keyA2);
		const GL_SCENE::WorldProjectionNode* nodeB = findNode(staged, keyB);
		const GL_SCENE::WorldProjectionNode* nodeS = findNode(staged, keyS);

		const bool shapeOk = staged.ok && staged.error.empty() && staged.nodes.size() == 4 && staged.visitedActors == 5
			&& staged.visitedSceneComponents == 5 && staged.cameraObjects == 0 && staged.duplicateKeys == 0
			&& nodeA != nullptr && nodeA2 != nullptr && nodeB != nullptr && nodeS != nullptr;

		// Engine convention (SceneComponent::getWorldMatrix / Object: T * S *
		// Rx * Ry * Rz, ADR-E020): P places A's local origin (1,0,0) at
		// (3,1,0): the rotation acts before the scale. (A plain T*R*S reading
		// would give (3,2,0); the engine deliberately keeps T*S*R.)
		matrixConventionOk = nodeA != nullptr && near(nodeA->worldMatrix[3][0], 3.0f)
			&& near(nodeA->worldMatrix[3][1], 1.0f) && near(nodeA->worldMatrix[3][2], 0.0f);
		emptyParentTransformOk = nodeA != nullptr && nodeA->parentKey.empty() && nodeA->object == objA
			&& matricesNear(nodeA->worldMatrix, expectedA);
		nestedChainOk = nodeA2 != nullptr && nodeA2->parentKey == keyA && nodeA2->object == objA2
			&& matricesNear(nodeA2->worldMatrix, expectedA2);
		nonUniformScaleOk = nodeA2 != nullptr && nodeA != nullptr
			&& matricesNear(nodeA2->worldMatrix, expectedA2)
			&& !matricesNear(nodeA2->worldMatrix, expectedA * localMatrix(a2Location, a2Rotation, unitScale))
			&& near(nodeA2->worldMatrix[0][0] * nodeA2->worldMatrix[0][0] + nodeA2->worldMatrix[0][1] * nodeA2->worldMatrix[0][1]
				+ nodeA2->worldMatrix[0][2] * nodeA2->worldMatrix[0][2], 1.625f);
		singularPreservedOk = nodeS != nullptr && matricesNear(nodeS->worldMatrix, expectedS)
			&& std::isfinite(nodeS->worldMatrix[0][0]) && near(glm::determinant(nodeS->worldMatrix), 0.0f);
		stageMatchesExpectedOk = shapeOk
			&& nodeA->parentKey.empty() && matricesNear(nodeA->worldMatrix, expectedA)
			&& nodeA2->parentKey == keyA && matricesNear(nodeA2->worldMatrix, expectedA2)
			&& nodeB->parentKey.empty() && matricesNear(nodeB->worldMatrix, expectedB)
			&& nodeS->parentKey.empty() && matricesNear(nodeS->worldMatrix, expectedS)
			&& nodeB->object == objB && nodeS->object == objS;
	}
	(void)emptyParentTransformOk;
	(void)nonUniformScaleOk;
	(void)singularPreservedOk;

	// ------------------------------------------------------------------
	// V05: publish into an empty render Scene and check the rendered nodes.
	// ------------------------------------------------------------------
	{
		const WorldProjectionStageResult staged = GL_SCENE::stageWorldProjection(waWorld);
		WorldSceneBuildStats stats{};
		std::string error;
		const bool published = GL_SCENE::publishWorldProjection(staged, waScene, &stats, &error);
		versionAfterPublish = GL_SCENE::worldProjectionVersion();
		const std::vector<SceneNodeState> sceneNodes = flattenScene(waScene);

		publishMatchesStageOk = published && error.empty() && stats.sceneObjects == 4 && stats.rootObjects == 3
			&& stats.attachedObjects == 1 && stats.visitedActors == 5 && stats.visitedSceneComponents == 5
			&& versionAfterPublish == versionStart + 1 && sceneNodes.size() == 4
			&& objA->getParent().get() == waScene.get() && objA2->getParent().get() == objA.get()
			&& objB->getParent().get() == waScene.get() && objS->getParent().get() == waScene.get()
			&& matricesNear(objA->getModelMatrix(), expectedA) && matricesNear(objA2->getModelMatrix(), expectedA2)
			&& matricesNear(objB->getModelMatrix(), expectedB) && matricesNear(objS->getModelMatrix(), expectedS)
			&& matricesExact(objA->getModelMatrix(), expectedA);
		eachNodeOnceOk = sceneNodes.size() == 4 && countOccurrences(sceneNodes, objA.get()) == 1
			&& countOccurrences(sceneNodes, objA2.get()) == 1 && countOccurrences(sceneNodes, objB.get()) == 1
			&& countOccurrences(sceneNodes, objS.get()) == 1
			&& staged.nodes.size() == 4 && staged.nodeIndex.size() == 4
			&& staged.visitedSceneComponents == 5;

		// Republishing the same world keeps resource identity and matrices, and
		// advances the projection version exactly once more.
		const WorldProjectionStageResult again = GL_SCENE::stageWorldProjection(waWorld);
		const GL_SCENE::WorldProjectionSnapshot before = GL_SCENE::snapshotWorldProjection(staged);
		const GL_SCENE::WorldProjectionSnapshot after = GL_SCENE::snapshotWorldProjection(again);
		const GL_SCENE::WorldProjectionDiff diff = GL_SCENE::compareWorldProjectionSnapshots(before, after);
		WorldSceneBuildStats statsAgain{};
		std::string errorAgain;
		const bool publishedAgain = GL_SCENE::publishWorldProjection(again, waScene, &statsAgain, &errorAgain);
		const std::vector<SceneNodeState> sceneNodesAgain = flattenScene(waScene);
		const std::uint64_t versionAfterAgain = GL_SCENE::worldProjectionVersion();
		republishIdentityOk = publishedAgain && errorAgain.empty() && diff.same && diff.compared == 4
			&& diff.missing == 0 && diff.matrixMismatch == 0 && diff.resourceMismatch == 0 && diff.parentMismatch == 0
			&& before.nodes.count(keyB) == 1 && after.nodes.count(keyB) == 1
			&& before.nodes.at(keyB).resource == reinterpret_cast<std::uintptr_t>(objB.get())
			&& after.nodes.at(keyB).resource == before.nodes.at(keyB).resource
			&& versionAfterAgain == versionAfterPublish + 1 && sceneNodesAgain.size() == 4
			&& sameSceneState(sceneNodes, sceneNodesAgain) && statsAgain.sceneObjects == 4;
	}

	// ------------------------------------------------------------------
	// V05: subtree move (P moved): descendants follow, independent B does not.
	// ------------------------------------------------------------------
	{
		compP->setRelativeTransform(makeTransform(pMovedLocation, pRotation, pScale));
		const glm::mat4 movedP = localMatrix(pMovedLocation, pRotation, pScale);
		const glm::mat4 movedA = movedP * localA;
		const glm::mat4 movedA2 = movedA * localA2;

		const WorldProjectionStageResult staged = GL_SCENE::stageWorldProjection(waWorld);
		const GL_SCENE::WorldProjectionNode* nodeA = findNode(staged, keyA);
		const GL_SCENE::WorldProjectionNode* nodeA2 = findNode(staged, keyA2);
		const GL_SCENE::WorldProjectionNode* nodeB = findNode(staged, keyB);
		const bool stageOk = staged.ok && staged.nodes.size() == 4 && nodeA != nullptr && nodeA2 != nullptr && nodeB != nullptr
			&& matricesNear(nodeA->worldMatrix, movedA) && matricesNear(nodeA2->worldMatrix, movedA2)
			&& nodeA2->parentKey == keyA;

		WorldSceneBuildStats stats{};
		std::string error;
		const bool published = GL_SCENE::publishWorldProjection(staged, waScene, &stats, &error);
		const std::uint64_t versionMoved = GL_SCENE::worldProjectionVersion();
		subtreeMoveOk = stageOk && published && error.empty() && stats.sceneObjects == 4
			&& nodeB->parentKey.empty() && near(nodeA->worldMatrix[3][0], 5.0f) && near(nodeA->worldMatrix[3][1], 1.0f)
			&& matricesNear(objA->getModelMatrix(), movedA) && matricesNear(objA2->getModelMatrix(), movedA2)
			&& versionMoved == versionAfterPublish + 2;

		independentUntouchedOk = nodeB != nullptr && matricesNear(nodeB->worldMatrix, expectedB)
			&& nodeB->object == objB && nodeB->parentKey.empty()
			&& objB->getParent().get() == waScene.get() && matricesExact(objB->getModelMatrix(), expectedB);
		(void)reparentOk;
	}

	// ------------------------------------------------------------------
	// V05: reparent A (with its descendant A2) under the independent branch B.
	// ------------------------------------------------------------------
	{
		compA->attachTo(compB);
		const glm::mat4 reparentedA = localMatrix(bLocation, bRotation, unitScale) * localA;
		const glm::mat4 reparentedA2 = reparentedA * localA2;

		const WorldProjectionStageResult staged = GL_SCENE::stageWorldProjection(waWorld);
		const GL_SCENE::WorldProjectionNode* nodeA = findNode(staged, keyA);
		const GL_SCENE::WorldProjectionNode* nodeA2 = findNode(staged, keyA2);
		WorldSceneBuildStats stats{};
		std::string error;
		const bool published = GL_SCENE::publishWorldProjection(staged, waScene, &stats, &error);
		reparentOk = staged.ok && staged.nodes.size() == 4 && nodeA != nullptr && nodeA2 != nullptr
			&& nodeA->parentKey == keyB && nodeA2->parentKey == keyA
			&& matricesNear(nodeA->worldMatrix, reparentedA) && matricesNear(nodeA2->worldMatrix, reparentedA2)
			&& published && error.empty() && stats.sceneObjects == 4 && stats.rootObjects == 2 && stats.attachedObjects == 2
			&& objA->getParent().get() == objB.get() && objA2->getParent().get() == objA.get()
			&& matricesNear(objA->getModelMatrix(), reparentedA) && matricesNear(objA2->getModelMatrix(), reparentedA2);

		// Restore the original hierarchy and transform for the fault and
		// display-frame probes below.
		compA->attachTo(compP);
		compP->setRelativeTransform(makeTransform(pLocation, pRotation, pScale));
		const WorldProjectionStageResult restored = GL_SCENE::stageWorldProjection(waWorld);
		WorldSceneBuildStats restoreStats{};
		std::string restoreError;
		const bool restoredOk = GL_SCENE::publishWorldProjection(restored, waScene, &restoreStats, &restoreError);
		reparentOk = reparentOk && restored.ok && restoredOk && restoreError.empty()
			&& restoreStats.sceneObjects == 4 && restoreStats.rootObjects == 3 && restoreStats.attachedObjects == 1
			&& matricesNear(objA->getModelMatrix(), expectedA) && matricesNear(objA2->getModelMatrix(), expectedA2)
			&& objA->getParent().get() == waScene.get() && objA2->getParent().get() == objA.get();
	}

	// ------------------------------------------------------------------
	// V06: inject a stage fault at the second visited node (A2). The old scene
	// must stay untouched; the failed candidate must release its references.
	// ------------------------------------------------------------------
	{
		const std::uint64_t versionBeforeFault = GL_SCENE::worldProjectionVersion();
		const std::vector<SceneNodeState> stateBeforeFault = flattenScene(waScene);
		const long useA = objA.use_count();
		const long useA2 = objA2.use_count();
		const long useB = objB.use_count();
		const long useS = objS.use_count();
		bool publishRejectedOk = false;
		{
			WorldProjectionStageOptions options{};
			options.failAtNode = 1;
			const WorldProjectionStageResult failed = GL_SCENE::stageWorldProjection(waWorld, options);
			faultRejectedOk = !failed.ok && failed.error.find("injected projection fault at node 1") != std::string::npos
				&& failed.nodes.size() == 1 && failed.nodes[0].key == keyA;

			WorldSceneBuildStats failStats{};
			std::string failError;
			const bool failedPublish = GL_SCENE::publishWorldProjection(failed, waScene, &failStats, &failError);
			publishRejectedOk = !failedPublish && !failError.empty() && failError.find("injected projection fault") != std::string::npos
				&& failStats.sceneObjects == 0;
		}
		faultRejectedOk = faultRejectedOk && publishRejectedOk;
		faultKeepsOldVersionOk = GL_SCENE::worldProjectionVersion() == versionBeforeFault;
		faultKeepsTreeOk = sameSceneState(flattenScene(waScene), stateBeforeFault)
			&& objA->getParent().get() == waScene.get() && objA2->getParent().get() == objA.get()
			&& objB->getParent().get() == waScene.get() && objS->getParent().get() == waScene.get();
		faultReleasesCandidateOk = objA.use_count() == useA && objA2.use_count() == useA2
			&& objB.use_count() == useB && objS.use_count() == useS;

		// After the fault the next successful publish still renders the
		// complete, correct tree (the old nodes were never contaminated).
		const WorldProjectionStageResult fresh = GL_SCENE::stageWorldProjection(waWorld);
		WorldSceneBuildStats freshStats{};
		std::string freshError;
		const bool republished = GL_SCENE::publishWorldProjection(fresh, waScene, &freshStats, &freshError);
		faultKeepsOldVersionOk = faultKeepsOldVersionOk && republished && freshError.empty()
			&& GL_SCENE::worldProjectionVersion() == versionBeforeFault + 1 && freshStats.sceneObjects == 4
			&& matricesNear(objA->getModelMatrix(), expectedA) && matricesNear(objA2->getModelMatrix(), expectedA2);
	}

	// ------------------------------------------------------------------
	// V06: the display snapshot recorded for each frame must describe the
	// scene that is actually published. A new projection bumps the version and
	// changes the recorded graph; a rejected one leaves both unchanged.
	// ------------------------------------------------------------------
	{
		const std::shared_ptr<GLframework::Scene> previousScene = context.renderResources.sceneOffScreen();
		context.renderResources.sceneOffScreen() = waScene;
		GL_RUNTIME::RuntimeFrameDisplayRecorder::reset();

		const GL_RUNTIME::RuntimeFrameDisplaySnapshot display1 = [&context]()
		{
			GL_RUNTIME::RuntimeFrameDisplayRecorder::record(context, 1280, 720);
			return GL_RUNTIME::RuntimeFrameDisplayRecorder::snapshot();
		}();

		const Camera* camera = context.cameraLights.camera;
		bool cameraOk = true;
		if (camera != nullptr)
		{
			cameraOk = near(display1.cameraPosition.x, camera->mPosition.x) && near(display1.cameraPosition.y, camera->mPosition.y)
				&& near(display1.cameraPosition.z, camera->mPosition.z) && near(display1.cameraUp.x, camera->mUp.x)
				&& near(display1.cameraUp.y, camera->mUp.y) && near(display1.cameraUp.z, camera->mUp.z);
			if (const auto* perspective = dynamic_cast<const PerspectiveCamera*>(camera))
			{
				cameraOk = cameraOk && near(display1.cameraAspect, perspective->getAspect());
			}
		}
		std::size_t livePointLights = 0;
		for (const std::shared_ptr<GLframework::PointLight>& light : context.cameraLights.pointLights)
		{
			if (light)
			{
				++livePointLights;
			}
		}
		displayRecordedOk = display1.valid && display1.frameId == 1
			&& display1.projectionVersion == GL_SCENE::worldProjectionVersion()
			&& display1.framebufferWidth == 1280 && display1.framebufferHeight == 720
			&& display1.sceneNodeCount == 4 && display1.matrixChecksum != 0
			&& display1.pointLightCount == livePointLights
			&& display1.hasAmbientLight == (context.cameraLights.ambientLight != nullptr)
			&& display1.hasDirectionalLight == (context.cameraLights.dirLight != nullptr)
			&& display1.hasSpotLight == (context.cameraLights.spotLight != nullptr) && cameraOk;

		// Publish a changed world: version + graph must both advance.
		compP->setRelativeTransform(makeTransform(pMovedLocation, pRotation, pScale));
		const WorldProjectionStageResult movedStage = GL_SCENE::stageWorldProjection(waWorld);
		WorldSceneBuildStats movedStats{};
		std::string movedError;
		const bool movedPublished = GL_SCENE::publishWorldProjection(movedStage, waScene, &movedStats, &movedError);
		const GL_RUNTIME::RuntimeFrameDisplaySnapshot display2 = [&context]()
		{
			GL_RUNTIME::RuntimeFrameDisplayRecorder::record(context, 1280, 720);
			return GL_RUNTIME::RuntimeFrameDisplayRecorder::snapshot();
		}();
		displayFrameAdvancesOk = movedPublished && movedError.empty() && movedStats.sceneObjects == 4
			&& display2.valid && display2.frameId == display1.frameId + 1
			&& display2.projectionVersion == GL_SCENE::worldProjectionVersion()
			&& display2.projectionVersion == display1.projectionVersion + 1
			&& display2.sceneNodeCount == 4 && display2.matrixChecksum != display1.matrixChecksum;
		bool displayMatchesPublished = movedPublished && movedError.empty()
			&& movedStats.sceneObjects == static_cast<int>(display2.sceneNodeCount)
			&& movedStats.sceneObjects == 4 && movedStats.rootObjects == 3;
		for (const GL_SCENE::WorldProjectionNode& node : movedStage.nodes)
		{
			if (!node.object || !matricesNear(node.object->getModelMatrix(), node.worldMatrix))
			{
				displayMatchesPublished = false;
			}
		}
		displayMatchesPublishedOk = displayMatchesPublished;

		// Restore and publish: the recorded graph must return to the first
		// checksum (deterministic), with another fresh frame id and version.
		compP->setRelativeTransform(makeTransform(pLocation, pRotation, pScale));
		const WorldProjectionStageResult restoredStage = GL_SCENE::stageWorldProjection(waWorld);
		WorldSceneBuildStats restoreStats{};
		std::string restoreError;
		const bool restoredPublished = GL_SCENE::publishWorldProjection(restoredStage, waScene, &restoreStats, &restoreError);
		const GL_RUNTIME::RuntimeFrameDisplaySnapshot display3 = [&context]()
		{
			GL_RUNTIME::RuntimeFrameDisplayRecorder::record(context, 1280, 720);
			return GL_RUNTIME::RuntimeFrameDisplayRecorder::snapshot();
		}();
		displayDeterministicOk = restoredPublished && restoreError.empty()
			&& display3.frameId == display1.frameId + 2
			&& display3.projectionVersion == display1.projectionVersion + 2
			&& display3.sceneNodeCount == display1.sceneNodeCount
			&& display3.matrixChecksum == display1.matrixChecksum;

		context.renderResources.sceneOffScreen() = previousScene;
	}

	// ------------------------------------------------------------------
	// V06: a candidate whose node is already attached to another Scene must be
	// rejected by publish without touching either scene.
	// ------------------------------------------------------------------
	{
		const WorldProjectionStageResult staged = GL_SCENE::stageWorldProjection(waWorld);
		const std::shared_ptr<GLframework::Scene> otherScene = std::make_shared<GLframework::Scene>();
		const bool detached = waScene->removeChild(objB);
		if (detached && objB)
		{
			otherScene->addChild(objB);
		}
		const bool attachedElsewhere = detached && objB && objB->getParent().get() == otherScene.get();
		const std::vector<SceneNodeState> stateBeforeFailure = flattenScene(waScene);
		WorldSceneBuildStats stats{};
		std::string error;
		const bool published = GL_SCENE::publishWorldProjection(staged, waScene, &stats, &error);
		foreignParentRejectedOk = staged.ok && attachedElsewhere && !published
			&& error.find("another parent") != std::string::npos
			&& sameSceneState(flattenScene(waScene), stateBeforeFailure) && objB->getParent().get() == otherScene.get();

		// Restore the probe scene: B back under waScene, then a normal publish.
		const bool moveBack = otherScene->removeChild(objB);
		if (moveBack && objB)
		{
			waScene->addChild(objB);
		}
		const WorldProjectionStageResult restoreStage = GL_SCENE::stageWorldProjection(waWorld);
		WorldSceneBuildStats restoreStats{};
		std::string restoreError;
		const bool restored = moveBack && objB->getParent().get() == waScene.get()
			&& GL_SCENE::publishWorldProjection(restoreStage, waScene, &restoreStats, &restoreError);
		foreignParentRejectedOk = foreignParentRejectedOk && restored && restoreError.empty()
			&& restoreStats.sceneObjects == 4 && objB->getParent().get() == waScene.get()
			&& matricesNear(objB->getModelMatrix(), expectedB);
	}

	const bool passed = matrixConventionOk && emptyParentTransformOk && nestedChainOk && nonUniformScaleOk
		&& singularPreservedOk && stageMatchesExpectedOk && publishMatchesStageOk && eachNodeOnceOk
		&& republishIdentityOk && subtreeMoveOk && reparentOk && independentUntouchedOk
		&& faultRejectedOk && faultKeepsTreeOk && faultKeepsOldVersionOk && faultReleasesCandidateOk
		&& foreignParentRejectedOk && displayRecordedOk && displayFrameAdvancesOk
		&& displayMatchesPublishedOk && displayDeterministicOk;

	reportLine(std::string("World authority render stats: matrixConvention=") + yesNo(matrixConventionOk)
		+ ", emptyParentTransform=" + yesNo(emptyParentTransformOk)
		+ ", nestedChain=" + yesNo(nestedChainOk)
		+ ", nonUniformScale=" + yesNo(nonUniformScaleOk)
		+ ", singularPreserved=" + yesNo(singularPreservedOk)
		+ ", stageMatchesExpected=" + yesNo(stageMatchesExpectedOk)
		+ ", publishMatchesStage=" + yesNo(publishMatchesStageOk)
		+ ", eachNodeOnce=" + yesNo(eachNodeOnceOk)
		+ ", republishIdentity=" + yesNo(republishIdentityOk)
		+ ", subtreeMove=" + yesNo(subtreeMoveOk)
		+ ", reparent=" + yesNo(reparentOk)
		+ ", independentUntouched=" + yesNo(independentUntouchedOk)
		+ ", faultRejected=" + yesNo(faultRejectedOk)
		+ ", faultKeepsTree=" + yesNo(faultKeepsTreeOk)
		+ ", faultKeepsOldVersion=" + yesNo(faultKeepsOldVersionOk)
		+ ", faultReleasesCandidate=" + yesNo(faultReleasesCandidateOk)
		+ ", foreignParentRejected=" + yesNo(foreignParentRejectedOk)
		+ ", displayRecorded=" + yesNo(displayRecordedOk)
		+ ", displayFrameAdvances=" + yesNo(displayFrameAdvancesOk)
		+ ", displayMatchesPublished=" + yesNo(displayMatchesPublishedOk)
		+ ", displayDeterministic=" + yesNo(displayDeterministicOk)
		+ ", passed=" + yesNo(passed));
	if (!passed)
	{
		GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
	}
	return passed;
}
