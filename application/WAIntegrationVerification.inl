// World-authority plan, INTEGRATION track (W0, later W7).
// Requirements: world-authority/docs/06-verification.md V13-V15 integration
// parts; audit deliverable: world-authority/docs/09-write-path-audit.md.
// Runs inside reportWorldAuthority (anonymous namespace of
// RuntimeSceneGeometrySourceVerification.cpp): reportLine / yesNo / GL_EDITOR /
// GLengine are available. Owned by the integration track, not by the editor,
// render or document tracks.
//
// Contract: print exactly one "World authority integration stats: ..." line
// whose last field is ", passed=yes" or ", passed=no", return that boolean and
// call GL_RUNTIME::RuntimeVerificationOutcome::markFailed() when false.
//
// W0 scope (this file's first slice):
//   1. sample catalog (tools/wa/WaSamples.h): dual-ball A/B documents and the
//      P > A > A2 + B hierarchy, plus their structural contracts;
//   2. compatibility baseline: text and binary round trips of every sample;
//   3. world build through SceneAssetWorldBuilder: actors exist under their
//      derived persistent ids, transforms arrive in the World, document rows
//      bind through WorldIndex (rowBindingsResolved / rowBindingsTotal);
//   4. state collector (tools/wa/WaStateCollector.h): one record of the editor
//      state, checked across a routed World transform write, undo, redo, a
//      no-op write, partial selection, a stale display snapshot and a fault.
// W7 reuses the same sample catalog and collector for its state-sequence and
// static-frame statistics.

// Header note: ../tools/wa/WaSamples.h and ../tools/wa/WaStateCollector.h are
// included at global scope by RuntimeSceneGeometrySourceVerification.cpp (this
// file is included inside its anonymous namespace).

bool reportWAIntegration(GLframework::AppRuntimeContext& context)
{
	using namespace GLengine::Serialization;
	using GL_EDITOR::DocumentGeneration;
	using GL_EDITOR::EditCommandStack;
	using GL_EDITOR::EditTransactionLog;
	using GL_EDITOR::EditorDocument;
	using GL_EDITOR::SelectionKey;
	using GL_EDITOR::SelectionSnapshot;
	using GL_EDITOR::WorldCommitStamp;
	using GL_EDITOR::WorldIndex;
	using GL_EDITOR::WorldKey;
	using GL_EDITOR::WorldObjectField;
	using GL_EDITOR::WorldObjectTransformRoute;
	using GL_EDITOR::WorldResolveOutcome;
	using GL_EDITOR::WorldResolvedTarget;
	using GL_EDITOR::WorldSceneOrigin;
	using GL_EDITOR::WorldSessionAccess;
	using WAIntegration::WaSample;
	using WAIntegration::WaStateInputs;
	using WAIntegration::WaStateSnapshot;

	std::vector<std::string> failures;
	int checksPassed = 0;
	auto check = [&failures, &checksPassed](bool condition, const std::string& what) -> bool
	{
		if (condition)
		{
			checksPassed += 1;
		}
		else
		{
			failures.push_back(what);
		}
		return condition;
	};
	const auto near = [](float left, float right, float epsilon = 1.0e-4f) -> bool
	{
		const float delta = left > right ? left - right : right - left;
		return delta <= epsilon;
	};
	const auto vecNear = [&near](const glm::vec3& left, const glm::vec3& right) -> bool
	{
		return near(left.x, right.x) && near(left.y, right.y) && near(left.z, right.z);
	};

	// ------------------------------------------------------------------
	// 1. Sample catalog
	// ------------------------------------------------------------------
	const std::vector<WaSample> samples = WAIntegration::makeWaSampleCatalog();
	const WAIntegration::WaSampleExpectation catalog = WAIntegration::checkWaSampleCatalog(samples);
	check(catalog.passed, "sample catalog: " + catalog.detail);
	for (const WaSample& sample : samples)
	{
		reportLine("World authority integration sample: key=" + sample.key + " title=" + sample.title
			+ " objects=" + std::to_string(sample.asset.objects.size())
			+ " geometries=" + std::to_string(sample.asset.geometries.size())
			+ " materials=" + std::to_string(sample.asset.materials.size())
			+ " intent=" + sample.intent);
	}
	const WaSample* dual = nullptr;
	const WaSample* sameMaterial = nullptr;
	const WaSample* sameName = nullptr;
	const WaSample* hierarchy = nullptr;
	for (const WaSample& sample : samples)
	{
		if (sample.key == "dual-ball")
		{
			dual = &sample;
		}
		else if (sample.key == "dual-ball-same-material")
		{
			sameMaterial = &sample;
		}
		else if (sample.key == "dual-ball-same-name")
		{
			sameName = &sample;
		}
		else if (sample.key == "hierarchy")
		{
			hierarchy = &sample;
		}
	}
	if (dual == nullptr || hierarchy == nullptr)
	{
		reportLine("World authority integration stats: samples=" + std::to_string(samples.size())
			+ ", passed=no");
		GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
		return false;
	}

	// Diagnostic helper: names the top-level sections in which a parsed asset
	// differs from its in-memory source (used only by failure messages).
	auto describeAssetDiff = [](const SceneAsset& parsed, const SceneAsset& source) -> std::string
	{
		std::string d;
		if (parsed.schema != source.schema) d += "schema ";
		if (parsed.version != source.version) d += "version ";
		if (parsed.id != source.id) d += "id ";
		if (parsed.mode != source.mode) d += "mode ";
		if (parsed.name != source.name) d += "name ";
		if (parsed.generator != source.generator) d += "generator ";
		if (parsed.generatorVersion != source.generatorVersion) d += "generatorVersion ";
		if (parsed.hasSolarGenerator != source.hasSolarGenerator) d += "hasSolarGenerator ";
		if (parsed.hasCameraRig != source.hasCameraRig) d += "hasCameraRig ";
		if (parsed.hasIds != source.hasIds) d += "hasIds ";
		if (!(parsed.geometries == source.geometries)) d += "geometries ";
		if (!(parsed.materials == source.materials)) d += "materials ";
		if (!(parsed.lights == source.lights)) d += "lights ";
		if (!(parsed.cameras == source.cameras)) d += "cameras ";
		if (!(parsed.assets == source.assets)) d += "assets ";
		if (!(parsed.objects == source.objects)) d += "objects ";
		if (!(parsed.components == source.components)) d += "components ";
		if (!(parsed.unknownSections == source.unknownSections)) d += "unknownSections ";
		const auto& left = parsed.settings.entries();
		const auto& right = source.settings.entries();
		if (left.size() != right.size())
		{
			d += "settings.size(" + std::to_string(left.size()) + "/" + std::to_string(right.size()) + ") ";
		}
		else
		{
			for (std::size_t index = 0; index < left.size(); ++index)
			{
				const auto& l = left[index];
				const auto& r = right[index];
				if (l.first == r.first && l.second.kind == r.second.kind && l.second.b == r.second.b
					&& l.second.i == r.second.i && l.second.f == r.second.f && l.second.v.x == r.second.v.x
					&& l.second.v.y == r.second.v.y && l.second.v.z == r.second.v.z)
				{
					continue;
				}
				d += "settings[" + l.first + "/" + r.first + "]";
				if (l.second.kind != r.second.kind) d += "kind ";
				else if (l.second.kind == PropertyKind::Float)
					d += "float " + std::to_string(l.second.f) + "/" + std::to_string(r.second.f) + " ";
				else if (l.second.kind == PropertyKind::Vec3 || l.second.kind == PropertyKind::Color3)
					d += "vec " + std::to_string(l.second.v.x) + "," + std::to_string(l.second.v.y) + "," + std::to_string(l.second.v.z)
						+ "/" + std::to_string(r.second.v.x) + "," + std::to_string(r.second.v.y) + "," + std::to_string(r.second.v.z) + " ";
				else if (l.second.kind == PropertyKind::Bool) d += "bool ";
				else if (l.second.kind == PropertyKind::String || l.second.kind == PropertyKind::Enum || l.second.kind == PropertyKind::AssetRef)
					d += "str '" + l.second.s + "'/'" + r.second.s + "' ";
				else d += "other ";
			}
		}
		return d;
	};

	// ------------------------------------------------------------------
	// 2. Compatibility baseline: text + binary round trip of every sample
	// ------------------------------------------------------------------
	int textRoundTrips = 0;
	int binaryRoundTrips = 0;
	for (const WaSample& sample : samples)
	{
		std::string textError;
		const std::string text = sample.asset.toText();
		SceneAsset parsedTextAsset;
		const bool textParsed = SceneAsset::fromText(text, parsedTextAsset, &textError);
		const bool textEqual = textParsed && parsedTextAsset == sample.asset;
		if (textParsed && !textEqual)
		{
			const std::string again = parsedTextAsset.toText();
			std::size_t firstDiff = 0;
			const std::size_t shorter = text.size() < again.size() ? text.size() : again.size();
			while (firstDiff < shorter && text[firstDiff] == again[firstDiff])
			{
				++firstDiff;
			}
			textError += " (parsed != source; retextEqual=" + std::string(again == text ? "yes" : "no")
				+ " len " + std::to_string(text.size()) + "/" + std::to_string(again.size())
				+ " firstDiff@" + std::to_string(firstDiff)
				+ " src[" + text.substr(firstDiff < 30 ? 0 : firstDiff - 30, 90) + "]"
				+ " new[" + again.substr(firstDiff < 30 ? 0 : firstDiff - 30, 90) + "])"
				+ " DIFF[" + describeAssetDiff(parsedTextAsset, sample.asset) + "]";
		}
		const bool textOk = textEqual;
		if (check(textOk, "text round trip failed for " + sample.key + ": " + textError))
		{
			textRoundTrips += 1;
		}
		std::vector<uint8_t> bytes;
		SceneAsset fromBytesAsset;
		std::string binaryError;
		const bool binaryEncoded = SceneAssetBinaryArchive::toBytes(sample.asset, bytes, &binaryError);
		const bool binaryDecoded = binaryEncoded && SceneAssetBinaryArchive::fromBytes(bytes, fromBytesAsset, &binaryError);
		const bool binaryOk = binaryDecoded && fromBytesAsset == sample.asset;
		if (binaryDecoded && fromBytesAsset != sample.asset)
		{
			const std::string again = fromBytesAsset.toText();
			const std::string source = sample.asset.toText();
			std::size_t firstDiff = 0;
			const std::size_t shorter = source.size() < again.size() ? source.size() : again.size();
			while (firstDiff < shorter && source[firstDiff] == again[firstDiff])
			{
				++firstDiff;
			}
			binaryError += " (decoded != source; bytes=" + std::to_string(bytes.size())
				+ " firstDiff@" + std::to_string(firstDiff)
				+ " src[" + source.substr(firstDiff < 30 ? 0 : firstDiff - 30, 90) + "]"
				+ " new[" + again.substr(firstDiff < 30 ? 0 : firstDiff - 30, 90) + "])"
				+ " DIFF[" + describeAssetDiff(fromBytesAsset, sample.asset) + "]";
		}
		if (check(binaryOk, "binary round trip failed for " + sample.key + ": " + binaryError))
		{
			binaryRoundTrips += 1;
		}
	}
	(void)sameMaterial;
	(void)sameName;

	// ------------------------------------------------------------------
	// 3. World build: derived actor identities, transforms, row bindings
	// ------------------------------------------------------------------
	const DocumentGeneration generation = GL_EDITOR::sharedDocumentGeneration();
	SceneAssetBuildContext buildContext;
	buildContext.renderer = context.renderResources.renderer().get();
	buildContext.loadPolicy = LoadPolicy::VerificationCompat;
	SceneAssetBuildStats dualBuildStats{};
	std::string dualBuildError;
	GLengine::World world("WA Integration Dual Ball World");
	const bool dualBuilt = SceneAssetWorldBuilder::build(dual->asset, world, buildContext, &dualBuildStats, &dualBuildError);
	check(dualBuilt, "dual-ball world build failed: " + dualBuildError);
	check(dualBuildStats.actorsCreated == 2 && dualBuildStats.componentsCreated == 2,
		"dual-ball build creates 2 actors / 2 components, got "
		+ std::to_string(dualBuildStats.actorsCreated) + "/" + std::to_string(dualBuildStats.componentsCreated));
	check(dualBuildStats.roots == 2 && dualBuildStats.parentLinks == 0,
		"dual-ball build has 2 roots / 0 parent links");
	check(dualBuildStats.meshesCreated == 2 && dualBuildStats.materialsCreated == 2,
		"dual-ball build creates 2 meshes / 2 material bindings");

	auto findWorldActor = [](const GLengine::World& searchWorld, const std::string& persistentId) -> GLengine::Actor*
	{
		const GLengine::Level* level = searchWorld.getPersistentLevel();
		if (level == nullptr)
		{
			return nullptr;
		}
		for (const auto& actorPtr : level->getActors())
		{
			GLengine::Actor* actor = actorPtr.get();
			if (actor != nullptr && actor->getPersistentId() == persistentId)
			{
				return actor;
			}
		}
		return nullptr;
	};
	auto findMeshComponent = [](GLengine::Actor* actor) -> GLengine::MeshComponent*
	{
		if (actor == nullptr)
		{
			return nullptr;
		}
		for (const auto& componentPtr : actor->getComponents())
		{
			if (auto* mesh = dynamic_cast<GLengine::MeshComponent*>(componentPtr.get()))
			{
				return mesh;
			}
		}
		return nullptr;
	};

	const std::string actorIdA = defaultSceneAssetActorPersistentId("object", 1);
	const std::string actorIdB = defaultSceneAssetActorPersistentId("object", 2);
	GLengine::Actor* actorA = findWorldActor(world, actorIdA);
	GLengine::Actor* actorB = findWorldActor(world, actorIdB);
	check(actorA != nullptr && actorB != nullptr,
		"dual-ball actors found under derived persistent ids " + actorIdA + " / " + actorIdB);
	check(actorA != nullptr && actorA->getRootComponent() != nullptr
			&& actorA->getRootComponent()->getPersistentId() == defaultSceneAssetRootPersistentId("object", 1),
		"dual-ball actor A root component carries the derived root id");
	GLengine::MeshComponent* meshComponentA = findMeshComponent(actorA);
	GLengine::MeshComponent* meshComponentB = findMeshComponent(actorB);
	check(meshComponentA != nullptr && meshComponentB != nullptr, "dual-ball actors own a MeshComponent each");
	std::shared_ptr<GLframework::Object> renderObjectA;
	std::shared_ptr<GLframework::Object> renderObjectB;
	if (meshComponentA != nullptr)
	{
		renderObjectA = meshComponentA->getMesh();
	}
	if (meshComponentB != nullptr)
	{
		renderObjectB = meshComponentB->getMesh();
	}
	check(renderObjectA != nullptr && renderObjectB != nullptr, "dual-ball MeshComponents hold render objects");

	glm::vec3 worldLocationA{ 0.0f };
	glm::vec3 worldLocationB{ 0.0f };
	check(WAIntegration::waReadWorldActorLocation(world, actorIdA, &worldLocationA)
			&& vecNear(worldLocationA, glm::vec3(-1.5f, 0.0f, 0.0f)),
		"actor A world location is (-1.5,0,0)");
	check(WAIntegration::waReadWorldActorLocation(world, actorIdB, &worldLocationB)
			&& vecNear(worldLocationB, glm::vec3(1.5f, 0.5f, 0.0f)),
		"actor B world location is (1.5,0.5,0)");

	// Rows of the document resolve to the actors through WorldIndex.
	{
		const WorldCommitStamp commit = GL_EDITOR::makeWorldCommitStamp(generation, nullptr);
		const WorldSessionAccess access = GL_EDITOR::makeWorldSessionAccess(true, WorldSceneOrigin::Document, true);
		WorldIndex index = WorldIndex::build(world, commit, access);
		check(index.entryCount() == 4u && index.ambiguousCount() == 0u,
			"dual-ball index has 4 entries (2 actors + 2 roots) and no ambiguity, got "
			+ std::to_string(index.entryCount()) + " / " + std::to_string(index.ambiguousCount()));
		const bool bound = index.bindSceneAssetRows(dual->asset);
		check(bound && index.rowCount() == 2u, "dual-ball binds 2 document rows");
		WorldResolvedTarget targetA{};
		WorldResolvedTarget targetB{};
		check(index.resolveRow("object#1", false, &targetA) && targetA.outcome == WorldResolveOutcome::Hit
				&& targetA.actor == actorA && targetA.component == nullptr && targetA.actorRoot == actorA->getRootComponent(),
			"row object#1 resolves to actor A (actor key, component empty, actorRoot set)");
		WorldResolvedTarget targetARoot{};
		check(index.resolveRow("object#1", true, &targetARoot) && targetARoot.outcome == WorldResolveOutcome::Hit
				&& targetARoot.actor == actorA && targetARoot.component == actorA->getRootComponent()
				&& targetARoot.actorRoot == actorA->getRootComponent(),
			"row object#1 root key resolves to actor A's root component");
		check(index.resolveRow("object#2", false, &targetB) && targetB.outcome == WorldResolveOutcome::Hit
				&& targetB.actor == actorB,
			"row object#2 resolves to actor B");
		check(targetA.key == WorldKey{ generation, GL_EDITOR::WorldEntityKind::Actor, actorIdA },
			"row object#1 key is (generation, Actor, " + actorIdA + ")");
	}

	// Hierarchy sample: P > A > A2 with independent B.
	{
		SceneAssetBuildStats hierarchyStats{};
		std::string hierarchyError;
		GLengine::World hierarchyWorld("WA Integration Hierarchy World");
		const bool built = SceneAssetWorldBuilder::build(hierarchy->asset, hierarchyWorld, buildContext, &hierarchyStats, &hierarchyError);
		check(built, "hierarchy world build failed: " + hierarchyError);
		check(hierarchyStats.actorsCreated == 4 && hierarchyStats.componentsCreated == 4,
			"hierarchy build creates 4 actors / 4 components, got "
			+ std::to_string(hierarchyStats.actorsCreated) + "/" + std::to_string(hierarchyStats.componentsCreated));
		check(hierarchyStats.roots == 2 && hierarchyStats.parentLinks == 2,
			"hierarchy build has 2 roots / 2 parent links, got "
			+ std::to_string(hierarchyStats.roots) + "/" + std::to_string(hierarchyStats.parentLinks));
		check(hierarchyStats.meshesCreated == 2 && hierarchyStats.skippedMeshes == 0,
			"hierarchy build creates meshes for A and B only, got "
			+ std::to_string(hierarchyStats.meshesCreated) + " skipped " + std::to_string(hierarchyStats.skippedMeshes));
		const std::string actorIdP = defaultSceneAssetActorPersistentId("object", 10);
		const std::string actorIdA11 = defaultSceneAssetActorPersistentId("object", 11);
		const std::string actorIdA12 = defaultSceneAssetActorPersistentId("object", 12);
		const std::string actorIdB13 = defaultSceneAssetActorPersistentId("object", 13);
		GLengine::Actor* actorP = findWorldActor(hierarchyWorld, actorIdP);
		GLengine::Actor* actorA11 = findWorldActor(hierarchyWorld, actorIdA11);
		GLengine::Actor* actorA12 = findWorldActor(hierarchyWorld, actorIdA12);
		GLengine::Actor* actorB13 = findWorldActor(hierarchyWorld, actorIdB13);
		check(actorP != nullptr && actorA11 != nullptr && actorA12 != nullptr && actorB13 != nullptr,
			"hierarchy actors P/A/A2/B found under derived persistent ids");
		check(actorA11 != nullptr && actorA11->getRootComponent() != nullptr
				&& actorA11->getRootComponent()->getParent() == (actorP != nullptr ? actorP->getRootComponent() : nullptr),
			"hierarchy A root is parented to P root");
		check(actorA12 != nullptr && actorA12->getRootComponent() != nullptr
				&& actorA12->getRootComponent()->getParent() == (actorA11 != nullptr ? actorA11->getRootComponent() : nullptr),
			"hierarchy A2 root is parented to A root");
		check(actorB13 != nullptr && actorB13->getRootComponent() != nullptr
				&& actorB13->getRootComponent()->getParent() == nullptr,
			"hierarchy B root is independent");
		glm::vec3 hierarchyLocationP{ 0.0f };
		glm::vec3 hierarchyLocationA{ 0.0f };
		glm::vec3 hierarchyLocationA2{ 0.0f };
		check(WAIntegration::waReadWorldActorLocation(hierarchyWorld, actorIdP, &hierarchyLocationP)
				&& vecNear(hierarchyLocationP, glm::vec3(3.0f, 0.0f, 0.0f)),
			"hierarchy P world location is (3,0,0)");
		check(WAIntegration::waReadWorldActorLocation(hierarchyWorld, actorIdA11, &hierarchyLocationA)
				&& vecNear(hierarchyLocationA, glm::vec3(1.0f, 0.0f, 0.0f)),
			"hierarchy A relative location is (1,0,0)");
		check(WAIntegration::waReadWorldActorLocation(hierarchyWorld, actorIdA12, &hierarchyLocationA2)
				&& vecNear(hierarchyLocationA2, glm::vec3(0.0f, 0.0f, 0.0f)),
			"hierarchy A2 relative location is (0,0,0)");
	}

	// ------------------------------------------------------------------
	// 4. State collector sequence on the dual-ball document
	// ------------------------------------------------------------------
	EditCommandStack commands;
	EditTransactionLog transactions;
	EditorDocument document(&transactions, &commands);
	std::string documentError;
	const bool documentCreated = document.newDocument("WA Integration Sample", &documentError);
	check(documentCreated, "newDocument failed: " + documentError);
	// The sample document is written straight into the shell document: this
	// check is about the state collector, not about document IO (W5/W6).
	document.sceneAsset() = dual->asset;

	GL_RUNTIME::RuntimeFrameDisplaySnapshot display{};
	display.valid = true;
	display.frameId = 42;
	display.projectionVersion = GL_SCENE::worldProjectionVersion();
	display.framebufferWidth = 1280;
	display.framebufferHeight = 720;
	display.cameraAspect = 1280.0f / 720.0f;
	display.cameraPosition = glm::vec3(0.0f, 2.0f, 8.0f);
	display.cameraUp = glm::vec3(0.0f, 1.0f, 0.0f);
	display.cameraRight = glm::vec3(1.0f, 0.0f, 0.0f);
	display.sceneNodeCount = 2;
	display.matrixChecksum = 0x5A17ull;

	SelectionSnapshot selection{};
	selection.selectionVersion = 7;
	selection.documentGeneration = generation;
	auto makeSelectionKey = [&generation](const std::string& persistentId, std::uint64_t docId, std::uint64_t serialId) -> SelectionKey
	{
		SelectionKey key{};
		key.domain = GL_EDITOR::SelectionDomain::Scene;
		key.kind = GL_EDITOR::SelectionTargetKind::Object;
		key.documentGeneration = generation;
		key.nameSpace = "scene";
		key.docId = docId;
		key.persistentId = persistentId;
		key.serialId = serialId;
		key.label = persistentId;
		return key;
	};
	selection.orderedKeys.push_back(makeSelectionKey(actorIdA, 1, renderObjectA != nullptr ? renderObjectA->getSerialId() : 0));
	selection.orderedKeys.push_back(makeSelectionKey(actorIdB, 2, renderObjectB != nullptr ? renderObjectB->getSerialId() : 0));

	auto collect = [&](const SelectionSnapshot* selected, bool fault) -> WaStateSnapshot
	{
		WaStateInputs inputs;
		inputs.world = &world;
		inputs.generation = generation;
		inputs.commands = &commands;
		inputs.transactions = &transactions;
		inputs.document = &document;
		inputs.selection = selected;
		inputs.display = display;
		inputs.hasDisplay = true;
		inputs.asset = &document.sceneAsset();
		inputs.fault = fault;
		inputs.worldEditable = true;
		inputs.origin = WorldSceneOrigin::Document;
		return WAIntegration::collectWaState(inputs);
	};

	const WaStateSnapshot baseline = collect(nullptr, false);
	check(baseline.generation == generation, "collector reports the shared document generation");
	check(!baseline.dirty && !baseline.commandDirty && !baseline.transactionDirty, "fresh document collects as clean");
	check(baseline.stateRevision == baseline.savedStateRevision && baseline.undoDepth == 0 && baseline.redoDepth == 0,
		"fresh document is at its saved revision with empty history");
	check(baseline.worldActors == 2 && baseline.worldComponents == 2, "collector counts 2 world actors / 2 components");
	check(baseline.rowBindingsTotal == 2 && baseline.rowBindingsResolved == 2, "collector sees 2/2 document rows bound");
	check(baseline.indexAmbiguous == 0, "collector sees no ambiguous world identity");
	check(baseline.transactionDepth == 0 && baseline.transactionRedoDepth == 0, "collector sees an empty transaction log");
	check(!baseline.hasSelection && baseline.selectionCount == 0, "no selection collected when none is supplied");
	check(baseline.hasDisplay && baseline.displayValid && baseline.displayFrameId == 42
			&& baseline.displayProjectionVersion == display.projectionVersion
			&& near(baseline.cameraAspect, 1280.0f / 720.0f)
			&& baseline.displaySceneNodeCount == 2 && baseline.displayMatrixChecksum == 0x5A17ull,
		"collector copies the display snapshot fields verbatim");
	check(!baseline.hasPath && baseline.fileHash.empty(), "in-memory document has no path / file hash");
	reportLine("World authority integration state: baseline " + WAIntegration::formatWaState(baseline));

	// Partial selection: A + B with a newer selection version is collected.
	SelectionSnapshot partial = selection;
	partial.selectionVersion = 9;
	partial.orderedKeys.clear();
	partial.orderedKeys.push_back(selection.orderedKeys[0]);
	const WaStateSnapshot selectedState = collect(&partial, false);
	check(selectedState.hasSelection && selectedState.selectionVersion == 9 && selectedState.selectionCount == 1,
		"partial selection collects version 9 / count 1");
	check(selectedState.selectionKeys.find(actorIdA) != std::string::npos
			&& selectedState.selectionKeys.find(actorIdB) == std::string::npos,
		"partial selection keys name only actor A");
	check(selectedState.stateRevision == baseline.stateRevision && selectedState.undoDepth == baseline.undoDepth,
		"collecting a selection never mutates edit state");

	// Routed write path: Inspector-style write through WorldObjectTransformRoute.
	WorldObjectTransformRoute route = GL_EDITOR::makeWorldObjectTransformRoute(
		&world, renderObjectA, &commands, generation, true, WorldSceneOrigin::Document);
	check(route.resolved && route.editable, "transform route for A resolves as editable");
	const glm::vec3 routeOriginal = GL_EDITOR::readWorldObjectTransformField(route, WorldObjectField::Location);
	check(vecNear(routeOriginal, glm::vec3(-1.5f, 0.0f, 0.0f)),
		"route reads A location (-1.5,0,0) from the World authority");

	const GL_EDITOR::WorldObjectWriteResult noOp = GL_EDITOR::writeWorldObjectTransformField(
		route, WorldObjectField::Location, routeOriginal);
	check(noOp.ok && !noOp.changed, "writing the unchanged location is a successful no-op");
	const WaStateSnapshot afterNoOp = collect(&selection, false);
	check(afterNoOp.stateRevision == baseline.stateRevision && afterNoOp.undoDepth == 0 && !afterNoOp.dirty
			&& afterNoOp.operationSerial == baseline.operationSerial && afterNoOp.commandUndoBytes == 0,
		"no-op write leaves revision, serial, history and dirty untouched");

	const GL_EDITOR::WorldObjectWriteResult wrote = GL_EDITOR::writeWorldObjectTransformField(
		route, WorldObjectField::Location, glm::vec3(-2.5f, 0.0f, 0.0f));
	check(wrote.ok && wrote.changed, "routed location write to (-2.5,0,0) succeeds as changed");
	const WaStateSnapshot afterWrite = collect(&selection, false);
	check(afterWrite.stateRevision == baseline.stateRevision + 1, "one routed write advances the state revision by 1");
	check(afterWrite.operationSerial == baseline.operationSerial + 1, "one routed write advances the operation serial by 1");
	check(afterWrite.undoDepth == 1 && afterWrite.redoDepth == 0, "one routed write leaves undo depth 1 / redo 0");
	check(afterWrite.dirty && afterWrite.commandDirty && afterWrite.savedStateRevision == baseline.savedStateRevision,
		"one routed write makes the document dirty while the saved revision stays put");
	check(afterWrite.commandUndoBytes > 0, "undo history records positive bytes after the routed write");
	glm::vec3 worldAfterWrite{ 0.0f };
	check(WAIntegration::waReadWorldActorLocation(world, actorIdA, &worldAfterWrite)
			&& vecNear(worldAfterWrite, glm::vec3(-2.5f, 0.0f, 0.0f)),
		"World authority holds A at (-2.5,0,0) after the routed write");
	glm::vec3 documentAfterWrite{ 0.0f };
	const bool readDocumentRow = WAIntegration::waReadAssetObjectLocation(document.sceneAsset(), 1, &documentAfterWrite);
	check(readDocumentRow && vecNear(documentAfterWrite, glm::vec3(-1.5f, 0.0f, 0.0f)),
		"document row for A still holds (-1.5,0,0): the World is the authority, the row follows on projection");
	check(afterWrite.selectionVersion == 7 && afterWrite.selectionCount == 2
			&& afterWrite.selectionVersion == afterNoOp.selectionVersion
			&& afterWrite.selectionCount == afterNoOp.selectionCount
			&& afterWrite.selectionKeys == afterNoOp.selectionKeys,
		"routed write does not touch selection version, count or keys");
	check(afterWrite.displayFrameId == 42 && afterWrite.displayProjectionVersion == display.projectionVersion
			&& afterWrite.displayMatrixChecksum == 0x5A17ull && afterWrite.displaySceneNodeCount == 2
			&& vecNear(afterWrite.cameraPosition, glm::vec3(0.0f, 2.0f, 8.0f)),
		"routed write does not rewrite the captured display snapshot");
	reportLine("World authority integration state: after-write " + WAIntegration::formatWaState(afterWrite));

	const bool undone = commands.undo();
	check(undone, "command stack undo succeeds");
	const WaStateSnapshot afterUndo = collect(&selection, false);
	check(afterUndo.stateRevision == baseline.stateRevision, "undo restores the previous state revision");
	check(afterUndo.undoDepth == 0 && afterUndo.redoDepth == 1, "undo moves the entry to the redo stack");
	check(!afterUndo.dirty && !afterUndo.commandDirty, "undo back to the save point is clean again");
	check(afterUndo.commandUndoBytes == 0, "undo empties the recorded command bytes");
	glm::vec3 worldAfterUndo{ 0.0f };
	check(WAIntegration::waReadWorldActorLocation(world, actorIdA, &worldAfterUndo)
			&& vecNear(worldAfterUndo, routeOriginal),
		"World authority is back at (-1.5,0,0) after undo");
	reportLine("World authority integration state: after-undo " + WAIntegration::formatWaState(afterUndo));

	const bool redone = commands.redo();
	check(redone, "command stack redo succeeds");
	const WaStateSnapshot afterRedo = collect(&selection, false);
	check(afterRedo.stateRevision == afterWrite.stateRevision, "redo restores the post-write state revision");
	check(afterRedo.undoDepth == 1 && afterRedo.redoDepth == 0 && afterRedo.dirty, "redo restores depth 1 / redo 0 / dirty");
	check(afterRedo.commandUndoBytes == afterWrite.commandUndoBytes, "redo restores the recorded command bytes");
	glm::vec3 worldAfterRedo{ 0.0f };
	check(WAIntegration::waReadWorldActorLocation(world, actorIdA, &worldAfterRedo)
			&& vecNear(worldAfterRedo, glm::vec3(-2.5f, 0.0f, 0.0f)),
		"World authority is back at (-2.5,0,0) after redo");
	reportLine("World authority integration state: after-redo " + WAIntegration::formatWaState(afterRedo));

	// Fault is caller-supplied and must not disturb the other fields.
	const WaStateSnapshot faultState = collect(&selection, true);
	check(faultState.fault && !afterRedo.fault, "collector reports the caller-supplied fault flag verbatim");
	check(faultState.stateRevision == afterRedo.stateRevision && faultState.undoDepth == afterRedo.undoDepth
			&& faultState.worldActors == afterRedo.worldActors && faultState.selectionVersion == afterRedo.selectionVersion,
		"fault flag is orthogonal to the collected editor state");

	bool passed = failures.empty();
	for (const std::string& failure : failures)
	{
		reportLine("World authority integration failure: " + failure);
	}
	const int checksTotal = checksPassed + static_cast<int>(failures.size());
	reportLine("World authority integration stats: samples=" + std::to_string(samples.size())
		+ ", textRoundTrip=" + std::to_string(textRoundTrips) + "/" + std::to_string(samples.size())
		+ ", binaryRoundTrip=" + std::to_string(binaryRoundTrips) + "/" + std::to_string(samples.size())
		+ ", dualWorld=actors " + std::to_string(dualBuildStats.actorsCreated) + "/components " + std::to_string(dualBuildStats.componentsCreated)
			+ "/meshes " + std::to_string(dualBuildStats.meshesCreated) + "/materials " + std::to_string(dualBuildStats.materialsCreated)
		+ ", rowBindings=" + std::to_string(afterWrite.rowBindingsResolved) + "/" + std::to_string(afterWrite.rowBindingsTotal)
		+ ", undoRedo=" + yesNo(undone && redone) + ", stateChecks=" + std::to_string(checksPassed) + "/" + std::to_string(checksTotal)
		+ ", passed=" + yesNo(passed));
	if (!passed)
	{
		GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
	}
	return passed;
}
