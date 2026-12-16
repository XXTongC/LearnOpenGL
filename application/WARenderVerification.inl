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

	// W4: document light/camera fields are the render input.
	bool lightInputFromWorldOk = false;
	bool lightEditUndoOk = false;
	bool lightCapacityOk = false;
	bool lightSlotHandoverOk = false;
	bool lightDefaultRestoreOk = false;
	bool lightSlotsReportedOk = false;
	bool lightSaveReopenOk = false;
	bool cameraBoundCaptureOk = false;
	bool cameraAspectDisplayOnlyOk = false;
	bool cameraUnboundBrowseOk = false;
	bool cameraInactiveEditOk = false;
	bool cameraParentedRowOk = false;
	bool cameraInvalidRejectedOk = false;
	bool cameraRepeatedReloadOk = false;
	bool a07DeleteSwitchesSlotOk = false;
	bool a07UndoRestoresSlotOk = false;
	bool a07DeleteLastRestoresDefaultOk = false;
	bool a07SaveMatchesProjectionOk = false;
	bool a07RebuildMatchesSaveOk = false;

	// ==================================================================
	// W4 (V07/V08): document light/camera rows are the render input, World
	// light/camera fields flow through the existing commands and write-back,
	// and camera capture only writes the row the viewport is bound to.
	// ==================================================================
	{
		const GL_RUNTIME::RuntimeCameraLightState savedCameraLights = context.cameraLights;
		const auto nearV3 = [&near](const GLengine::Vector3& left, const GLengine::Vector3& right) -> bool
		{
			return near(left.x, right.x) && near(left.y, right.y) && near(left.z, right.z);
		};
		const auto nearGlm = [&near](const glm::vec3& left, const glm::vec3& right) -> bool
		{
			return near(left.x, right.x) && near(left.y, right.y) && near(left.z, right.z);
		};
		const auto lightComponentAt = [](GLengine::World& world, int id) -> GLengine::LightComponent*
		{
			GLengine::Level* level = world.getPersistentLevel();
			if (level == nullptr)
			{
				return nullptr;
			}
			const std::string persistentId = GLengine::Serialization::defaultSceneAssetRootPersistentId("light", id);
			for (const std::unique_ptr<GLengine::Actor>& actor : level->getActors())
			{
				if (!actor)
				{
					continue;
				}
				GLengine::SceneComponent* root = actor->getRootComponent();
				if (root != nullptr && root->getPersistentId() == persistentId)
				{
					return dynamic_cast<GLengine::LightComponent*>(root);
				}
			}
			return nullptr;
		};
		const auto cameraComponentAt = [](GLengine::World& world, int id) -> GLengine::CameraComponent*
		{
			GLengine::Level* level = world.getPersistentLevel();
			if (level == nullptr)
			{
				return nullptr;
			}
			const std::string persistentId = GLengine::Serialization::defaultSceneAssetRootPersistentId("camera", id);
			for (const std::unique_ptr<GLengine::Actor>& actor : level->getActors())
			{
				if (!actor)
				{
					continue;
				}
				GLengine::SceneComponent* root = actor->getRootComponent();
				if (root != nullptr && root->getPersistentId() == persistentId)
				{
					return dynamic_cast<GLengine::CameraComponent*>(root);
				}
			}
			return nullptr;
		};
		const auto slotReason = [](const GL_RUNTIME::DocumentLightProjectionStats& stats, int id, const std::string& kind) -> std::string
		{
			for (const GL_RUNTIME::DocumentLightSlot& slot : stats.slots)
			{
				if (slot.id == id && slot.kind == kind)
				{
					return slot.reason;
				}
			}
			return std::string("<missing>");
		};
		const auto slotActive = [](const GL_RUNTIME::DocumentLightProjectionStats& stats, int id, const std::string& kind) -> bool
		{
			for (const GL_RUNTIME::DocumentLightSlot& slot : stats.slots)
			{
				if (slot.id == id && slot.kind == kind)
				{
					return slot.active;
				}
			}
			return false;
		};

		// ---------------- lights: document rows -> render inputs ----------------
		const int forwardCapacity = std::min(4, std::max(0, GLframework::PointLightShadow::getMAX_POINT_LIGHT()));
		const int deferredCapacity = GLframework::PBRDeferredLightBuffer::maxPointLights();
		const int pointCapacity = std::min(forwardCapacity, deferredCapacity);

		const auto makeLightRow = [](int id, const std::string& className, const std::string& name,
			const GLengine::Vector3& position, float intensity) -> GLengine::Serialization::SceneAssetLight
		{
			GLengine::Serialization::SceneAssetLight row{};
			row.id = id;
			row.className = className;
			row.name = name;
			row.position = position;
			row.color = GLengine::Vector3{ 1.0f, 0.9f, 0.8f };
			row.intensity = intensity;
			row.specularIntensity = 0.4f;
			// k is a point-light attenuation; directional rows keep the default (0, 0, 1),
			// which is what the text format carries for them.
			row.k0 = className == "PointLight" ? 0.2f : 0.0f;
			row.k1 = className == "PointLight" ? 0.1f : 0.0f;
			row.k2 = className == "PointLight" ? 1.5f : 1.0f;
			row.castShadow = false;
			return row;
		};

		GLengine::Serialization::SceneAsset lightAsset{};
		// Deliberately NOT in id order: the projection has to sort by row id.
		lightAsset.lights.push_back(makeLightRow(13, "DirectionalLight", "Sun High Id", GLengine::Vector3{ 0.0f, 5.0f, 0.0f }, 7.0f));
		lightAsset.lights.push_back(makeLightRow(20 + pointCapacity - 1, "PointLight", "Point Last", GLengine::Vector3{ 4.0f, 1.0f, 3.0f }, 9.5f));
		lightAsset.lights.push_back(makeLightRow(11, "DirectionalLight", "Sun Low Id", GLengine::Vector3{ 1.0f, 5.0f, 0.0f }, 1.25f));
		lightAsset.lights.push_back(makeLightRow(10, "PointLight", "Point Ten", GLengine::Vector3{ 0.0f, 1.0f, 1.0f }, 2.0f));
		lightAsset.lights.push_back(makeLightRow(12, "PointLight", "Point Twelve", GLengine::Vector3{ 1.0f, 1.0f, 0.0f }, 4.5f));
		for (int i = 0; i + 1 < pointCapacity; ++i)
		{
			lightAsset.lights.push_back(makeLightRow(20 + i, "PointLight", "Point " + std::to_string(20 + i),
				GLengine::Vector3{ static_cast<float>(i), 1.0f, -1.0f }, 0.75f + static_cast<float>(i)));
		}
		const int totalPointRows = pointCapacity + 2;
		std::vector<int> allPointIds{};
		for (const GLengine::Serialization::SceneAssetLight& row : lightAsset.lights)
		{
			if (row.className == "PointLight")
			{
				allPointIds.push_back(row.id);
			}
		}
		std::sort(allPointIds.begin(), allPointIds.end());
		const std::vector<int> expectedActivePointIds(allPointIds.begin(),
			allPointIds.begin() + std::min<std::size_t>(static_cast<std::size_t>(pointCapacity), allPointIds.size()));
		std::vector<int> expectedOverCapacityIds(allPointIds.begin() + expectedActivePointIds.size(), allPointIds.end());
		const auto rowIntensity = [](const GLengine::Serialization::SceneAsset& asset, int id) -> float
		{
			for (const GLengine::Serialization::SceneAssetLight& row : asset.lights)
			{
				if (row.id == id)
				{
					return row.intensity;
				}
			}
			return -1.0f;
		};

		GLengine::World lightWorld("WA W4 Light Probe World");
		GLengine::Serialization::SceneAssetBuildStats lightBuildStats{};
		std::string lightBuildError{};
		const bool lightBuilt = GLengine::Serialization::SceneAssetWorldBuilder::build(lightAsset, lightWorld, &lightBuildStats, &lightBuildError);
		const GLengine::Level* lightLevel = lightWorld.getPersistentLevel();
		const bool lightWorldCreated = lightBuilt
			&& lightBuildStats.lightsCreated == static_cast<int>(lightAsset.lights.size())
			&& lightBuildStats.actorsCreated == static_cast<int>(lightAsset.lights.size())
			&& lightLevel != nullptr
			&& static_cast<int>(lightLevel->getActors().size()) == static_cast<int>(lightAsset.lights.size());

		// Sentinels standing in for the original rig: a document light must
		// replace them, and deleting every document light must restore them.
		const auto sentinelDir = std::make_shared<GLframework::DirectionalLight>();
		sentinelDir->setIntensity(0.33f);
		const auto sentinelPointA = std::make_shared<GLframework::PointLight>();
		sentinelPointA->setIntensity(0.25f);
		const auto sentinelPointB = std::make_shared<GLframework::PointLight>();
		sentinelPointB->setIntensity(0.5f);
		const std::vector<std::shared_ptr<GLframework::PointLight>> sentinelPoints{ sentinelPointA, sentinelPointB };
		const std::shared_ptr<GLframework::AmbientLight> sentinelAmbient = context.cameraLights.ambientLight;
		const std::shared_ptr<GLframework::SpotLight> sentinelSpot = context.cameraLights.spotLight;
		context.cameraLights.dirLight = sentinelDir;
		context.cameraLights.pointLights = sentinelPoints;
		context.cameraLights.defaultDirLight = nullptr;
		context.cameraLights.defaultPointLights.clear();
		context.cameraLights.lightDefaultsCaptured = false;

		GL_RUNTIME::DocumentLightProjectionStats projection{};
		const bool projected = lightWorldCreated && GL_RUNTIME::projectCommittedRenderState(context, lightAsset, &lightWorld, &projection);

		bool lightInputOk = projected && projection.defaultsCaptured && projection.directionalRowCount == 2
			&& projection.activeDirectionalId == 11 && projection.directionalFromDocument
			&& projection.pointRowCount == totalPointRows
			&& projection.activePointIds == expectedActivePointIds
			&& projection.pointLightsFromDocument
			&& context.cameraLights.ambientLight == sentinelAmbient && context.cameraLights.spotLight == sentinelSpot
			&& context.cameraLights.defaultDirLight == sentinelDir && context.cameraLights.defaultPointLights == sentinelPoints;
		if (lightInputOk)
		{
			GLengine::LightComponent* lowSun = lightComponentAt(lightWorld, 11);
			lightInputOk = lowSun != nullptr && lowSun->getLight() != nullptr
				&& context.cameraLights.dirLight == lowSun->getLight()
				&& near(context.cameraLights.dirLight->getIntensity(), 1.25f)
				&& context.cameraLights.pointLights.size() == expectedActivePointIds.size();
			for (std::size_t i = 0; i < expectedActivePointIds.size() && lightInputOk; ++i)
			{
				GLengine::LightComponent* component = lightComponentAt(lightWorld, expectedActivePointIds[i]);
				lightInputOk = component != nullptr && component->getLight() != nullptr
					&& context.cameraLights.pointLights[i] == component->getLight()
					&& near(context.cameraLights.pointLights[i]->getIntensity(), rowIntensity(lightAsset, expectedActivePointIds[i]));
			}
		}
		lightInputFromWorldOk = lightInputOk;

		// Capacity: every row is still counted, over-capacity rows stay in the
		// document but are reported, and the lowest ids occupy the slots.
		lightCapacityOk = projected && projection.pointCapacity == pointCapacity
			&& projection.forwardPointCapacity == forwardCapacity && projection.deferredPointCapacity == deferredCapacity
			&& projection.pointRowCount == static_cast<int>(allPointIds.size())
			&& static_cast<int>(context.cameraLights.pointLights.size()) == pointCapacity
			&& slotReason(projection, 13, "DirectionalLight") == "occupied-by-11"
			&& slotActive(projection, 11, "DirectionalLight") && !slotActive(projection, 13, "DirectionalLight");
		if (lightCapacityOk)
		{
			for (const int id : expectedActivePointIds)
			{
				lightCapacityOk = lightCapacityOk && slotActive(projection, id, "PointLight")
					&& slotReason(projection, id, "PointLight").empty();
			}
			for (const int id : expectedOverCapacityIds)
			{
				lightCapacityOk = lightCapacityOk && !slotActive(projection, id, "PointLight")
					&& slotReason(projection, id, "PointLight") == "capacity-exceeded";
			}
			lightCapacityOk = lightCapacityOk && expectedOverCapacityIds.size() == 2u;
		}
		lightSlotsReportedOk = lightInputOk && projection.diagnostic.find("active=11") != std::string::npos
			&& projection.diagnostic.find("13:occupied-by-11") != std::string::npos
			&& projection.diagnostic.find("capacity=" + std::to_string(pointCapacity)
				+ "(forward=" + std::to_string(forwardCapacity) + ",deferred=" + std::to_string(deferredCapacity) + ")") != std::string::npos
			&& projection.diagnostic.find("rows=" + std::to_string(totalPointRows)) != std::string::npos;
		for (const int id : expectedOverCapacityIds)
		{
			if (lightSlotsReportedOk)
			{
				lightSlotsReportedOk = projection.diagnostic.find(std::to_string(id) + ":capacity-exceeded") != std::string::npos;
			}
		}

		// One World field edit through the existing light command: the render
		// input is the very same World light object, so the new value is live
		// immediately; undo/redo restore and reapply it.
		GLengine::LightComponent* pointTen = lightComponentAt(lightWorld, 10);
		GL_EDITOR::LightFieldSnapshot beforeLight{};
		GL_EDITOR::LightFieldSnapshot afterLight{};
		bool lightEditOk = false;
		if (pointTen != nullptr && pointTen->getLight() != nullptr && pointCapacity > 0)
		{
			GL_EDITOR::EditCommandStack lightStack{};
			beforeLight = GL_EDITOR::readLightFieldSnapshot(*pointTen);
			afterLight = beforeLight;
			afterLight.intensity = beforeLight.intensity + 3.25f;
			const GL_EDITOR::CommandApplyResult pushed = lightStack.push(
				GL_EDITOR::makeSetLightFieldCommand(*pointTen, GL_EDITOR::sharedDocumentGeneration(), beforeLight, afterLight));
			const std::shared_ptr<GLframework::PointLight> input = context.cameraLights.pointLights.empty()
				? nullptr : context.cameraLights.pointLights[0];
			const bool edited = pushed.ok && lightStack.getDepth() == 1u && input != nullptr
				&& input == pointTen->getLight() && near(input->getIntensity(), afterLight.intensity)
				&& near(pointTen->getLight()->getIntensity(), afterLight.intensity);
			const bool undone = lightStack.undo() && lightStack.getDepth() == 0u && input != nullptr
				&& near(input->getIntensity(), beforeLight.intensity)
				&& GL_EDITOR::lightFieldSnapshotsEqual(GL_EDITOR::readLightFieldSnapshot(*pointTen), beforeLight);
			const bool redone = lightStack.redo() && lightStack.getDepth() == 1u && input != nullptr
				&& near(input->getIntensity(), afterLight.intensity)
				&& GL_EDITOR::lightFieldSnapshotsEqual(GL_EDITOR::readLightFieldSnapshot(*pointTen), afterLight);
			lightEditOk = edited && undone && redone;
		}
		lightEditUndoOk = lightEditOk;

		// Write-back/save/reopen: the edited World value is captured into the
		// candidate document, over-capacity rows stay in the document, and a
		// rebuilt World feeds the render inputs from the reopened rows.
		GLengine::Serialization::SceneAsset candidate = lightAsset;
		GL_EDITOR::WorldPropertyWriteBackStats lightWriteBack{};
		GLengine::Serialization::SceneAsset expectedDoc = lightAsset;
		if (lightEditOk)
		{
			lightWriteBack = GL_EDITOR::captureLightAndCameraFieldsIntoDocument(lightWorld, candidate);
			for (GLengine::Serialization::SceneAssetLight& row : expectedDoc.lights)
			{
				if (row.id == 10)
				{
					row.intensity = afterLight.intensity;
				}
			}
		}
		const bool lightWriteBackOk = lightEditOk
			&& lightWriteBack.lightsSynced == static_cast<int>(lightAsset.lights.size()) && lightWriteBack.lightsMissing == 0
			&& candidate == expectedDoc && candidate.lights.size() == lightAsset.lights.size();

		// toText canonicalizes row order (ascending light id) and turns an empty id
		// into "0"; compare the re-read document against that canonical expectation.
		GLengine::Serialization::SceneAsset expectedReopened = expectedDoc;
		expectedReopened.id = "0";
		std::stable_sort(expectedReopened.lights.begin(), expectedReopened.lights.end(),
			[](const GLengine::Serialization::SceneAssetLight& left, const GLengine::Serialization::SceneAssetLight& right)
			{
				return left.id < right.id;
			});
		GLengine::Serialization::SceneAsset reopened{};
		std::string reopenTextError{};
		const std::string candidateText = candidate.toText();
		const bool reopenedOk = lightWriteBackOk
			&& GLengine::Serialization::SceneAsset::fromText(candidateText, reopened, &reopenTextError)
			&& reopened.toText() == candidateText
			&& reopened == expectedReopened && reopened.lights.size() == lightAsset.lights.size()
			&& !reopened.lights.empty() && reopened.lights.front().id == 10
			&& near(reopened.lights.front().intensity, afterLight.intensity);
		GLengine::World reopenWorld("WA W4 Reopen Probe World");
		GLengine::Serialization::SceneAssetBuildStats reopenBuildStats{};
		std::string reopenBuildError{};
		const bool reopenBuilt = reopenedOk
			&& GLengine::Serialization::SceneAssetWorldBuilder::build(reopened, reopenWorld, &reopenBuildStats, &reopenBuildError);
		GL_RUNTIME::DocumentLightProjectionStats reopenProjection{};
		const bool reopenProjected = reopenBuilt && GL_RUNTIME::projectCommittedRenderState(context, reopened, &reopenWorld, &reopenProjection);
		bool reopenInputsOk = reopenProjected && reopenProjection.activeDirectionalId == 11
			&& reopenProjection.activePointIds == expectedActivePointIds
			&& reopenProjection.pointRowCount == totalPointRows
			&& context.cameraLights.pointLights.size() == expectedActivePointIds.size();
		if (reopenInputsOk)
		{
			GLengine::LightComponent* dirComponent = lightComponentAt(reopenWorld, 11);
			reopenInputsOk = dirComponent != nullptr && context.cameraLights.dirLight == dirComponent->getLight()
				&& near(context.cameraLights.dirLight->getIntensity(), 1.25f);
			for (std::size_t i = 0; i < expectedActivePointIds.size() && reopenInputsOk; ++i)
			{
				GLengine::LightComponent* component = lightComponentAt(reopenWorld, expectedActivePointIds[i]);
				const float expectedIntensity = expectedActivePointIds[i] == 10 ? afterLight.intensity : rowIntensity(reopened, expectedActivePointIds[i]);
				reopenInputsOk = component != nullptr && component->getLight() != nullptr
					&& context.cameraLights.pointLights[i] == component->getLight()
					&& near(context.cameraLights.pointLights[i]->getIntensity(), expectedIntensity);
			}
		}
		lightSaveReopenOk = lightWriteBackOk && reopenedOk && reopenBuilt && reopenInputsOk;

		// Deleting the active point row hands its slot to the next smallest
		// row; the deleted row's World component still exists but is no longer
		// an input.
		bool lightHandoverOk = false;
		if (reopenProjected)
		{
			GLengine::Serialization::SceneAsset afterDelete = reopened;
			afterDelete.lights.erase(std::remove_if(afterDelete.lights.begin(), afterDelete.lights.end(),
				[](const GLengine::Serialization::SceneAssetLight& row) { return row.id == 10; }), afterDelete.lights.end());
			std::vector<int> remainingIds{};
			for (const int id : allPointIds)
			{
				if (id != 10)
				{
					remainingIds.push_back(id);
				}
			}
			const std::vector<int> expectedAfterDelete(remainingIds.begin(),
				remainingIds.begin() + std::min<std::size_t>(static_cast<std::size_t>(pointCapacity), remainingIds.size()));
			GL_RUNTIME::DocumentLightProjectionStats deleteProjection{};
			const bool deleteProjected = GL_RUNTIME::projectCommittedRenderState(context, afterDelete, &reopenWorld, &deleteProjection);
			lightHandoverOk = deleteProjected && deleteProjection.activePointIds == expectedAfterDelete
				&& deleteProjection.pointCapacity == pointCapacity
				&& deleteProjection.pointRowCount == static_cast<int>(remainingIds.size())
				&& context.cameraLights.pointLights.size() == expectedAfterDelete.size();
			GLengine::LightComponent* removed = lightComponentAt(reopenWorld, 10);
			const bool removedStillInWorld = removed != nullptr && removed->getLight() != nullptr;
			bool removedIsInput = false;
			for (const std::shared_ptr<GLframework::PointLight>& light : context.cameraLights.pointLights)
			{
				if (removed != nullptr && light == removed->getLight())
				{
					removedIsInput = true;
				}
			}
			lightHandoverOk = lightHandoverOk && removedStillInWorld && !removedIsInput
				&& slotReason(deleteProjection, 10, "PointLight") == "<missing>";
			for (std::size_t i = 0; i < expectedAfterDelete.size() && lightHandoverOk; ++i)
			{
				GLengine::LightComponent* component = lightComponentAt(reopenWorld, expectedAfterDelete[i]);
				lightHandoverOk = component != nullptr && context.cameraLights.pointLights[i] == component->getLight();
			}
			for (const int id : remainingIds)
			{
				const bool isActive = std::find(expectedAfterDelete.begin(), expectedAfterDelete.end(), id) != expectedAfterDelete.end();
				if (lightHandoverOk)
				{
					lightHandoverOk = slotActive(deleteProjection, id, "PointLight") == isActive;
				}
			}
		}
		lightSlotHandoverOk = lightHandoverOk;

		// Deleting every document light restores the original rig (captured
		// once before the first document light replaced it).
		{
			GLengine::Serialization::SceneAsset noLightsAsset = reopened;
			noLightsAsset.lights.clear();
			GL_RUNTIME::DocumentLightProjectionStats noneProjection{};
			const bool noneProjected = reopenProjected && GL_RUNTIME::projectCommittedRenderState(context, noLightsAsset, &reopenWorld, &noneProjection);
			lightDefaultRestoreOk = noneProjected && !noneProjection.directionalFromDocument && noneProjection.activeDirectionalId == 0
				&& !noneProjection.pointLightsFromDocument && noneProjection.activePointIds.empty()
				&& noneProjection.directionalRowCount == 0 && noneProjection.pointRowCount == 0
				&& context.cameraLights.dirLight == sentinelDir && context.cameraLights.pointLights == sentinelPoints
				&& context.cameraLights.ambientLight == sentinelAmbient && context.cameraLights.spotLight == sentinelSpot;
		}

		// ---------------- camera: bound row drives the viewport ----------------
		PerspectiveCamera probeCamera(60.0f, 1.5f, 0.1f, 1000.0f);
		context.cameraLights.camera = &probeCamera;
		context.cameraLights.boundCameraId = 0;
		context.cameraLights.boundCameraRootPersistentId.clear();

		GLengine::Serialization::SceneAsset camAsset{};
		{
			GLengine::Serialization::SceneAssetObject parent{};
			parent.id = 1;
			parent.className = "Actor";
			parent.name = "Camera Parent";
			parent.position = GLengine::Vector3{ 2.0f, 0.0f, 0.0f };
			camAsset.objects.push_back(parent);
		}
		GLengine::Serialization::SceneAssetCamera boundRow{};
		boundRow.id = 2;
		boundRow.className = "PerspectiveCamera";
		boundRow.name = "Viewport Camera";
		boundRow.position = GLengine::Vector3{ 4.0f, 2.0f, 8.0f };
		boundRow.up = GLengine::Vector3{ 0.0f, 1.0f, 0.0f };
		boundRow.right = GLengine::Vector3{ 1.0f, 0.0f, 0.0f };
		boundRow.fov = 50.0f;
		boundRow.aspect = 1.5f;
		boundRow.nearClip = 0.2f;
		boundRow.farClip = 500.0f;
		GLengine::Serialization::SceneAssetCamera inactiveRow = boundRow;
		inactiveRow.id = 5;
		inactiveRow.name = "Second Camera";
		inactiveRow.position = GLengine::Vector3{ -1.0f, 2.0f, 3.0f };
		inactiveRow.fov = 66.0f;
		inactiveRow.aspect = 1.25f;
		GLengine::Serialization::SceneAssetCamera parentedRow = boundRow;
		parentedRow.id = 7;
		parentedRow.name = "Child Camera";
		parentedRow.parent = 1;
		parentedRow.position = GLengine::Vector3{ 1.0f, 1.5f, 2.5f };
		parentedRow.fov = 58.0f;
		camAsset.cameras.push_back(boundRow);
		camAsset.cameras.push_back(inactiveRow);
		camAsset.cameras.push_back(parentedRow);

		GLengine::World camWorld("WA W4 Camera World");
		GLengine::Serialization::SceneAssetBuildStats camBuildStats{};
		std::string camBuildError{};
		const bool camBuilt = GLengine::Serialization::SceneAssetWorldBuilder::build(camAsset, camWorld, &camBuildStats, &camBuildError);
		const bool camApplied = GL_RUNTIME::applyDocumentCamera(camAsset, context);
		const GLengine::Serialization::SceneAssetCamera* bound = GL_RUNTIME::findBoundCameraRow(camAsset, context);
		const bool boundInputOk = camBuilt && camBuildStats.camerasCreated == 3 && camApplied && bound != nullptr
			&& bound == &camAsset.cameras[0] && GL_RUNTIME::cameraRowDrivesViewportPose(*bound)
			&& context.cameraLights.boundCameraId == 2
			&& context.cameraLights.boundCameraRootPersistentId == GLengine::Serialization::defaultSceneAssetRootPersistentId("camera", 2)
			&& nearGlm(probeCamera.mPosition, glm::vec3(4.0f, 2.0f, 8.0f))
			&& nearGlm(probeCamera.mUp, glm::vec3(0.0f, 1.0f, 0.0f))
			&& nearGlm(probeCamera.mRight, glm::vec3(1.0f, 0.0f, 0.0f))
			&& near(probeCamera.getFovy(), 50.0f) && near(probeCamera.mAspect, 1.5f)
			&& near(probeCamera.mNear, 0.2f) && near(probeCamera.mFar, 500.0f);

		// Window resize overwrites the runtime display aspect; browse changes
		// the runtime pose. Saving writes the bound row's live pose fields only.
		probeCamera.mPosition = glm::vec3(6.0f, 3.0f, 9.0f);
		probeCamera.setFovy(58.0f);
		probeCamera.mAspect = 2.5f;
		GLengine::Serialization::SceneAssetCamera expectedFiveRow = inactiveRow;
		expectedFiveRow.position = GLengine::Vector3{ 9.0f, 9.0f, 9.0f };
		expectedFiveRow.fov = 72.0f;
		const GLengine::Serialization::SceneAssetCamera inactiveRowBefore = camAsset.cameras[1];
		const GLengine::Serialization::SceneAssetCamera parentedRowBefore = camAsset.cameras[2];
		const std::string boundIdentityBefore = camAsset.cameras[0].name + "|" + camAsset.cameras[0].className + "|"
			+ std::to_string(camAsset.cameras[0].id) + "|" + std::to_string(camAsset.cameras[0].parent) + "|"
			+ camAsset.cameras[0].actorPersistentId + "|" + camAsset.cameras[0].rootPersistentId;
		const bool browseCaptured = GL_RUNTIME::captureCameraIntoDocument(context, camAsset);
		const std::string boundIdentityAfter = camAsset.cameras[0].name + "|" + camAsset.cameras[0].className + "|"
			+ std::to_string(camAsset.cameras[0].id) + "|" + std::to_string(camAsset.cameras[0].parent) + "|"
			+ camAsset.cameras[0].actorPersistentId + "|" + camAsset.cameras[0].rootPersistentId;
		cameraBoundCaptureOk = boundInputOk && browseCaptured
			&& nearV3(camAsset.cameras[0].position, GLengine::Vector3{ 6.0f, 3.0f, 9.0f })
			&& near(camAsset.cameras[0].fov, 58.0f)
			&& nearV3(camAsset.cameras[0].up, boundRow.up) && nearV3(camAsset.cameras[0].right, boundRow.right)
			&& near(camAsset.cameras[0].nearClip, boundRow.nearClip) && near(camAsset.cameras[0].farClip, boundRow.farClip)
			&& boundIdentityBefore == boundIdentityAfter
			&& camAsset.cameras[1] == inactiveRowBefore && camAsset.cameras[2] == parentedRowBefore;
		cameraAspectDisplayOnlyOk = boundInputOk && near(probeCamera.mAspect, 2.5f) && near(camAsset.cameras[0].aspect, 1.5f);

		// Applying the same document twice is idempotent and keeps the binding.
		{
			const bool firstApply = GL_RUNTIME::applyDocumentCamera(camAsset, context);
			const glm::vec3 appliedPosition = probeCamera.mPosition;
			const float appliedFov = probeCamera.getFovy();
			const float appliedAspect = probeCamera.mAspect;
			const bool secondApply = GL_RUNTIME::applyDocumentCamera(camAsset, context);
			cameraRepeatedReloadOk = firstApply && secondApply && context.cameraLights.boundCameraId == 2
				&& GL_RUNTIME::findBoundCameraRow(camAsset, context) == &camAsset.cameras[0]
				&& nearGlm(appliedPosition, glm::vec3(6.0f, 3.0f, 9.0f)) && near(appliedFov, 58.0f) && near(appliedAspect, 1.5f)
				&& nearGlm(probeCamera.mPosition, glm::vec3(6.0f, 3.0f, 9.0f))
				&& near(probeCamera.getFovy(), 58.0f) && near(probeCamera.mAspect, 1.5f);
		}

		// Editing a World camera that is NOT the bound row: the command changes
		// the World field, the write-back stores it in the document row, and
		// the viewport keeps the bound row's World fields.
		{
			bool inactiveEditOk = false;
			GLengine::CameraComponent* cameraFive = cameraComponentAt(camWorld, 5);
			if (cameraFive != nullptr && cameraFive->getCamera() != nullptr)
			{
				GL_EDITOR::EditCommandStack camStack{};
				const GL_EDITOR::CameraFieldSnapshot beforeFive = GL_EDITOR::readCameraFieldSnapshot(*cameraFive);
				GL_EDITOR::CameraFieldSnapshot afterFive = beforeFive;
				afterFive.position = glm::vec3(9.0f, 9.0f, 9.0f);
				afterFive.fov = 72.0f;
				const GL_EDITOR::CommandApplyResult pushed = camStack.push(
					GL_EDITOR::makeSetCameraFieldCommand(*cameraFive, GL_EDITOR::sharedDocumentGeneration(), beforeFive, afterFive));
				const bool edited = pushed.ok && camStack.getDepth() == 1u
					&& GL_EDITOR::cameraFieldSnapshotsEqual(GL_EDITOR::readCameraFieldSnapshot(*cameraFive), afterFive);
				const bool undoneChecked = camStack.undo() && camStack.getDepth() == 0u
					&& GL_EDITOR::cameraFieldSnapshotsEqual(GL_EDITOR::readCameraFieldSnapshot(*cameraFive), beforeFive);
				const bool redoneChecked = camStack.redo() && camStack.getDepth() == 1u
					&& GL_EDITOR::cameraFieldSnapshotsEqual(GL_EDITOR::readCameraFieldSnapshot(*cameraFive), afterFive);
				const GL_EDITOR::WorldPropertyWriteBackStats writeBack = GL_EDITOR::captureLightAndCameraFieldsIntoDocument(camWorld, camAsset);
				// The bound row 2 is rewritten from its World component (the
				// original fields the builder created), row 5 from the edited
				// component, row 7 from its World component.
				inactiveEditOk = edited && undoneChecked && redoneChecked
					&& writeBack.camerasSynced == 3 && writeBack.camerasMissing == 0
					&& camAsset.cameras[0] == boundRow
					&& camAsset.cameras[1] == expectedFiveRow
					&& camAsset.cameras[2] == parentedRowBefore;
				const bool appliedAfterEdit = GL_RUNTIME::applyDocumentCamera(camAsset, context);
				inactiveEditOk = inactiveEditOk && appliedAfterEdit && context.cameraLights.boundCameraId == 2
					&& nearGlm(probeCamera.mPosition, glm::vec3(4.0f, 2.0f, 8.0f)) && near(probeCamera.getFovy(), 50.0f);
			}
			cameraInactiveEditOk = inactiveEditOk;
		}

		// A parented row stores a local pose: the viewport mounts its fields as
		// before, browse/capture never writes it, and World edits of its camera
		// still write back into the row.
		{
			GLengine::Serialization::SceneAsset parentAsset = camAsset;
			parentAsset.cameras.clear();
			parentAsset.cameras.push_back(parentedRowBefore);
			GLengine::World parentWorld("WA W4 Parented Camera World");
			GLengine::Serialization::SceneAssetBuildStats parentBuildStats{};
			std::string parentBuildError{};
			const bool parentBuilt = GLengine::Serialization::SceneAssetWorldBuilder::build(parentAsset, parentWorld, &parentBuildStats, &parentBuildError);
			const bool parentApplied = parentBuilt && GL_RUNTIME::applyDocumentCamera(parentAsset, context);
			const GLengine::Serialization::SceneAssetCamera* parentBound = GL_RUNTIME::findBoundCameraRow(parentAsset, context);
			bool parentedOk = parentApplied && parentBound == &parentAsset.cameras[0]
				&& context.cameraLights.boundCameraId == 7 && !GL_RUNTIME::cameraRowDrivesViewportPose(*parentBound)
				&& nearGlm(probeCamera.mPosition, glm::vec3(1.0f, 1.5f, 2.5f)) && near(probeCamera.getFovy(), 58.0f);
			probeCamera.mPosition = glm::vec3(7.0f, 7.0f, 7.0f);
			probeCamera.setFovy(71.0f);
			const GLengine::Serialization::SceneAssetCamera parentRowBeforeCapture = parentAsset.cameras[0];
			const bool parentCaptured = GL_RUNTIME::captureCameraIntoDocument(context, parentAsset);
			parentedOk = parentedOk && !parentCaptured && parentAsset.cameras[0] == parentRowBeforeCapture;
			GLengine::CameraComponent* cameraSeven = cameraComponentAt(parentWorld, 7);
			if (cameraSeven != nullptr && cameraSeven->getCamera() != nullptr)
			{
				GL_EDITOR::EditCommandStack sevenStack{};
				const GL_EDITOR::CameraFieldSnapshot beforeSeven = GL_EDITOR::readCameraFieldSnapshot(*cameraSeven);
				GL_EDITOR::CameraFieldSnapshot afterSeven = beforeSeven;
				afterSeven.position = glm::vec3(2.5f, 3.0f, 4.5f);
				afterSeven.fov = 64.0f;
				const GL_EDITOR::CommandApplyResult pushed = sevenStack.push(
					GL_EDITOR::makeSetCameraFieldCommand(*cameraSeven, GL_EDITOR::sharedDocumentGeneration(), beforeSeven, afterSeven));
				const bool sevenEdited = pushed.ok
					&& GL_EDITOR::cameraFieldSnapshotsEqual(GL_EDITOR::readCameraFieldSnapshot(*cameraSeven), afterSeven);
				const GL_EDITOR::WorldPropertyWriteBackStats sevenWriteBack = GL_EDITOR::captureLightAndCameraFieldsIntoDocument(parentWorld, parentAsset);
				const bool sevenCaptured = sevenEdited && sevenWriteBack.camerasSynced == 1 && sevenWriteBack.camerasMissing == 0
					&& nearV3(parentAsset.cameras[0].position, GLengine::Vector3{ 2.5f, 3.0f, 4.5f })
					&& near(parentAsset.cameras[0].fov, 64.0f) && parentAsset.cameras[0].parent == 1
					&& parentAsset.cameras[0].name == "Child Camera"
					&& near(parentAsset.cameras[0].nearClip, parentRowBeforeCapture.nearClip);
				const bool sevenApplied = GL_RUNTIME::applyDocumentCamera(parentAsset, context)
					&& context.cameraLights.boundCameraId == 7
					&& nearGlm(probeCamera.mPosition, glm::vec3(2.5f, 3.0f, 4.5f)) && near(probeCamera.getFovy(), 64.0f);
				parentedOk = parentedOk && sevenCaptured && sevenApplied;
			}
			cameraParentedRowOk = parentedOk;
		}

		// Invalid camera fields are rejected by the command without touching the
		// World or the document.
		{
			bool invalidOk = false;
			GLengine::CameraComponent* cameraTwo = cameraComponentAt(camWorld, 2);
			if (cameraTwo != nullptr && cameraTwo->getCamera() != nullptr)
			{
				GL_EDITOR::EditCommandStack invalidStack{};
				const GL_EDITOR::CameraFieldSnapshot base = GL_EDITOR::readCameraFieldSnapshot(*cameraTwo);
				GL_EDITOR::CameraFieldSnapshot negativeNear = base;
				negativeNear.nearClip = -1.0f;
				GL_EDITOR::CameraFieldSnapshot invertedFar = base;
				invertedFar.farClip = base.nearClip - 1.0f;
				const GLengine::Serialization::SceneAsset documentBefore = camAsset;
				const GL_EDITOR::CommandApplyResult pushedNear = invalidStack.push(
					GL_EDITOR::makeSetCameraFieldCommand(*cameraTwo, GL_EDITOR::sharedDocumentGeneration(), base, negativeNear));
				const GL_EDITOR::CommandApplyResult pushedFar = invalidStack.push(
					GL_EDITOR::makeSetCameraFieldCommand(*cameraTwo, GL_EDITOR::sharedDocumentGeneration(), base, invertedFar));
				invalidOk = GL_EDITOR::cameraFieldSnapshotIsValid(base, true)
					&& !GL_EDITOR::cameraFieldSnapshotIsValid(negativeNear, true)
					&& !GL_EDITOR::cameraFieldSnapshotIsValid(invertedFar, true)
					&& !pushedNear.ok && !pushedFar.ok && invalidStack.getDepth() == 0u
					&& GL_EDITOR::cameraFieldSnapshotsEqual(GL_EDITOR::readCameraFieldSnapshot(*cameraTwo), base)
					&& !GL_EDITOR::writeCameraFieldSnapshot(*cameraTwo, negativeNear)
					&& GL_EDITOR::cameraFieldSnapshotsEqual(GL_EDITOR::readCameraFieldSnapshot(*cameraTwo), base)
					&& camAsset == documentBefore;
			}
			cameraInvalidRejectedOk = invalidOk;
		}

		// A document without cameras resets to the default overview pose; an
		// unbound viewport browse never creates a camera row.
		{
			GLengine::Serialization::SceneAsset noCameraAsset = camAsset;
			noCameraAsset.cameras.clear();
			const bool unapplied = GL_RUNTIME::applyDocumentCamera(noCameraAsset, context);
			bool unboundOk = !unapplied && context.cameraLights.boundCameraId == 0
				&& context.cameraLights.boundCameraRootPersistentId.empty()
				&& GL_RUNTIME::findBoundCameraRow(noCameraAsset, context) == nullptr
				&& nearGlm(probeCamera.mPosition, glm::vec3(0.0f, 0.0f, 5.0f))
				&& nearGlm(probeCamera.mUp, glm::vec3(0.0f, 1.0f, 0.0f))
				&& nearGlm(probeCamera.mRight, glm::vec3(1.0f, 0.0f, 0.0f))
				&& near(probeCamera.getFovy(), 60.0f) && near(probeCamera.mNear, 0.1f) && near(probeCamera.mFar, 1000.0f);
			probeCamera.mPosition = glm::vec3(3.0f, 4.0f, 5.0f);
			probeCamera.setFovy(66.0f);
			const bool noRowCreated = !GL_RUNTIME::captureCameraIntoDocument(context, noCameraAsset) && noCameraAsset.cameras.empty();
			const GLengine::Serialization::SceneAssetCamera boundRowBeforeUnbound = camAsset.cameras[0];
			const bool rowsUntouched = !GL_RUNTIME::captureCameraIntoDocument(context, camAsset)
				&& camAsset.cameras[0] == boundRowBeforeUnbound;
			cameraUnboundBrowseOk = unboundOk && noRowCreated && rowsUntouched;
		}

		// ---------------- A07: render inputs follow the committed World ----------------
		// A real EditorDocument session: deleting the light that occupies the
		// directional slot with a real delete command switches the render slot on
		// the next projection (before any save); undo restores it; deleting the
		// remaining lights restores the captured default rig. The saved document
		// and a fresh rebuild of its text agree with the projection.
		{
			GLengine::Serialization::SceneAsset a07Asset{};
			a07Asset.schema = "engine.scene";
			a07Asset.version = GLengine::Serialization::SceneAsset::kVersion;
			a07Asset.lights.push_back(makeLightRow(1, "DirectionalLight", "A07 Sun One", GLengine::Vector3{ 0.0f, 5.0f, 0.0f }, 5.0f));
			a07Asset.lights.push_back(makeLightRow(2, "DirectionalLight", "A07 Sun Two", GLengine::Vector3{ 1.0f, 5.0f, 0.0f }, 2.5f));
			a07Asset.lights.push_back(makeLightRow(3, "PointLight", "A07 Point", GLengine::Vector3{ 0.0f, 1.0f, 1.0f }, 1.5f));

			std::error_code a07Code{};
			const std::string a07Path = "out/wa_render_a07.scene";
			const std::string a07SavedPath = "out/wa_render_a07_saved.scene";
			std::filesystem::remove(a07Path, a07Code);
			std::filesystem::remove(a07SavedPath, a07Code);
			a07Code.clear();
			std::string a07WriteError{};
			const bool a07Written = a07Asset.write(a07Path, &a07WriteError);

			GLengine::World a07World("WA A07 Projection World");
			GLengine::Serialization::SceneAssetBuildStats a07BuildStats{};
			std::string a07BuildError{};
			const bool a07Built = GLengine::Serialization::SceneAssetWorldBuilder::build(a07Asset, a07World, &a07BuildStats, &a07BuildError);

			GL_EDITOR::EditTransactionLog a07Log{};
			GL_EDITOR::EditCommandStack a07Stack{};
			GL_EDITOR::EditorDocument a07Doc(&a07Log, &a07Stack);
			a07Doc.setRuntimeHooks(
				[&a07World](GLengine::Serialization::SceneAsset& candidate)
				{
					GL_EDITOR::captureWorldTransformsIntoDocument(a07World, candidate);
					(void)GL_EDITOR::captureLightAndCameraFieldsIntoDocument(a07World, candidate);
				},
				[](GLengine::Serialization::SceneAsset&, std::string*) { return true; },
				[]() { return false; },
				[](const GLengine::Serialization::SceneAsset&) {});
			auto a07Committed = [&a07World](GLengine::Serialization::SceneAsset& candidate, std::string*) -> bool
			{
				GL_EDITOR::captureWorldTransformsIntoDocument(a07World, candidate);
				(void)GL_EDITOR::captureLightAndCameraFieldsIntoDocument(a07World, candidate);
				return true;
			};
			a07Doc.setCommittedStateProvider(a07Committed);
			const bool a07DocOpened = a07Written && a07Built && a07WriteError.empty() && a07BuildError.empty()
				&& a07Doc.open(a07Path);

			// Captured defaults of this isolated frame: one default directional
			// light and no default point lights.
			const auto a07DefaultDir = std::make_shared<GLframework::DirectionalLight>();
			a07DefaultDir->setIntensity(0.125f);
			context.cameraLights.dirLight = a07DefaultDir;
			context.cameraLights.defaultDirLight = a07DefaultDir;
			context.cameraLights.pointLights.clear();
			context.cameraLights.defaultPointLights.clear();
			context.cameraLights.lightDefaultsCaptured = true;

			const auto a07ActorFor = [&a07World](int id) -> GLengine::Actor*
			{
				GLengine::Level* level = a07World.getPersistentLevel();
				if (level == nullptr)
				{
					return nullptr;
				}
				const std::string persistentId = GLengine::Serialization::defaultSceneAssetRootPersistentId("light", id);
				for (const std::unique_ptr<GLengine::Actor>& actor : level->getActors())
				{
					if (actor && actor->getRootComponent() != nullptr && actor->getRootComponent()->getPersistentId() == persistentId)
					{
						return actor.get();
					}
				}
				return nullptr;
			};
			const auto a07Delete = [&a07World, &a07Stack, &a07ActorFor](int rowId) -> bool
			{
				GLengine::Actor* actor = a07ActorFor(rowId);
				if (actor == nullptr)
				{
					return false;
				}
				std::string commandError{};
				std::unique_ptr<GL_EDITOR::EditCommand> command = GL_EDITOR::makeDeleteEditorActorCommand(
					a07World, GL_EDITOR::sharedDocumentGeneration(), *actor, nullptr, &commandError);
				if (!command)
				{
					return false;
				}
				const GL_EDITOR::CommandApplyResult result = a07Stack.push(std::move(command));
				return result.ok;
			};
			const auto a07Project = [&context, &a07Doc, &a07World](GL_RUNTIME::DocumentLightProjectionStats& stats) -> bool
			{
				stats = GL_RUNTIME::DocumentLightProjectionStats{};
				return GL_RUNTIME::applyEditorCommittedRenderState(context, a07Doc.sceneAsset(), &a07World, &stats);
			};
			const auto a07SlotReason = [](const GL_RUNTIME::DocumentLightProjectionStats& stats, int id) -> std::string
			{
				for (const GL_RUNTIME::DocumentLightSlot& slot : stats.slots)
				{
					if (slot.id == id)
					{
						return slot.reason;
					}
				}
				return std::string{};
			};

			// Frame before any edit: both directional rows exist, row 1 owns the
			// single directional slot, row 3 is the only point light; everything is
			// document-driven.
			GL_RUNTIME::DocumentLightProjectionStats a07Stats{};
			const bool a07Initial = a07DocOpened && a07Project(a07Stats)
				&& a07Stats.directionalRowCount == 2 && a07Stats.activeDirectionalId == 1 && a07Stats.directionalFromDocument
				&& a07Stats.pointRowCount == 1 && a07Stats.activePointIds.size() == 1 && a07Stats.activePointIds[0] == 3
				&& a07Stats.pointLightsFromDocument
				&& lightComponentAt(a07World, 1) != nullptr && context.cameraLights.dirLight == lightComponentAt(a07World, 1)->getLight()
				&& lightComponentAt(a07World, 3) != nullptr && context.cameraLights.pointLights.size() == 1
				&& context.cameraLights.pointLights[0] == lightComponentAt(a07World, 3)->getLight();

			// Delete the active directional light with a real command: the next
			// render projection switches to the second directional light without
			// any save/apply step. The deleted row is kept but inactive ("missing").
			const bool a07DeletedOne = a07Delete(1) && a07Stack.getDepth() == 1 && a07Doc.isDirty();
			GL_RUNTIME::DocumentLightProjectionStats a07AfterDelete{};
			const bool a07Switched = a07DeletedOne && a07Project(a07AfterDelete)
				&& a07AfterDelete.directionalRowCount == 2 && a07AfterDelete.activeDirectionalId == 2
				&& a07AfterDelete.directionalFromDocument
				&& lightComponentAt(a07World, 1) == nullptr && lightComponentAt(a07World, 2) != nullptr
				&& context.cameraLights.dirLight == lightComponentAt(a07World, 2)->getLight()
				&& a07SlotReason(a07AfterDelete, 1) == "missing-light"
				&& a07SlotReason(a07AfterDelete, 2).empty() && a07SlotReason(a07AfterDelete, 3).empty()
				&& context.cameraLights.pointLights.size() == 1;

			// Undo restores the World actor and the slot; redo returns to the
			// committed World state.
			const bool a07Undone = a07Stack.undo() && a07Stack.getDepth() == 0 && a07Doc.isClean();
			GL_RUNTIME::DocumentLightProjectionStats a07AfterUndo{};
			const bool a07Restored = a07Undone && a07Project(a07AfterUndo)
				&& a07AfterUndo.activeDirectionalId == 1 && a07AfterUndo.directionalFromDocument
				&& lightComponentAt(a07World, 1) != nullptr && context.cameraLights.dirLight == lightComponentAt(a07World, 1)->getLight();
			const bool a07Redone = a07Delete(1) && a07Stack.getDepth() == 1 && a07Doc.isDirty();
			GL_RUNTIME::DocumentLightProjectionStats a07AfterRedo{};
			const bool a07RedoSwitched = a07Redone && a07Project(a07AfterRedo)
				&& a07AfterRedo.activeDirectionalId == 2 && a07AfterRedo.directionalFromDocument;

			// Delete the remaining directional light: no document directional left,
			// the captured default directional light is restored.
			const bool a07DeletedTwo = a07Delete(2) && a07Stack.getDepth() == 2;
			GL_RUNTIME::DocumentLightProjectionStats a07NoDir{};
			const bool a07NoDirectional = a07DeletedTwo && a07Project(a07NoDir)
				&& !a07NoDir.directionalFromDocument && a07NoDir.activeDirectionalId == 0
				&& context.cameraLights.dirLight == a07DefaultDir
				&& a07NoDir.activePointIds.size() == 1 && a07NoDir.activePointIds[0] == 3;

			// Delete the last light (point): the captured default point set (empty)
			// is restored; all three rows are inactive and diagnosed.
			const bool a07DeletedThree = a07Delete(3) && a07Stack.getDepth() == 3;
			GL_RUNTIME::DocumentLightProjectionStats a07NoLights{};
			const bool a07DefaultsRestored = a07DeletedThree && a07Project(a07NoLights)
				&& a07NoLights.directionalRowCount == 2 && a07NoLights.pointRowCount == 1
				&& a07NoLights.slots.size() == 3
				&& !a07NoLights.directionalFromDocument && a07NoLights.activeDirectionalId == 0
				&& !a07NoLights.pointLightsFromDocument && a07NoLights.activePointIds.empty()
				&& context.cameraLights.dirLight == a07DefaultDir && context.cameraLights.pointLights.empty()
				&& a07SlotReason(a07NoLights, 1) == "missing-light" && a07SlotReason(a07NoLights, 2) == "missing-light"
				&& a07SlotReason(a07NoLights, 3) == "missing-light"
				&& lightComponentAt(a07World, 1) == nullptr && lightComponentAt(a07World, 2) == nullptr
				&& lightComponentAt(a07World, 3) == nullptr;

			// Save the edited session: the committed-state projection drops the
			// deleted rows from the file, and a fresh World built from the saved
			// text projects the same render inputs (defaults restored).
			std::string a07SaveError{};
			const bool a07Saved = a07DefaultsRestored && a07Doc.save(a07SavedPath, &a07SaveError) && a07Doc.isClean();
			GLengine::Serialization::SceneDocument a07Reloaded{};
			std::string a07ReloadError{};
			const bool a07ReloadedOk = a07Saved && a07Reloaded.open(a07SavedPath, &a07ReloadError);
			const bool a07RowsDropped = a07ReloadedOk && a07Reloaded.asset().lights.empty()
				&& a07Reloaded.asset().objects.empty();
			GLengine::World a07RebuiltWorld("WA A07 Rebuilt World");
			GLengine::Serialization::SceneAssetBuildStats a07RebuildBuildStats{};
			std::string a07RebuildBuildError{};
			const bool a07Rebuilt = a07RowsDropped
				&& GLengine::Serialization::SceneAssetWorldBuilder::build(a07Reloaded.asset(), a07RebuiltWorld, &a07RebuildBuildStats, &a07RebuildBuildError);
			GL_RUNTIME::DocumentLightProjectionStats a07RebuiltStats{};
			const bool a07RebuildProjects = a07Rebuilt
				&& GL_RUNTIME::applyEditorCommittedRenderState(context, a07Reloaded.asset(), &a07RebuiltWorld, &a07RebuiltStats)
				&& a07RebuiltStats.directionalRowCount == 0 && a07RebuiltStats.pointRowCount == 0
				&& a07RebuiltStats.slots.empty()
				&& !a07RebuiltStats.directionalFromDocument && a07RebuiltStats.activeDirectionalId == 0
				&& !a07RebuiltStats.pointLightsFromDocument && a07RebuiltStats.activePointIds.empty()
				&& context.cameraLights.dirLight == a07DefaultDir && context.cameraLights.pointLights.empty();

			a07DeleteSwitchesSlotOk = a07Initial && a07Switched;
			a07UndoRestoresSlotOk = a07Restored && a07RedoSwitched;
			a07DeleteLastRestoresDefaultOk = a07NoDirectional && a07DefaultsRestored;
			a07SaveMatchesProjectionOk = a07Saved && a07ReloadedOk && a07RowsDropped && a07Reloaded.asset().lights.empty();
			a07RebuildMatchesSaveOk = a07RebuildProjects;

			std::cout << "[WA render A07] opened=" << yesNo(a07DocOpened) << " initial=" << yesNo(a07Initial)
				<< " deleted=" << yesNo(a07DeletedOne) << " switched=" << yesNo(a07Switched)
				<< " undone=" << yesNo(a07Undone) << " restored=" << yesNo(a07Restored) << " redone=" << yesNo(a07Redone)
				<< " noDirectional=" << yesNo(a07NoDirectional) << " defaultsRestored=" << yesNo(a07DefaultsRestored)
				<< " afterDelete=" << GL_RUNTIME::describeDocumentLightProjection(a07AfterDelete)
				<< " noDir=" << GL_RUNTIME::describeDocumentLightProjection(a07NoDir) << "\n";
			std::cout << "[WA render A07 save] saved=" << yesNo(a07Saved) << " saveError='" << a07SaveError
				<< "' reloaded=" << yesNo(a07ReloadedOk) << " rowsDropped=" << yesNo(a07RowsDropped)
				<< " rebuilt=" << yesNo(a07Rebuilt) << " rebuildProjects=" << yesNo(a07RebuildProjects)
				<< " rebuildError='" << a07ReloadError << "'\n";
		}

		// Restore the runtime camera/light state the other tracks came with.
		context.cameraLights = savedCameraLights;
	}

	const bool passed = matrixConventionOk && emptyParentTransformOk && nestedChainOk && nonUniformScaleOk
		&& singularPreservedOk && stageMatchesExpectedOk && publishMatchesStageOk && eachNodeOnceOk
		&& republishIdentityOk && subtreeMoveOk && reparentOk && independentUntouchedOk
		&& faultRejectedOk && faultKeepsTreeOk && faultKeepsOldVersionOk && faultReleasesCandidateOk
		&& foreignParentRejectedOk && displayRecordedOk && displayFrameAdvancesOk
		&& displayMatchesPublishedOk && displayDeterministicOk
		&& lightInputFromWorldOk && lightEditUndoOk && lightCapacityOk && lightSlotHandoverOk
		&& lightDefaultRestoreOk && lightSlotsReportedOk && lightSaveReopenOk
		&& cameraBoundCaptureOk && cameraAspectDisplayOnlyOk && cameraUnboundBrowseOk
		&& cameraInactiveEditOk && cameraParentedRowOk && cameraInvalidRejectedOk && cameraRepeatedReloadOk
		&& a07DeleteSwitchesSlotOk && a07UndoRestoresSlotOk && a07DeleteLastRestoresDefaultOk
		&& a07SaveMatchesProjectionOk && a07RebuildMatchesSaveOk;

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
		+ ", lightInputFromWorld=" + yesNo(lightInputFromWorldOk)
		+ ", lightEditUndo=" + yesNo(lightEditUndoOk)
		+ ", lightCapacity=" + yesNo(lightCapacityOk)
		+ ", lightSlotHandover=" + yesNo(lightSlotHandoverOk)
		+ ", lightDefaultRestore=" + yesNo(lightDefaultRestoreOk)
		+ ", lightSlotsReported=" + yesNo(lightSlotsReportedOk)
		+ ", lightSaveReopen=" + yesNo(lightSaveReopenOk)
		+ ", cameraBoundCapture=" + yesNo(cameraBoundCaptureOk)
		+ ", cameraAspectDisplayOnly=" + yesNo(cameraAspectDisplayOnlyOk)
		+ ", cameraUnboundBrowse=" + yesNo(cameraUnboundBrowseOk)
		+ ", cameraInactiveEdit=" + yesNo(cameraInactiveEditOk)
		+ ", cameraParentedRow=" + yesNo(cameraParentedRowOk)
		+ ", cameraInvalidRejected=" + yesNo(cameraInvalidRejectedOk)
		+ ", cameraRepeatedReload=" + yesNo(cameraRepeatedReloadOk)
		+ ", a07DeleteSwitchesSlot=" + yesNo(a07DeleteSwitchesSlotOk)
		+ ", a07UndoRestoresSlot=" + yesNo(a07UndoRestoresSlotOk)
		+ ", a07DeleteLastRestoresDefault=" + yesNo(a07DeleteLastRestoresDefaultOk)
		+ ", a07SaveMatchesProjection=" + yesNo(a07SaveMatchesProjectionOk)
		+ ", a07RebuildMatchesSave=" + yesNo(a07RebuildMatchesSaveOk)
		+ ", passed=" + yesNo(passed));
	if (!passed)
	{
		GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
	}
	return passed;
}
