	void reportEditorBoxSelection(GLframework::AppRuntimeContext&)
	{
		using namespace GL_EDITOR;
		PickFrame frame{};
		frame.valid = true;
		frame.frameId = 9;
		frame.documentGeneration = sharedDocumentGeneration();
		frame.contentWidth = 200;
		frame.contentHeight = 100;
		frame.contentRect = { 10, 20, 200, 100 };
		for (int i = 0; i < 16; i += 5)
			frame.viewMatrix[i] = frame.projectionMatrix[i] = 1.0f;

		EditorInputRouter router;
		router.capturePickFrame(frame);
		const auto left = EditorPointerButton::Left;
		router.onPointerDown(left, 145, 100, GLFW_MOD_SHIFT);
		const auto move = router.onPointerMove(20, 40);
		const auto rect = router.boxRect();
		const auto release = router.onPointerUp(left, 20, 40, 0);
		const bool routing = !move.forwardToCamera && !release.forwardToCamera
			&& rect.x == 20 && rect.y == 40 && rect.width == 125 && rect.height == 60
			&& release.events.size() == 1 && release.events.front().action == EditorPointerAction::BoxCompleted
			&& router.state() == EditorInputRouterState::Idle && router.dragStartCount() == 0;
		router.onPointerDown(left, 20, 40, GLFW_MOD_SHIFT);
		router.onPointerMove(145, 100);
		router.setCaptureState({ true, true, true });
		const bool cancel = router.onPointerUp(left, 145, 100, 0).swallowed && router.clickCount() == 0;
		router.setCaptureState({});
		router.onPointerDown(left, 20, 40, GLFW_MOD_SHIFT);
		const auto fast = router.onPointerUp(left, 145, 100, GLFW_MOD_CONTROL);
		const bool fastDrag = fast.events.size() == 1 && fast.events.front().action == EditorPointerAction::BoxCompleted
			&& fast.events.front().mods == GLFW_MOD_CONTROL && !fast.forwardToCamera;
		router.armNextBox();
		router.onPointerDown(left, 20, 40, 0);
		const auto armed = router.onPointerUp(left, 145, 100, 0);
		const bool menuBox = armed.events.size() == 1 && armed.events.front().action == EditorPointerAction::BoxCompleted;
		router.setCaptureState({ false, true, true, false });
		router.onPointerDown(left, 20, 40, GLFW_MOD_SHIFT);
		const bool camera = router.onPointerMove(145, 100).forwardToCamera
			&& router.onPointerUp(left, 145, 100, 0).forwardToCamera;

		auto a = std::make_shared<GLframework::Object>(glm::vec3(0));
		auto b = std::make_shared<GLframework::Object>(glm::vec3(0));
		auto c = std::make_shared<GLframework::Object>(glm::vec3(0));
		auto candidate = [&](const ObjectSelectionModel::Object& object, float x, float z)
		{
			EditorPickCandidate item{};
			item.object = object;
			item.key.documentGeneration = frame.documentGeneration;
			item.key.serialId = object->getSerialId();
			item.localBoundsMin = glm::vec3(-0.1f);
			item.localBoundsMax = glm::vec3(0.1f);
			item.worldMatrix = glm::translate(glm::mat4(1), glm::vec3(x, 0, z));
			return item;
		};
		// Partial overlap, two visible slots of one host, outside and fully behind.
		std::vector<EditorPickCandidate> items = { candidate(a, -0.95f, 0), candidate(b, 0, 0),
			candidate(b, 0.2f, 0), candidate(c, 0.8f, 0), candidate(c, 0, -2) };
		auto hit = pickBox(frame, rect, items);
		const bool bounds = hit.status == ResolveStatus::Hit && hit.objects.size() == 2
			&& hit.objects.front() == a && hit.objects.back() == b;
		SelectionContext selection;
		setSelectionGeneration(selection, frame.documentGeneration);
		selectObject(selection, c);
		int notifications = 0;
		selection.objectSelection.addChangeListener([&](const SelectionChanged&) { ++notifications; });
		applyViewportBox(selection, hit, false);
		const bool ordered = notifications == 1 && selection.selectedObject.lock() == b
			&& selection.kind == SelectionKind::Object && getSelectedObjects(selection) == hit.objects
			&& selection.objectSelection.snapshot().primary()->serialId == b->getSerialId();
		auto toggle = pickBox(frame, { 100, 40, 100, 60 }, items);
		applyViewportBox(selection, toggle, true);
		const bool toggled = notifications == 2 && getSelectedObjects(selection) == std::vector<ObjectSelectionModel::Object>{ a, c };
		items.back().key.documentGeneration++;
		const auto stale = pickBox(frame, rect, items);
		applyViewportBox(selection, stale, false);
		items.back().key.documentGeneration--;
		items.back().worldMatrix = glm::mat4(0);
		const auto invalid = pickBox(frame, rect, items);
		applyViewportBox(selection, invalid, false);
		const bool guarded = stale.status == ResolveStatus::Stale && invalid.status == ResolveStatus::Invalid && notifications == 2;
		const bool history = navigateObjectSelection(selection, false) && getSelectedObjects(selection) == hit.objects
			&& navigateObjectSelection(selection, true) && getSelectedObject(selection) == c;
		const auto miss = pickBox(frame, { 10, 20, 10, 10 }, {});
		const bool missKeeps = !applyViewportBox(selection, miss, true) && getSelectedObject(selection) == c;
		const bool missClears = applyViewportBox(selection, miss, false) && selection.kind == SelectionKind::None;
		ensureSelectionIsInitialized(selection, a);
		const bool empty = missKeeps && missClears && !getSelectedObject(selection);
		setSelectionGeneration(selection, frame.documentGeneration + 1);
		const bool reset = !navigateObjectSelection(selection, false) && getSelectedObjects(selection).empty();

		GLengine::World world("Box selection delete");
		GLengine::Actor *parent = nullptr, *child = nullptr, *other = nullptr;
		bool structure = editorCreateEmptyActor(world, "Parent", &parent)
			&& editorCreateEmptyActor(world, "Child", &child)
			&& editorCreateEmptyActor(world, "Other", &other)
			&& editorReparentActor(world, *child, parent->getRootComponent());
		if (structure)
		{
			setSelectionGeneration(selection, frame.documentGeneration);
			selectComponent(selection, child->getRootComponent(), "Child");
			toggleComponentSelection(selection, parent->getRootComponent(), "Parent");
			toggleComponentSelection(selection, other->getRootComponent(), "Other");
			const auto parentId = parent->getPersistentId();
			EditCommandStack stack;
			stack.setByteBudget(1);
			structure = !deleteEditorSelection(world, false, selection, stack, nullptr).ok
				&& !deleteEditorSelection(world, true, selection, stack, nullptr).ok
				&& world.getPersistentLevel()->getActors().size() == 3 && !stack.isDirty()
				&& selection.selectedComponents.size() == 3;
			stack.setByteBudget(EditCommandStack::kMaxBytes);
			structure = structure && deleteEditorSelection(world, true, selection, stack, nullptr).ok
				&& stack.getDepth() == 1 && world.getPersistentLevel()->getActors().empty()
				&& selection.kind == SelectionKind::None && selection.selectedComponents.empty()
				&& stack.undo() && !stack.isDirty() && world.getPersistentLevel()->getActors().size() == 3;
			auto* restored = findEditorActorByPersistentId(world, parentId);
			structure = structure && restored && collectEditorActorSubtree(world, *restored).size() == 2
				&& stack.redo() && world.getPersistentLevel()->getActors().empty();
		}
		// A box can select render mirrors managed by different owners. One
		// unresolved mirror must veto the entire delete. On checked undo, a
		// collision restoring A must roll back the already-restored B as well.
		auto scene = std::make_shared<GLframework::Scene>();
		auto* level = world.getPersistentLevel();
		auto addMirror = [&](const ObjectSelectionModel::Object& object, const std::string& id)
		{
			auto& actor = level->spawnActor<GLengine::LegacyObjectActor>(object, id);
			actor.setPersistentId(id);
			actor.getRootComponent()->setPersistentId(id + "-root");
			scene->addChild(object);
		};
		addMirror(a, "box-a");
		addMirror(b, "box-b");
		EditCommandStack mirrorStack;
		selectObject(selection, c);
		toggleObjectSelection(selection, a);
		bool mirrors = !deleteEditorSelection(world, true, selection, mirrorStack, scene.get()).ok
			&& scene->getChildren().size() == 2 && !mirrorStack.isDirty();
		auto* second = findEditorActorByPersistentId(world, "box-b");
		mirrors = mirrors && second && applyViewportBox(selection, hit, false);
		if (second)
		{
			second->setPersistentId("box-a");
			mirrors = mirrors && !deleteEditorSelection(world, true, selection, mirrorStack, scene.get()).ok
				&& scene->getChildren().size() == 2 && !mirrorStack.isDirty();
			if (mirrors) second->setPersistentId("box-b");
		}
		mirrors = mirrors
			&& deleteEditorSelection(world, true, selection, mirrorStack, scene.get()).ok
			&& scene->getChildren().empty() && !navigateObjectSelection(selection, false);
		auto& conflict = level->spawnActor<GLengine::Actor>("Conflict");
		conflict.setPersistentId("box-a");
		mirrors = mirrors && !mirrorStack.undo() && mirrorStack.getDepth() == 1
			&& scene->getChildren().empty() && !findEditorActorByPersistentId(world, "box-b")
			&& level->removeActor(&conflict) && mirrorStack.undo() && scene->getChildren().size() == 2
			&& applyViewportBox(selection, hit, false) && mirrorStack.redo();
		pruneMissingEditorSelection(selection, world);
		mirrors = mirrors && selection.kind == SelectionKind::None;
		const bool passed = routing && menuBox && cancel && camera && fastDrag && bounds && ordered && toggled && guarded
			&& history && empty && reset && structure && mirrors;
		reportLine("Editor box selection stats: routing=" + yesNo(routing) + ", menuBox=" + yesNo(menuBox) + ", cancel=" + yesNo(cancel)
			+ ", camera=" + yesNo(camera) + ", fastDrag=" + yesNo(fastDrag) + ", bounds=" + yesNo(bounds) + ", ordered=" + yesNo(ordered)
			+ ", toggle=" + yesNo(toggled) + ", guarded=" + yesNo(guarded) + ", history=" + yesNo(history)
			+ ", empty=" + yesNo(empty) + ", reset=" + yesNo(reset) + ", composite=" + yesNo(structure)
			+ ", mirrors=" + yesNo(mirrors) + ", passed=" + yesNo(passed));
		if (!passed) GL_RUNTIME::RuntimeVerificationOutcome::markFailed();
	}
