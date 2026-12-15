	void reportSceneAssetLoadPolicy(GLframework::AppRuntimeContext& context)
	{
		using namespace GLengine::Serialization;
		using namespace GL_RUNTIME;

		SceneAsset valid{};
		valid.id = "verify-load-policy";
		valid.name = "Load Policy";
		auto& geometry = valid.geometries.emplace_back();
		geometry.id = 1;
		geometry.source = GeometrySource::sphere(0.5f, 8, 12);
		auto& material = valid.materials.emplace_back();
		material.id = 1;
		material.className = "PBR";
		auto& object = valid.objects.emplace_back();
		object.id = 1;
		object.className = "Mesh";
		object.geometry = 1;
		object.material = 1;

		SceneAsset missing = valid;
		missing.geometries.front().source = GeometrySource::loaded("out/missing_load_policy_mesh.obj");
		SceneAsset unsupported = valid;
		unsupported.materials.front().className = "MissingMaterialClass";
		SceneAsset unknown = valid;
		unknown.lights.emplace_back().id = 1;
		unknown.lights.front().className = "UnknownLight";
		unknown.cameras.emplace_back().id = 1;
		unknown.cameras.front().className = "UnknownCamera";
		SceneAsset illegal = valid;
		illegal.objects.front().id = 0;
		SceneAsset duplicate = valid;
		duplicate.objects.front().actorPersistentId = "shared-actor";
		auto& light = duplicate.lights.emplace_back();
		light.id = 1;
		light.actorPersistentId = "shared-actor";

		const auto* engine = context.engineAttachments.engine;
		const auto* world = context.engineAttachments.engineWorld;
		const auto* level = world ? world->getPersistentLevel() : nullptr;
		const auto scene = context.renderResources.sceneOffScreen();
		const auto generation = GL_EDITOR::sharedDocumentGeneration();
		const auto* assets = context.engineAttachments.assetSubsystem;
		const auto count = assets ? assets->getRegistry().count() : 0;
		const auto preserved = [&]()
		{
			return engine && world && engine->activeWorld() == world
				&& context.engineAttachments.engineWorld == world
				&& world->getPersistentLevel() == level
				&& context.renderResources.sceneOffScreen() == scene
				&& GL_EDITOR::sharedDocumentGeneration() == generation
				&& (!assets || assets->getRegistry().count() == count);
		};
		const auto rejected = [&](const SceneAsset& asset, const std::string& reason)
		{
			const auto result = reloadSceneFromDocument(context, asset, true, LoadPolicy::EditorStrict);
			return !result.ok && result.error.find(reason) != std::string::npos && preserved();
		};
		SceneAsset collision = valid;
		collision.objects.front().rootPersistentId = "already-used";
		auto& child = collision.components.emplace_back();
		child.index = 1;
		child.ownerKind = "object";
		child.ownerId = 1;
		child.persistentId = "already-used";
		auto& owner = collision.objects.emplace_back();
		owner.id = 2;
		owner.className = "Object";
		child.ownerId = 2;
		const bool componentCollision = rejected(collision, "duplicate component persistentId");
		const bool missingRejected = rejected(missing, "skippedMeshes=1");
		const bool materialRejected = rejected(unsupported, "unsupportedMaterials=1");
		const bool classesRejected = rejected(unknown, "unsupportedLights=1")
			&& rejected(unknown, "unsupportedCameras=1");
		const bool idRejected = rejected(illegal, "object id")
			&& rejected(duplicate, "duplicate actor persistentId");
		ReloadTransaction good(context, LoadPolicy::EditorStrict);
		const bool goodAccepted = good.prepare(valid, true) && good.stats().meshes == 1;
		good.abort();

		const std::string path = (std::filesystem::temp_directory_path()
			/ ("text2_load_policy_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
				+ ".scene")).string();
		char app[] = "verify";
		std::string sceneArg = "--scene=" + path;
		char verifyArg[] = "--verify-scene-asset-load-policy";
		char strictArg[] = "--strict-scene-load";
		char* args[] = { app, sceneArg.data(), verifyArg, strictArg };
		const auto parse = [&](int argc)
		{
			return RuntimeContentConfigPolicy::makeContentLifecycleConfig(
				makeShellConfigFromArguments(argc, args), 640, 480).scene;
		};
		const auto runtime = parse(2);
		const auto verification = parse(3);
		const auto strict = parse(4);
		const bool switches = runtime.loadPolicy == LoadPolicy::RuntimeCompat
			&& verification.loadPolicy == LoadPolicy::VerificationCompat
			&& strict.loadPolicy == LoadPolicy::EditorStrict && strict.sceneAssetPath == path;
		std::string error;
		const auto acceptsDegradation = [&](const RuntimeScenePrepareConfig& config)
		{
			GLengine::World probe("Load Policy Probe");
			SceneAssetBuildContext build{};
			build.renderer = context.renderResources.renderer().get();
			build.loadPolicy = config.loadPolicy;
			const auto result = prepareSceneFromAsset(config.sceneAssetPath, probe, build);
			return result.ok() && result.stats.actorsCreated == 1
				&& result.stats.skippedMeshes == 1 && result.stats.unresolvedRefs == 1
				&& result.stats.unsupportedMaterials == 1;
		};
		missing.materials.front().className = unsupported.materials.front().className;
		const bool written = missing.write(path, &error);
		const bool runtimeCompat = written && acceptsDegradation(runtime);
		const bool verificationCompat = written && acceptsDegradation(verification);
		const bool cliRejected = written && switches && !prepareSceneAsset(context, strict) && preserved();
		auto noScene = strict;
		noScene.sceneAssetPath.clear();
		const bool noSceneAccepted = prepareSceneAsset(context, noScene) && preserved();
		std::error_code cleanup;
		std::filesystem::remove(path, cleanup);

		const bool passed = missingRejected && materialRejected && classesRejected && idRejected
			&& goodAccepted && runtimeCompat && verificationCompat && switches && cliRejected
			&& noSceneAccepted && componentCollision && preserved();
		reportLine("Scene asset load policy stats: missingRejected=" + yesNo(missingRejected)
			+ ", materialRejected=" + yesNo(materialRejected) + ", classesRejected=" + yesNo(classesRejected)
			+ ", idRejected=" + yesNo(idRejected) + ", validAccepted=" + yesNo(goodAccepted)
			+ ", runtimeCompat=" + yesNo(runtimeCompat) + ", verificationCompat=" + yesNo(verificationCompat)
			+ ", switches=" + yesNo(switches) + ", cliRejected=" + yesNo(cliRejected)
			+ ", componentCollision=" + yesNo(componentCollision)
			+ ", noSceneAccepted=" + yesNo(noSceneAccepted)
			+ ", preserved=" + yesNo(preserved()) + ", passed=" + yesNo(passed));
		if (!passed)
		{
			RuntimeVerificationOutcome::markFailed();
		}
	}
