# UE5 启发式 Phase 1 执行计划

## 状态

```text
Implemented and verified
```

## 本轮范围

实现最小 UE5 启发式 framework skeleton。

新增：

- `engine/Transform.h`
- `engine/EngineObject.h/.cpp`
- `engine/EngineContext.h`
- `engine/EngineSubsystem.h`
- `engine/ActorComponent.h/.cpp`
- `engine/SceneComponent.h/.cpp`
- `engine/Actor.h/.cpp`
- `engine/Level.h/.cpp`
- `engine/World.h/.cpp`
- `engine/Engine.h/.cpp`
- `engine/RendererSubsystem.h/.cpp`
- `engine/ActorAdapters.h/.cpp`
- `engine/LegacySceneWorldBuilder.h/.cpp`
- `engine/WorldLegacySceneExporter.h/.cpp`
- `tools/sceneSetup/WorldDrivenSceneSetup.h/.cpp`
- `tools/sceneSetup/SceneSetupPipeline.h/.cpp`

修改：

- `text2.vcxproj`
- `text2.vcxproj.filters`
- `work.md`
- `worked.md`

不做：

- 不改 `main.cpp`。
- 不接入 renderer。
- 不改旧 scene setup。
- 不改 PBR shader。
- 不提交 `imgui.ini`。

## 验证

本轮最低验证：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\verify_pbr.ps1 -NoLinkDebugInfo -Modes showcase-spheres -DiscardCaptures
```

通过后才进入下一阶段。

当前验证结果：

```text
passed
```

验证时间：2026-05-25。

验证摘要：

- `Debug|x64` 构建通过。
- 新增 `engine/*.cpp` 已参与编译。
- `--verify-pbr-showcase-spheres` 运行通过。
- 当前 PBR showcase renderer stats 正常输出 `pbrShowcaseSpheres=6`、`pbrDeferredLightingDrawCalls=1`、`pbrDeferredTiledLightGridBound=yes`。
- `RendererSubsystem.cpp` 已参与编译，当前只作为 bridge，不接管 renderer 调度。
- `ActorAdapters.cpp` 已参与编译，当前提供旧 `Mesh / Light / Camera` 到 Actor/Component 的非侵入式桥接。
- `LegacySceneWorldBuilder.cpp` 已参与编译，当前提供旧 `Scene / Object` 到 `World / Level / Actor` 的非侵入式导入。
- 独立 C++ smoke 已验证旧 `Scene -> Object -> Object` 导入后 Actor 数量、组件 attach 和 transform 正确。
- `WorldLegacySceneExporter.cpp` 已参与编译，当前提供 `World / Level / Actor` 到旧 `Scene` 的非侵入式导出。
- `--verify-engine-world-scene-probe` 已通过，`Engine world prepared scene stats` 输出 `engineWorldProbeMeshes=1`，renderer stats 输出 `pbrGBufferDrawCalls=26`、`pbrDeferredLightingDrawCalls=1`。
- `WorldDrivenSceneSetup.cpp` 已参与编译，当前把 verification-only World probe 抽成 `tools/sceneSetup` 可复用 helper。
- `SceneSetupPipeline.cpp` 已参与编译，`RuntimeScenePreparer` 当前通过 pipeline 默认调用旧 `prepareDefaultScene(...)`。
- `--verify-engine-world-scene-probe` 已通过 `SceneSetupPipelineConfig` 接入 scene prepare 阶段；`Engine world scene probe stats` 只输出 1 次，没有重复添加。
- `SceneSetup.cpp` 已拆出基础设施、旧默认内容和 PBR preview 三个可组合入口，pipeline 可以在不创建旧房间和默认 PBR grid 的情况下准备 renderer、screen pass、environment precompute 和 lights。
- `--verify-engine-world-minimal-scene` 已通过，输出 `Engine world minimal scene stats: actors=5, sceneComponents=5, exportedObjects=5, exportedMeshes=4, sceneRootObjects=1, objectAttachments=4`。
- `--verify-engine-world-minimal-scene` 的 PBR scene stats 显示 `pbrPreviewMeshes=0`，`Engine world prepared scene stats` 显示 `engineWorldMinimalMeshes=4`，renderer stats 显示 `pbrGBufferDrawCalls=4`、`pbrDeferredLightingDrawCalls=1`。
- `AppRuntimeContext` 已新增 `engineWorld`，World-driven scene setup 会填充 runtime 持有的 World 后再导出给旧 renderer。
- `engine-world-scene-probe` 的 `Engine world prepared scene stats` 显示 `runtimeWorldActors=2`，`engine-world-minimal-scene` 显示 `runtimeWorldActors=5`。
- Editor hierarchy 已接入 runtime `engineWorld`，新增只读 `World -> Persistent Level -> Actor -> Component` 树显示和 Actor 选择。
- Editor inspector 已接入只读 Actor inspector，当前展示 Actor 类型、所属 World / Level、组件列表和 root `SceneComponent` transform。
- 默认 legacy scene path 已生成 read-only `engineWorld` mirror；`forward` 的 `Engine world prepared scene stats` 输出 `runtimeWorldActors=33`，legacy mirror stats 输出 `visitedObjects=33`、`actors=33`、`meshActors=32`、`componentAttachments=32`。
- Actor / Component inspector 已接入 `PropertyBuilder / drawProperties(...)` schema，当前统一描述只读 Actor 字段、Component 字段、SceneComponent transform 和 adapter 绑定信息。
- Actor / Component edit commit bridge 已接入：World-driven scene 中具备旧 `Object` adapter 的 `SceneComponent` relative transform 可以通过 schema 写回，并同步旧 renderer 对象 transform；legacy mirror 继续只读。
- Component direct selection 已接入：Engine World hierarchy 中 Component leaf 会进入 `SelectionKind::Component` 并使用独立 Component inspector。
- 最小 edit transaction boundary 已接入：`SceneComponent` transform 写回会记录 target、field、before、after，并标记 dirty；当前只记录，不执行 undo/redo。
- 最小 undo apply 已接入：可以撤销最近一条 `SceneComponent` Vec3 transform transaction，并同步写回 `SceneComponent` 与 adapter 旧对象；当前不支持 redo stack。
- Dirty/save transaction boundary 已接入：inspector 提供 `Mark Saved / Clear Transactions`，当前只管理编辑器 dirty/history 状态，不执行磁盘保存。
- Scene transform snapshot persistence boundary 已接入：可编辑 World-driven scene 可以保存 `SceneComponent` transform snapshot，verification 已断言 snapshot 文件写出。
- Scene transform snapshot load/apply boundary 已接入：snapshot 可以回放到 runtime `World`，并同步旧 renderer adapter；verification 会扰动组件后要求 apply 恢复。
- Stable scene path id 已接入：snapshot 写入 actor/component stable path，apply 优先按 stable path 匹配，并由 verification 断言 `matchedByStablePath>0`。
- Persistent id 字段已接入：`EngineObject` 提供可序列化 persistent id，World-driven scene preset 会写入确定性 persistent id，snapshot apply 优先按 persistent id 匹配，并由 verification 断言 `matchedByPersistentId>0`。
- Legacy mirror persistent id coverage 已接入：旧 `Scene / Object` 树导入 `engineWorld` 时会为 mirror World、Level、Actor 和 root SceneComponent 派生 deterministic persistent id，并由 `ExpectLegacyWorldMirror` 断言覆盖数量。
- Persistent id policy module 已接入：`engine/PersistentIdPolicy` 统一 id 格式为 `objectKind:source:scope:path`，当前已覆盖 `preset`、`legacy-mirror` 与 `imported-asset` 来源。
- Imported asset persistent id coverage 已接入：`--verify-pbr-import` 会把 Assimp PBR import probe 同步导入 runtime `engineWorld`，并由 `ExpectImportedAssetProbe` 断言 `persistentIdSource=imported-asset` 与 Actor / SceneComponent id 覆盖。
- Editor-created persistent id coverage 已接入：`EditorWorldActions::createEditorEmptyActor(...)` 和 `Create Empty Actor` UI 入口会生成 `actor:editor-created:*` / `component:editor-created:*`，并由 `engine-world-editor-create` verification 断言 snapshot 持久化。
- Scene package save/load boundary 已接入：`ScenePackage` 可把最小 `World / Level / Actor / SceneComponent` 层级保存为 `engine.world.scenePackage.v1`，再加载成新的 runtime `World`。
- `--verify-engine-world-scene-package` 已通过 focused verification，输出 `saved=yes`、`loaded=yes`、`loadedActors=5`、`loadedSceneComponents=5`、`loadedActorsWithPersistentIds=5`、`loadedSceneComponentsWithPersistentIds=5`。
- Scene package component type / adapter metadata 已接入：package 会写出 `MeshActor` / `LegacyObjectActor`、`MeshComponent` / `LegacyObjectComponent`、`adapter.kind`、`adapter.assetReference` 和 `adapter.materialType`，load 阶段会恢复 typed component 类。
- Scene package asset resolver / renderer reconstruction 已接入：`loadScenePackage(...)` 可通过 `ScenePackageAssetResolver` 根据 adapter reference 回填 `MeshComponent` / `LightComponent` / `LegacyObjectComponent` 的旧 renderer 对象，并由 verification 断言 `resolvedAdapterReferences=6`、`unresolvedAdapterReferences=0`。
- package-loaded World 已可重新导出到旧 renderer scene：`engine-world-scene-package` mode 断言 loaded World 导出 `exportedLoadedWorldObjects=6`、`exportedLoadedWorldMeshes=4`、`exportedLoadedWorldLights=1`、`exportedLoadedWorldLegacyObjects=1`、`exportedLoadedWorldAttachments=5`。
- AssetRegistry stable handle slice 已接入：`engine/AssetRegistry` 提供 `asset:<kind>:<source>:<path>` handle 工具，scene package 现在写出 `adapter.assetHandle=asset:mesh:runtime-generated:*` / `asset:legacy-object:runtime-generated:*` / `asset:light:runtime-generated:*`，同时保留 `adapter.assetReference=runtime-generated:*` fallback。
- Scene package typed actor restore 已接入：load 阶段会按保存的 actor type 恢复 `MeshActor`、`LightActor`、`LegacyObjectActor` 等动态类型，typed component 统计只记录实际类型匹配。
- `engine-world-scene-package` 已断言 `typedActors=6`、`loadedTypedActors=6`、`assetHandles=6`、`loadedAssetHandles=6`、`resolvedAssetHandles=6`、`unresolvedAssetHandles=0`。
- Scene package negative probes 已接入：loader 会统计 unknown actor/component type 与 invalid transform；verification 已断言 missing schema、invalid line、missing count 被拒绝，unknown type package fallback 成功。
- Imported asset stable handle coverage 已接入：`--verify-pbr-import` 导入 `fbx/test/test.fbx` 时会通过 `AssetRegistry` 注册 `asset:mesh:imported-asset:*`、`asset:material:imported-asset:*`、`asset:texture:imported-asset:*`，并由 verification 断言三类 handle 均存在。
- Imported asset scene package manifest 已接入：`--verify-pbr-import` 会保存并加载 `out/pbr_import_asset_scene_package.verification.ini`，断言 package 文件写出并读回 imported mesh/material/texture manifest。
- Editor asset browser / inspector 可见层已接入：`AppRuntimeContext` 持有 runtime `AssetRegistry`，Editor `asset browser` 面板可列出 imported / all asset handles，点击后通过 `selectedAssetHandle` 在 inspector 中查看 asset descriptor。
- `--verify-pbr-import` 已输出并断言 `Runtime asset registry stats: assets=3, meshAssets=1, materialAssets=1, textureAssets=1, importedAssetHandles=3`。
- Scene package graph validation 已接入：loader 会拒绝 duplicate persistent id、unresolved parent、invalid parent index、self-parent 和 cycle parent，并单独统计合法 cross-actor parent restore。
- `--verify-engine-world-scene-package` 已输出并断言 graph error 计数为 0，negative probes 中 duplicate/unresolved/self/cycle reject 均为 `yes`，`validCrossActorParentLoaded=yes`。
- Scene package asset manifest registry reload 已接入：`loadScenePackage(...)` 可通过 `ScenePackageLoadOptions::assetRegistry` 把 `assetManifest.N.*` 注册回 runtime `AssetRegistry`。
- `--verify-pbr-import` 已断言 imported asset package load 后 `registeredAssetManifest=3`、`registeredMeshAssets=1`、`registeredMaterialAssets=1`、`registeredTextureAssets=1`。
- AssetRegistry subsystem boundary 已接入：新增 `AssetSubsystem : EngineSubsystem`，runtime context 不再直接暴露裸 `AssetRegistry` 字段。
- Engine-owned AssetSubsystem handoff 已接入：`RuntimeApplicationShell` 通过 `Engine::addSubsystem<AssetSubsystem>()` 创建 asset subsystem，runtime context 只保存非拥有 `AssetSubsystem*`，editor/import/package load 通过 Engine-owned subsystem registry 工作。
- `--verify-pbr-import` 已在 Engine-owned AssetSubsystem 路径下通过，继续断言 runtime registry `assets=3`，并断言 package manifest load 后 `registeredAssetManifest=3`。
- Engine-owned World handoff first slice 已接入：`AppRuntimeContext::engineWorld` 改为非拥有 `World*`，scene setup pipeline 通过 `Engine::createWorld(...)` 创建 legacy mirror / World-driven runtime World，再把 active World 指针交给 editor、verification 和 snapshot 系统使用。
- `--verify-pbr` 与 `--verify-engine-world-minimal-scene` 已在 Engine-owned World 路径下通过，分别保持 `runtimeWorldActors=33` 和 `runtimeWorldActors=5`。
- Engine tick frame loop first slice 已接入：`RuntimeFrameRunner` 在旧 renderer frame pipeline 前调用 `Engine::tick(deltaSeconds)`，`Engine::createWorld(...)` 创建的 active World 会 begin play，verification 输出并断言 `Runtime engine tick stats`。
- Runtime frame clock 已接入：普通运行通过 `RuntimeFrameClock` 使用 `std::chrono::steady_clock` 计算 delta，verification 模式仍强制固定 `1.0f / 60.0f`，避免测试抖动。
- RendererSubsystem frame bridge 已接入：`RuntimeApplicationShell` 通过 `Engine::addSubsystem<RendererSubsystem>()` 创建 renderer subsystem，scene prepare 后绑定 runtime renderer，frame runner 在旧 renderer pipeline 前后调用 bridge begin/end。
- verification 已输出并断言 `Runtime renderer subsystem stats`：initialized、hasRenderer、runtimeRendererAttached、frameBridgeActive、begin/completed frame count、observed renderer passes、engine time/delta。
- RendererSubsystem render entry wrapper 已接入：`RuntimeFrameRunner` 通过 `RendererSubsystem::renderFrameBridge(...)` 包裹旧 `RuntimeFramePipeline::render(...)`，并由 verification 断言 `renderFrameBridgeCalls == beginFrames`。
- RendererSubsystem editor stats visibility 已接入：`AppRuntimeContext` 保存非拥有 `RendererSubsystem*`，Debug controller 面板展示 Engine-owned renderer subsystem frame bridge stats，verification 断言 runtime context 暴露的是同一个 subsystem。
- RendererSubsystem frame entry intent 已接入：`RendererSubsystem::renderFrameBridge(...)` 接收 engine-side `RendererFrameIntent`，记录 framebuffer size，并由 verification 断言 `frameConfigValid=yes` 和 framebuffer 尺寸大于 0。
- RendererSubsystem neutral frame pass stats 已接入：`RuntimeFramePipeline::render(...)` 返回 planned/executed/skipped pass 统计，application adapter 转换为 engine-side `plannedPassCount` / `executedPassCount` / `skippedPassCount`，verification 断言 planned == executed + skipped。
- Runtime renderer frame bridge adapter 已接入：application 层新增 `RuntimeRendererFrameBridgeAdapter`，集中负责旧 `RuntimeFramePipeline` stats 到 engine-side `RendererFrameResult` 的转换，`RuntimeFrameRunner` 不再直接依赖 runtime pipeline 实现细节。
- RendererSubsystem frame plan key 已接入：adapter 生成非路径 frame plan token，RendererSubsystem stats / verification / debug UI 均通过 `framePlanKey` 观察该 render intent token，Engine DTO 不再使用 `runtimePipeline*` 字段名。
- RendererSubsystem frame intent/result DTO 已接入：原临时 `RendererSubsystemFrameConfig` / `RendererSubsystemFrameRenderResult` 已整理为 `RendererFrameIntent` / `RendererFrameResult`，接口语义变为“输入 intent、输出 result”。
- Renderer backend interface 已接入：`RendererSubsystem::renderFrameBridge(...)` 不再接收 `std::function` callback，而是依赖 engine-side `RendererBackend`；application adapter 实现该接口并调用旧 `RuntimeFramePipeline`，verification 断言 `frameExecutorAttached=yes` 且 executor call count 与 bridge call count 一致。
- Renderer executor attachment boundary 已接入：`RuntimeApplicationShell` 持有 `RuntimeRendererFrameBridgeAdapter`，并把它作为非拥有 executor 指针附着到 `RendererSubsystem`；`RuntimeFrameRunner` 每帧只提交 frame intent，不再构造 executor。
- Renderer backend metadata contract 已接入：`RendererBackend` 暴露 backend key / readiness，RendererSubsystem stats、Engine diagnostics 和 verification 均可观察并断言 backend 已 ready 且 key 非 `none`。
- Renderer backend lifecycle stats 已接入：RendererSubsystem stats 记录 backend state、attach/detach count、ready/not-ready frame count，verification 断言正常 runtime path 中 backend state 为 ready 且 ready frame count 覆盖所有 render bridge call。
- Runtime renderer backend factory 已接入：`RuntimeApplicationShell` 通过 `RuntimeRendererBackendFactory` 创建 `RendererBackend`，再移交给 Engine-owned `RendererSubsystem`。
- Runtime renderer backend registry 已接入：`RuntimeApplicationShellConfig::rendererBackendKey` 通过 `RuntimeRendererBackendFactory::createBackend(...)` 按 key 选择 backend，RendererSubsystem stats 与 verification 记录 registry key / registry count。
- Renderer backend registry no-op verification 已接入：新增 `test-noop-renderer-backend`，通过 `--verify-renderer-backend-registry-noop` 证明 registry 能切换到不调用旧 `RuntimeFramePipeline` 的第二个 backend。
- Renderer backend Engine-owned ownership 已接入：`RendererSubsystem` 现在通过 `std::unique_ptr<RendererBackend>` 持有 active backend，verification 断言 owner key 为 `engine-renderer-subsystem` 且 ownership 为 `engine-owned`。
- Renderer backend cleanup verification 已接入：verification 现在检查 runtime cleanup 阶段 backend 已 detached，backend key / owner / registry metadata 已清空，attach/detach count 已闭合。
- Renderer backend contract verification naming neutralization 已接入：verification 现在并行输出并断言 `Runtime renderer backend contract stats` / cleanup stats，保留旧 `Runtime renderer subsystem ...` 输出兼容已有脚本视角，同时把 backend key、ready state、registry、frame pass、no-op backend 与 cleanup 状态表述为通用 renderer backend contract，而不是 PBR 专属路径。
- Renderer backend contract header extraction 已接入：新增 `engine/RendererBackend.h`，把 `RendererBackend`、`RendererFrameIntent`、`RendererFrameResult` 和 `RendererBackendAttachmentDesc` 从 `RendererSubsystem.h` 中拆出；application runtime backend 与 factory 现在依赖该窄 contract header，而不是直接包含 subsystem。
- Renderer backend registry metadata contract extraction 已接入：`RendererBackendRegistration` 现在定义在 `engine/RendererBackend.h`，`RuntimeRendererBackendFactory::registeredBackends()` 返回 engine-level registration entry；runtime factory 仍负责创建具体 application backend。
- Renderer backend registry helper extraction 已接入：新增 `engine/RendererBackendRegistry.h/.cpp`，集中 registry query、default backend key 选择和 attachment desc 组装；runtime factory 只保留 runtime backend 列表和具体 backend 创建。
- Renderer backend registry selection policy extraction 已接入：`RendererBackendSelection` 与 `RendererBackendRegistry::resolveBackendSelection(...)` 集中 requested/default/selected/registered 语义；runtime factory 只按 selected key 创建具体 application backend。
- Runtime renderer backend catalog extraction 已接入：新增 `RuntimeRendererBackendCatalog`，集中 runtime backend key、registry metadata、selection entrypoint 和 attachment metadata；`RuntimeRendererBackendFactory` 收敛为只按 `RendererBackendSelection` 创建具体 backend object。
- Runtime Application Config Header extraction 已接入：`RuntimeApplicationShellConfig` 已迁入 `RuntimeApplicationConfig.h`，config/content policy、startup/frame/shutdown lifecycle 和 verification args 不再为了 config 包含完整 Shell header。
- Runtime Application Callback Binder extraction 已接入：新增 `RuntimeApplicationCallbackBinder`，集中 bootstrapper callbacks 到 startup/frame/shutdown lifecycle 的绑定；`RuntimeApplicationShell` 删除私有 lifecycle wrapper，只保留 state/config 与 `makeCallbacks()`。
- Runtime Application Runner Boundary extraction 已接入：新增 `RuntimeApplicationRunner`，集中 `RuntimeApplicationShell` 构造、callback 获取和 `RuntimeBootstrapper::run(...)` 调用；`main.cpp` 不再直接依赖 Shell 或 Bootstrapper。
- Runtime Application Entry Boundary extraction 已接入：新增 `RuntimeApplicationEntry`，集中 logger setup、verification args parsing 和 runner 调用；`PointLightShadow::MAX_POINT_LIGHTS` 静态定义已迁回 light module，`main.cpp` 只保留 entry 委托。
- Runtime Verification Args Neutral Alias extraction 已接入第一片：新增 `RuntimeVerificationArgs.h` 作为 entry-facing neutral public header，`RuntimeApplicationEntry` 不再直接包含 `RuntimePBRVerificationArgs.h`；旧 PBR args header 保留为兼容 wrapper，`.cpp` 实现暂不搬迁。
- Runtime Verification Args Implementation extraction 已接入：`makeShellConfigFromArguments(...)` 实现已迁入 `RuntimeVerificationArgs.cpp`，旧 `RuntimePBRVerificationArgs.cpp` 只保留兼容 stub，内部 descriptor/table 命名已从 PBR-specific 收敛为 runtime verification 语义。
- Runtime Verification Config Field Neutralization 已接入：新增 `RuntimeVerificationConfig` neutral alias，`RuntimeApplicationShellConfig` 字段从 `pbrVerification` 改为 `verification`，application config/content/frame/shutdown/verification lifecycle 与 args parser 均改为消费 `config.verification`。
- Runtime Verification Config Data Model Split 已接入：`RuntimeVerificationConfig` 不再是 `RuntimePBRVerificationConfig` alias，generic lifecycle/capture 字段留在 runtime verification 顶层，PBR probe、Engine World probe 和 renderer timing probe 分别进入 `pbr`、`engineWorld`、`renderer` 子配置。
- Runtime Verification Report extraction 已接入：新增 `RuntimeVerificationReport`，把 Engine lifecycle snapshot、subsystem health、renderer backend contract 和 cleanup report 从 `RuntimePBRVerification` 迁出；PBR 文件只保留 PBR renderer stats report。
- Runtime Engine World Verification extraction 已接入：新增 `RuntimeEngineWorldVerification`，把 editor-create probe、transform snapshot、scene package round-trip、negative package probes 和 package resolver fixture 从 `RuntimePBRVerification` 迁出；PBR 文件保留 PBR scene/import/renderer stats。
- Runtime Engine World Prepared Scene Stats Neutralization 已接入：`PBR verification scene stats` 不再输出 `engineWorldProbeMeshes`、`engineWorldMinimalMeshes` 或 `runtimeWorldActors`；这些 counters 现在由 `Engine world prepared scene stats` 中性行输出并由 verification 脚本断言。
- Runtime Imported Asset Verification extraction 已接入：新增 `RuntimeImportedAssetVerification`，把 imported asset 的 Engine World import、AssetRegistry stats 和 scene package manifest round-trip 从 `RuntimePBRVerification` 迁出，同时保留现有 `--verify-pbr-import` 输出契约。
- Runtime Verification Capture extraction 已接入：新增 `RuntimeVerificationCapture`，把 default framebuffer readback、PPM 写盘和 capture 日志从 `RuntimePBRVerification` 迁出，verification lifecycle 不再通过 PBR 类执行 capture。
- Runtime PBR Renderer Stats Verification extraction 已接入：新增 `RuntimePBRRendererStatsVerification`，把 capture 帧的 `PBR verification renderer stats` 输出从 `RuntimePBRVerification` 迁出，同时保持现有 renderer stats 输出契约。
- Runtime PBR Profile Verification extraction 已接入：新增 `RuntimePBRProfileVerification`，把 PBR startup profile、light/camera rig、frame pipeline profile 和 renderer pass profile 写入从 `RuntimePBRVerification` 迁出。
- Runtime PBR Scene Probe Verification extraction 已接入：新增 `RuntimePBRSceneProbeVerification`，把 transparent fallback、deferred emissive、material IBL、alpha mask、texture set 和 showcase spheres 的 PBR scene probe construction 从 `RuntimePBRVerification` 迁出。
- Runtime PBR Prepared Scene Stats Verification extraction 已接入：新增 `RuntimePBRPreparedSceneStatsVerification`，把 `PBR verification scene stats` 从旧 `RuntimePBRVerification` class 中迁出；旧 `.cpp` 已从工程移除。
- Runtime PBR Verification Config Header Rename 已接入：新增 `RuntimePBRVerificationConfig.h` 承载 `RuntimePBRVerificationConfig`，`RuntimeVerificationConfig.h` 改为包含明确命名的 config header；旧 `RuntimePBRVerification.h` 已从 live code 与 VS 工程注册中移除。
- Runtime PBR Verification Config Pass/Probe/Deferred Split 已接入：`RuntimePBRVerificationConfig` 现在聚合 `passes`、`probes`、`deferred` 三个子配置，args/profile/probe/import verification 不再依赖单个 flat PBR config 字段列表。
- Runtime PBR Pass Profile Verification extraction 已接入：新增 `RuntimePBRPassProfileVerification`，把 renderer pass profile 写入从 `RuntimePBRProfileVerification` 中拆出；prepared-scene lifecycle 可直接刷新 renderer pass profile。
- Runtime PBR Profile Line Verification extraction 已接入：新增 `RuntimePBRProfileLineVerification`，把 `PBR verification profile applied` 输出行从 startup profile 写入中拆出，profile module 不再直接依赖 logger/stdout。
- Runtime PBR Preview Profile Verification extraction 已接入：新增 `RuntimePBRPreviewProfileVerification`，把 PBR preview grid policy 从 startup profile 写入中拆出，保持默认 grid、showcase override 和 minimal-scene disable 行为不变。
- Runtime PBR Light Camera Rig Verification extraction 已接入：新增 `RuntimePBRLightCameraRigVerification`，把 PBR verification 默认、minimal-scene、tiled-light、showcase-camera 和 pressure-light rig policy 从 startup profile composition 中拆出。
- Runtime PBR Startup Profile Verification extraction 已接入：新增 `RuntimePBRStartupProfileVerification`，把 environment、post-process 和 runtime frame pipeline startup defaults 从 `RuntimePBRProfileVerification` 中拆出；`RuntimePBRProfileVerification` 当前只保留 profile application 编排。
- Engine World cleanup verification 已接入：verification 现在检查 runtime cleanup 后 `Engine::shutdown()` 已完成，active World 已 reset，runtime context 中 Engine / World / AssetSubsystem / RendererSubsystem 非拥有指针均已清空。
- Engine Subsystem cleanup verification 已接入：verification 现在检查 `Engine::shutdown()` 后 AssetSubsystem registry/tick 已 reset，RendererSubsystem 不再持有 renderer/executor/backend，且 post-shutdown subsystem 状态仍可通过 Engine-owned 对象只读验证。
- Runtime Engine Lifecycle extraction 已接入：`RuntimeApplicationShell` 不再直接持有 `mAssetSubsystem` / `mRendererSubsystem`，Engine / subsystem / renderer backend lifecycle 编排已迁入 `RuntimeEngineLifecycle`。
- Runtime Verification Lifecycle extraction 已接入：`RuntimeApplicationShell` 不再直接编排 `RuntimePBRVerification::*`，verification mode 的 profile、scene report、capture、cleanup report 和 max-frame stop 条件已迁入 `RuntimeVerificationLifecycle`。
- Runtime Content Lifecycle extraction 已接入：`RuntimeApplicationShell` 不再直接编排 camera/profile/scene prepare/backend attach/prepared scene report，startup content composition 已迁入 `RuntimeContentLifecycle`。
- Runtime Content Lifecycle Config Header extraction 已接入：新增 `RuntimeCameraConfig.h`、`RuntimeScenePrepareConfig.h` 与 `RuntimeContentLifecycleConfig.h`，让 `RuntimeContentLifecycle.h` 不再暴露 camera lifecycle、scene preparer、engine lifecycle、verification lifecycle 或 legacy experiment implementation headers。
- Runtime Content Renderer Backend Lifecycle extraction 已接入：新增 `RuntimeContentRendererBackendLifecycle`，把 scene prepare 后的 renderer fail-fast gate 与 Engine-owned renderer backend attachment 从 generic content composition 中拆出。
- Runtime Content Verification Lifecycle extraction 已接入：新增 `RuntimeContentVerificationLifecycle`，把 runtime profile load、verification startup profile 和 prepared-scene report 从 generic content composition 中拆出。
- Runtime Content Scene Lifecycle extraction 已接入：新增 `RuntimeContentSceneLifecycle`，把 scene preparation stage 从 generic content composition 中拆出。
- Runtime Content Camera Lifecycle extraction 已接入：新增 `RuntimeContentCameraLifecycle`，把 startup camera initialization stage 从 generic content composition 中拆出。
- Runtime Legacy Experiment Lifecycle extraction 已接入：新增 `RuntimeLegacyExperimentLifecycle`，把 legacy experiment context construction、startup enable hooks 和 per-frame update 从 `RuntimeScenePreparer` 中拆出；`RuntimeFrameRunner` 不再为了 legacy update 依赖 scene preparer。
- Scene Setup Pipeline Config Header extraction 已接入：新增 `SceneSetupPipelineConfig.h`，让 `RuntimeScenePrepareConfig.h` 只依赖轻量 pipeline config DTO，不再 public include 完整 `SceneSetupPipeline.h`。
- Runtime Scene Setup Report extraction 已接入：新增 `RuntimeSceneSetupReport`，把 scene setup result stdout/logger 输出和 renderer prepared 日志从 `RuntimeScenePreparer` 中拆出；`RuntimeScenePreparer` 不再直接依赖 logger/stdout 或 scene setup stats formatter。
- Runtime Scene Setup Context Factory extraction 已接入：新增 `RuntimeSceneSetupContextFactory`，把 `AppRuntimeContext` 到 `GL_SCENE::SetupContext` 的字段展开从 `RuntimeScenePreparer` 中拆出；`RuntimeScenePreparer` 不再公开 `makeSceneSetupContext(...)`。
- Runtime Scene Setup Pipeline Lifecycle extraction 已接入：新增 `RuntimeSceneSetupPipelineLifecycle`，把 setup context factory、`GL_SCENE::prepareScene(...)` 和 prepared-scene setup report 从 `RuntimeScenePreparer` 中拆出。
- Runtime Scene Preparer removal 已接入：删除无状态 `RuntimeScenePreparer.h/.cpp` wrapper，`RuntimeContentSceneLifecycle` 直接拥有 scene preparation sequence。
- Runtime Application Content Startup Lifecycle extraction 已接入：新增 `RuntimeApplicationContentStartupLifecycle`，把 startup lifecycle 中 content config policy 与 `RuntimeContentLifecycle::prepare(...)` 桥接拆出。
- Runtime Application Editor Startup Lifecycle extraction 已接入：新增 `RuntimeApplicationEditorStartupLifecycle`，把 startup lifecycle 中 editor config policy 与 `RuntimeEditorLifecycle::initialize(...)` 桥接拆出。
- Runtime Application Frame Startup Lifecycle extraction 已接入：新增 `RuntimeApplicationFrameStartupLifecycle`，把 startup lifecycle 中 `RuntimeFrameLifecycle::reset(...)` 桥接拆出。
- Runtime Application Engine Startup Lifecycle extraction 已接入：新增 `RuntimeApplicationEngineStartupLifecycle`，把 startup lifecycle 中 Engine desc mapping 与 `RuntimeEngineLifecycle::initializeEngine(...)` 桥接拆出。
- Runtime Application Window Startup Lifecycle extraction 已接入：新增 `RuntimeApplicationWindowStartupLifecycle`，把 startup lifecycle 中 window setup prompt、window initialization 和 window snapshot 桥接拆出。
- Runtime Application Graphics Startup Lifecycle extraction 已接入：新增 `RuntimeApplicationGraphicsStartupLifecycle`，把 startup lifecycle 中 graphics config mapping 与 `RuntimeGraphicsLifecycle::initializeAfterWindow(...)` 桥接拆出。
- Runtime Application Frame Editor Callback Bridge extraction 已接入：新增 `RuntimeApplicationFrameEditorCallbackBridge`，把 frame lifecycle 中 editor callback config mapping 与 `RuntimeEditorLifecycle::makeFrameCallbacks(...)` 桥接拆出。
- Runtime Application Frame Continue/Run Bridge extraction 已接入：新增 `RuntimeApplicationFrameContinueBridge` 与 `RuntimeApplicationFrameRunBridge`，把 frame lifecycle 中 continue config mapping、window snapshot 和 frame execution 参数展开桥接拆出。
- Runtime Application Shutdown Cleanup/Destroy Bridge extraction 已接入：新增 `RuntimeApplicationShutdownCleanupBridge` 与 `RuntimeApplicationShutdownDestroyBridge`，把 shutdown lifecycle 中 cleanup sequence 和 window destroy 细节桥接拆出。
- Runtime Application Shutdown Verification Bridge extraction 已接入：新增 `RuntimeApplicationShutdownVerificationBridge`，把 shutdown cleanup 中 renderer subsystem cleanup report 与 Engine cleanup report 从 cleanup sequence bridge 中拆出。
- Runtime Application Shutdown Engine Bridge extraction 已接入：新增 `RuntimeApplicationShutdownEngineBridge`，把 shutdown cleanup 中 begin cleanup、camera cleanup、runtime context detach 和 Engine shutdown 从 cleanup sequence bridge 中拆出；早期 application-level cleanup refs DTO 已在后续 canonicalization 中由 `RuntimeEngineLifecycleCleanupRefs` 取代。
- Runtime Engine Lifecycle Types Header extraction 已接入：最初新增 `RuntimeEngineLifecycleTypes.h`，把 `RuntimeEngineLifecycleState` 与 `RuntimeEngineLifecycleCleanupRefs` 从 `RuntimeEngineLifecycle.h` 中拆出；当前已进一步被 `RuntimeEngineLifecycleState.h` 与 `RuntimeEngineLifecycleCleanupRefs.h` 两个窄头取代。
- Runtime Application State Forward Boundary 已接入：`RuntimeApplicationShell.h` 通过 `std::unique_ptr<RuntimeApplicationState>` 隐藏完整 state 类型，application startup/frame/shutdown bridge public headers 改为前置声明 state/config，完整依赖局部化到 `.cpp`。
- Runtime Profile State extraction 已接入：新增 `RuntimeProfileState.h`，把 frame pipeline、post-process、environment、PBR preview/light/camera profile 与 profile paths 从 `AppRuntimeContext` 中聚合为 `context.profiles` 子边界。
- Runtime Render Resource State extraction 已接入：新增 `RuntimeRenderResourceState.h`，把 renderer、screen/world scenes、frame render targets、bloom、runtime meshes/materials、post-process pass 与 clear color 从 `AppRuntimeContext` 中聚合为 `context.renderResources` 子边界。
- Runtime Camera Light State extraction 已接入：新增 `RuntimeCameraLightState.h`，把 camera、camera control、ambient/directional/spot/point light state 从 `AppRuntimeContext` 中聚合为 `context.cameraLights` 子边界。
- Runtime Engine Attachment State extraction 已接入：新增 `RuntimeEngineAttachmentState.h`，把 Engine、World、AssetSubsystem、RendererSubsystem 与 engine-world editable flag 从 `AppRuntimeContext` 中聚合为 `context.engineAttachments` 子边界。
- Runtime Renderer Backend Attachment Lifecycle extraction 已接入：新增 `RuntimeRendererBackendAttachmentLifecycle`，把 renderer backend selection、factory create、attachment desc 组装和 `RendererSubsystem::setRendererBackend(...)` 从 `RuntimeEngineLifecycle.cpp` 中拆出。
- RendererSubsystem Frame Bridge Stats Header extraction 已接入：新增 `RendererSubsystemFrameBridgeStats.h`，把 frame bridge stats DTO 字段列表从 `RendererSubsystem.h` 中拆出，subsystem header 不再直接承载 `<string>` stats 依赖。
- RendererSubsystem Frame Bridge State extraction 已接入：新增 `RendererSubsystemFrameBridgeState`，集中 frame bridge stats 写入策略，`RendererSubsystem` 不再直接写 stats 字段。
- RendererSubsystem Backend Slot extraction 已接入：新增 `RendererSubsystemBackendSlot`，把 backend pointer storage、attachment metadata normalization、backend ready 判断和 attach/detach change detection 从 `RendererSubsystem` 中拆出。
- RendererSubsystem Backend Slot Snapshot extraction 已接入：新增 `RendererSubsystemBackendSlotSnapshot`，让 frame bridge state 通过 backend slot snapshot 刷新 backend stats，不再直接探测 raw backend。
- RendererSubsystem Frame Execution Bridge extraction 已接入：新增 `RendererSubsystemFrameExecutionBridge`，把 backend frame execution / default frame result generation 从 `RendererSubsystem` 中拆出，subsystem 仍保留 lifecycle 与 stats counter coordination。
- RendererSubsystem Implementation State Header Boundary Cleanup 已接入：`RendererSubsystem.h` 用 private owning pointers 隐藏 backend slot、frame execution bridge 和 frame bridge state 实现成员，完整实现头依赖下沉到 `RendererSubsystem.cpp`；需要读取 stats 或析构 backend 的调用点改为显式 include 对应完整类型头。
- RendererSubsystem Renderer Backend API Naming Cleanup 已接入：live application code 改用 `setRendererBackend(...)` / `hasRendererBackend()` / `clearRendererBackend()`；verification 新增 `rendererBackendAttached` / `rendererBackendFrameCalls` 字段并保留旧 `frameExecutor*` 兼容字段。
- RendererSubsystem Renderer Backend Public Compatibility API Removal 已接入：删除旧 `RendererFrameExecutor` / `RendererSubsystemFrameIntent` / `RendererSubsystemFrameResult` aliases 和 `setFrameExecutor(...)` / `hasFrameExecutor()` public wrappers；旧 `frameExecutor*` 仅作为 verification/log compatibility 字段保留。
- RendererSubsystem Frame Executor Stats Internal Compatibility Removal 已接入：Engine 内部 stats 不再保存 `frameExecutorAttached` / `frameExecutorCallCount`，旧 `frameExecutor*` verification/log 输出由 `rendererBackend*` stats 派生。
- RendererSubsystem Frame Executor Verification Output Removal 已接入：`RuntimeVerificationReport` 与 `verify_pbr.ps1` 不再输出、解析或断言旧 `frameExecutor*` 字段，renderer backend contract 只保留 `rendererBackend*` verification 字段。
- Runtime Renderer Backend Verification Report Formatter extraction 已接入：新增 `RuntimeRendererBackendVerificationReport`，把四类 runtime renderer backend verification 行格式化从 `RuntimeVerificationReport` 中拆出，保持 stdout/logger 输出所有权和 verification parser contract 不变。
- Runtime Engine Verification Report Formatter extraction 已接入：新增 `RuntimeEngineVerificationReport`，把 Engine lifecycle snapshot、subsystem summary、tick health、Engine World cleanup 和 Engine subsystem cleanup 行格式化从 `RuntimeVerificationReport` 中拆出，保持 stdout/logger 输出所有权和 verification parser contract 不变。
- Runtime Verification Frame Capture Lifecycle extraction 已接入：新增 `RuntimeVerificationFrameCaptureLifecycle`，把 framebuffer capture、runtime Engine/renderer report 和 PBR renderer stats report 编排从 `RuntimeVerificationLifecycle` 中拆出，保持 public API、capture gate 和 verification 输出合同不变。
- Runtime Verification Prepared Scene Lifecycle extraction 已接入：新增 `RuntimeVerificationPreparedSceneLifecycle`，把 Engine World probe、PBR scene probe、imported asset probe、renderer pass profile 和 prepared-scene stats report 编排从 `RuntimeVerificationLifecycle` 中拆出，保持 public API、输出顺序和 verification parser contract 不变。
- Runtime Verification Cleanup Lifecycle extraction 已接入：新增 `RuntimeVerificationCleanupLifecycle`，把 renderer subsystem cleanup、Engine World cleanup 和 Engine subsystem cleanup report 编排从 `RuntimeVerificationLifecycle` 中拆出，保持 public API、cleanup ordering 和 verification parser contract 不变。
- Runtime Verification Startup Profile Lifecycle extraction 已接入：新增 `RuntimeVerificationStartupProfileLifecycle`，把 startup profile gate 与 PBR profile application 从 `RuntimeVerificationLifecycle` 中拆出，保持 public API、profile applied 输出和 verification parser contract 不变。
- Runtime Verification Stop Policy extraction 已接入：新增 `RuntimeVerificationStopPolicy`，把 verification max-frame stop condition 从 `RuntimeVerificationLifecycle` 中拆出，保持 public API、frame loop 和 verification max-frame 语义不变。
- Runtime Verification Lifecycle Header Forward Boundary 已接入：`RuntimeVerificationLifecycle.h` 不再传递 include `AppRuntimeContext.h` 或 `RuntimeVerificationConfig.h`，只保留 facade API 所需的 forward declarations；需要完整 config 的 `RuntimeFrameLifecycle.h` 改为显式 include。
- Runtime Frame Callbacks Header extraction 已接入：新增 `RuntimeFrameCallbacks.h`，让 frame lifecycle、frame runner 与 editor callback bridge 共用轻量 callback DTO，降低 `RuntimeFrameLifecycle.h` 对 runner/context/legacy experiment runner 的传递依赖。
- Runtime Frame Callback Default Argument Header Boundary Cleanup 已接入：`RuntimeFrameRunner.h` 与 `RuntimeFrameLifecycle.h` 用无 callback overload 替代 `RuntimeFrameCallbacks` 默认参数，public headers 只 forward declare callback DTO；完整 callback include 局部化到 runner/lifecycle implementation 和实际构造 editor frame callbacks 的 frame run bridge。
- Runtime Frame Lifecycle Types Header extraction 已被后续窄头拆分取代：frame lifecycle config/state DTO 已从 `RuntimeFrameLifecycle.h` 中拆出，facade header 只保留行为入口和 forward declaration；当前 canonical 入口是 `RuntimeFrameLifecycleConfig.h` 与 `RuntimeFrameLifecycleState.h`。
- Runtime Application Frame Editor Callback Bridge Header Boundary 已接入：`RuntimeApplicationFrameEditorCallbackBridge.h` 不再 include `RuntimeFrameCallbacks.h`，只 forward declare callback DTO，完整依赖局部化到 `.cpp`。
- Runtime Frame Runner Types Header extraction 已接入：新增 `RuntimeFrameRunnerTypes.h`，把 `RuntimeFrameConfig` 从 `RuntimeFrameRunner.h` 中拆出，runner facade header 只保留 run entry、callback DTO 和 config forward declaration。
- Runtime Application Frame Bridge Implementation Include Cleanup 已接入：frame continue/run bridge headers 已是 forward boundary，`RuntimeApplicationFrameLifecycle.cpp`、`RuntimeApplicationFrameContinueBridge.cpp` 与 `RuntimeApplicationFrameRunBridge.cpp` 移除冗余完整 config/state include。
- Runtime Application Shutdown Bridge Implementation Include Cleanup 已接入：shutdown lifecycle facade `.cpp` 与 cleanup bridge `.cpp` 移除冗余完整 config/state include，verification bridge 保留真正读取 `config.verification` 所需 include。
- Runtime Application Startup Bridge Include Surface Cleanup 已接入：startup facade/content/editor/engine implementation 移除冗余完整 config/state include，graphics startup public header 改为 forward declare shell config。
- Runtime Application Shell Config Header Boundary Cleanup 已接入：`RuntimeApplicationShell.h` 不再 include 完整 `RuntimeApplicationConfig.h`，shell config 改由 private owning pointer 持有；完整 config 依赖局部化到 shell implementation 和 runner composition root。
- Runtime Application Config Policy Header Include Surface Cleanup 已接入：`RuntimeApplicationConfigPolicy.h` 改为 forward declaration boundary，完整 config/lifecycle/EngineContext 依赖局部化到 `.cpp` 与需要完整 `EngineDesc` 的调用点。
- Runtime Content Config Policy Header Include Surface Cleanup 已接入：`RuntimeContentConfigPolicy.h` 改为 forward declaration boundary，完整 shell/content config 依赖局部化到 `.cpp` 与显式消费返回临时对象的 content startup 调用点。
- Runtime Content Lifecycle Header Config Forward Boundary Cleanup 已接入：`RuntimeContentLifecycle.h` 改为 forward declare `RuntimeContentLifecycleConfig`，完整 config DTO 依赖局部化到 lifecycle implementation 与 content startup 调用点。
- Runtime Content Camera/Scene Lifecycle Header Config Forward Boundary Cleanup 已接入：`RuntimeContentCameraLifecycle.h` 与 `RuntimeContentSceneLifecycle.h` 改为 forward declare 对应 config DTO，完整 DTO 依赖局部化到各自 implementation。
- Runtime Application Shutdown Cleanup Refs Canonicalization 已接入：application shutdown bridge 不再定义重复的 cleanup refs DTO，直接复用 `RuntimeEngineLifecycleCleanupRefs` 作为 shutdown cleanup / verification report 的 canonical refs。
- Runtime Application Shutdown Verification Config Boundary Cleanup 已接入：shutdown verification bridge 改为接收 `RuntimeVerificationConfig`，不再为了 cleanup report include 完整 `RuntimeApplicationConfig.h`。
- Engine Public Header Context Ownership Boundary Cleanup 已接入：`Engine.h` 不再 public include `EngineContext.h` / `World.h`，完整 context/world 依赖集中到 `Engine.cpp`，`EngineContext` 改由 Engine 通过 `std::unique_ptr` out-of-line 构造。
- Engine AddSubsystem Context Helper Boundary Cleanup 已接入：`Engine::addSubsystem(...)` public template 不再直接解引用 `mContext`，initialized-subsystem context handoff 下沉到 `Engine.cpp` 私有 helper。
- Engine World Persistent Level Header Boundary Cleanup 已接入：`World.h` 不再 include 完整 `Level.h`，persistent level 通过 forward declaration + out-of-line destructor 隐藏；实际构造/遍历 Level 的实现文件显式 include `Level.h`。
- Engine Actor Root SceneComponent Header Boundary Cleanup 已接入：`Actor.h` 不再 include 完整 `SceneComponent.h`，root component pointer API 改由 forward declaration 暴露；`Actor.cpp` 显式 include `SceneComponent.h` 以支持 register/dynamic_cast 逻辑。
- Engine Level Actor Header Boundary Cleanup 已接入：`Level.h` 不再 include 完整 `Actor.h`，actor owner 列表通过 forward declaration + out-of-line destructor 隐藏；实际遍历/生命周期调用 actor 的 implementation 显式 include `Actor.h`，`spawnActor<T>` 调用点继续由具体 actor 类型 include 保障。
- Engine Legacy Scene Transform Header Boundary Cleanup 已接入：`LegacySceneWorldBuilder.h` 与 `WorldLegacySceneExporter.h` 不再 include 完整 `Transform.h`，Transform 只通过 forward declaration 暴露；实际读取/写入 transform 字段的 import/export implementation 显式 include `Transform.h`。
- Engine ScenePackage Load Result World Owner Boundary Cleanup 已接入：`ScenePackageLoadResult` 的 `std::unique_ptr<World>` 特殊成员改为 out-of-line default，完整 `World.h` 依赖保持在 `ScenePackage.cpp`，load result 继续保持 move-only 返回语义。
- Renderer Backend Contract Frame DTO Header Boundary Cleanup 已接入：`RendererBackend.h` 不再 include 完整 `RendererBackendFrameTypes.h`，backend contract 只 forward declare `RendererFrameIntent` / `RendererFrameResult`；实际读取 frame intent 或构造 frame result 的 runtime backend implementation 显式 include DTO 头。
- Runtime Frame Pipeline Context Header Boundary Cleanup 已接入：`RuntimeFramePipeline.h` 与 `RuntimeFramePasses.h` 不再 include 完整 `AppRuntimeContext.h`，frame pipeline/pass public headers 只保留 runtime context/config forward declarations；实际读取 context/config 字段的 implementation 显式 include 完整头。
- Runtime Frame Pass Registry Key String View Boundary Cleanup 已接入：`RuntimeFramePassRegistry.h` 的 pass key lookup 改为 `std::string_view`，registry public header 不再为了只读 key 查询 include `<string>`；trim/token 字符串处理保留在 implementation。
- Engine Lifecycle Snapshot Header Boundary Cleanup 已接入：`Engine.h` 不再 include 完整 `EngineLifecycleSnapshot.h`，只 forward declare `EngineLifecycleSnapshot`；实际构造或读取快照字段的 `Engine.cpp`、Engine diagnostics panel 和 runtime verification report 显式 include 完整快照头。
- Frame Render Targets Framebuffer Header Boundary Cleanup 已接入：`FrameRenderTargets.h` 不再 include 完整 `framebuffer/framebuffer.h`，只 forward declare `Framebuffer` / `Texture`；实际 FBO 创建、FBO id 查询和 attachment 访问集中到 `FrameRenderTargets.cpp`。
- PostProcess Pass Header Boundary Cleanup 已接入：`PostProcessPass.h` 不再 include 完整 framebuffer/mesh/shader/settings headers，只 forward declare 引用参数类型；post-process resolve/composite/bloom 执行依赖集中到 `PostProcessPass.cpp`。
- Bloom Header Framebuffer Boundary Cleanup 已接入：`Bloom.h` 不再 include 完整 core/framebuffer/geometry/shader headers，只 forward declare `Framebuffer` / `Texture` / `Shader` / `Geometry`；Bloom FBO 创建、texture binding 和 shader/quad 操作集中到 `Bloom.cpp`。
- Environment Texture Header Boundary Cleanup 已接入：`EnvironmentRenderTargets.h` 与 `EnvironmentProfile.h` 不再 include 完整 `framework/texture.h`，只 forward declare `Texture`；环境贴图创建、HDR/procedural texture 创建、IBL debug/precompute 和 PBR IBL/deferred lighting 中实际解引用 texture 的 implementation 显式 include 完整 texture 头。
- IBL Precompute Pass Header Boundary Cleanup 已接入：`IBLPrecomputePass.h` 不再 include 完整 environment targets、texture、mesh、shader library headers，也不再通过 private helper 暴露 `glm::mat4`；capture projection/view helper 和完整 IBL precompute 执行依赖集中到 `IBLPrecomputePass.cpp`。
- Light Resource Binder Header Boundary Cleanup 已接入：`LightResourceBinder.h` 不再 include 完整 `framework/shader.h` 或 light implementation headers，只 forward declare shader/light 参数类型；实际 uniform 写入和 light 字段读取依赖集中到 `LightResourceBinder.cpp`。
- Depth Prepass Binder Header Boundary Cleanup 已接入：`DepthPrepassBinder.h` 不再 include 完整 `framework/shader.h`、`mesh/mesh.h` 或 `MaterialBindingContext.h`，只 forward declare 参数类型；实际 depth frame/object uniform 绑定依赖集中到 `DepthPrepassBinder.cpp`。
- Material Binder Header Boundary Cleanup 已接入：`MaterialBinder.h` 不再 include 完整 `framework/shader.h`、`materials/material.h`、`mesh/mesh.h` 或 `MaterialBindingContext.h`，只 forward declare 参数类型；实际材质分发、texture binding、shader uniform 和 mesh 访问依赖集中到 `MaterialBinder.cpp`。
- PBR Material Binder Header Boundary Cleanup 已接入：`PBRMaterialBinder.h` 不再 include 完整 `framework/shader.h`、`PBRMaterial.h`、`mesh/mesh.h` 或 `MaterialBindingContext.h`，只 forward declare 参数类型；实际 PBR object/light/shadow/surface/IBL binder 编排依赖集中到 `PBRMaterialBinder.cpp`。
- PBR Object Uniform Binder Header Boundary Cleanup 已接入：`PBRObjectUniformBinder.h` 不再 include 完整 `framework/shader.h`、`PBRMaterial.h`、`mesh/mesh.h` 或 `MaterialBindingContext.h`，只 forward declare 参数类型；实际 model/view/projection/normal matrix、camera position、opacity/time uniform 写入依赖集中到 `PBRObjectUniformBinder.cpp`。
- PBR Shadow Resource Binder Header Boundary Cleanup 已接入：`PBRShadowResourceBinder.h` 不再 include 完整 `framework/shader.h` 或 `MaterialBindingContext.h`，只 forward declare 参数类型；实际 CSM shadow、PBR shadow atlas、point shadow atlas、camera 和 shader uniform 依赖集中到 `PBRShadowResourceBinder.cpp`。
- PBR Surface Resource Binder Header Boundary Cleanup 已接入：`PBRSurfaceResourceBinder.h` 不再 include 完整 `framework/shader.h` 或 `PBRMaterial.h`，只 forward declare 参数类型；实际 surface uniform、texture slot、texture binding 和 shader/material 依赖集中到 `PBRSurfaceResourceBinder.cpp`。
- PBR IBL Resource Binder Header Boundary Cleanup 已接入：`PBRIBLResourceBinder.h` 不再 include 完整 `framework/shader.h` 或 `PBRMaterial.h`，只 forward declare shader、PBR material 和 environment targets 参数类型；实际 IBL readiness 判断、IBL float slot、environment target 和 texture binding 依赖集中到 `PBRIBLResourceBinder.cpp`。
- Shadow Resource Binder Header Boundary Cleanup 已接入：`ShadowResourceBinder.h` 不再 include 完整 `camera/camera.h`、`framework/shader.h`、`directionalLight.h` 或 `pointLight.h`，只 forward declare 全局 `Camera` 以及 shader/light 参数类型；实际 CSM、point shadow、fallback directional shadow、shader uniform 和 light/camera 字段读取依赖集中到 `ShadowResourceBinder.cpp`。
- PBR Alpha Shadow Binder Header Boundary Cleanup 已接入：`PBRAlphaShadowBinder.h` 不再 include 完整 `framework/shader.h` 或 `mesh/mesh.h`，只 forward declare shader/mesh 参数类型并显式 include glm 类型头；实际 alpha-masked PBR mesh 判断、shader uniform、mesh/material/texture 依赖集中到 `PBRAlphaShadowBinder.cpp`。
- Shadow Render Pass Header Boundary Cleanup 已接入：`DirectionalShadowRenderPass.h` 与 `PointShadowRenderPass.h` 不再 include 完整 camera/light/mesh/shader-library headers，只 forward declare 参数类型并保留轻量 stats 头；实际 shadow framebuffer、camera/light 字段、mesh draw、shader uniform 和 alpha-shadow 分支依赖集中到各自 `.cpp`。
- Draw Helper Debug Quad Header Boundary Cleanup 已接入：`MeshDraw.h`、`ShadowMeshDraw.h` 和 IBL/GBuffer/tiled/clustered debug quad pass headers 不再 include 完整 `mesh/mesh.h` 或 `materials/material.h`，只 forward declare mesh 参数/成员类型；实际 mesh draw、screen quad 构造和 material type 判断依赖集中到对应 `.cpp`。
- PBR Draw Pass Header Boundary Cleanup 已接入：`PBRDepthPrepass.h`、`PBRGBufferPass.h` 与 `PBRSceneRenderPass.h` 不再 include 完整 mesh、material binding context 或 shader library headers，只 forward declare 参数类型；实际 PBR material 判断、shader uniform、G-buffer target 和 mesh draw 依赖集中到各自 `.cpp`。
- Scene Render Pass Header Boundary Cleanup 已接入：`SceneRenderPass.h` 不再 include 完整 material、mesh、material binding context、shader 或 shader library headers，只 forward declare 参数类型；实际 legacy material 选择、render state、shader binding 和 mesh draw 依赖集中到 `SceneRenderPass.cpp`。
- PBR Shadow Atlas Render Pass Header Boundary Cleanup 已接入：`PBRShadowAtlasRenderPass.h` 不再 include 完整 camera、directional/point light、mesh 或 shader library headers，只保留 atlas stats/target 类型头和参数前置声明；实际 CSM cascade、point shadow cubemap face、alpha-mask shadow shader、mesh draw 和 shader uniform 依赖集中到 `PBRShadowAtlasRenderPass.cpp`。
- PBR Deferred Lighting Grid Header Boundary Cleanup 已接入：`PBRDeferredLightingPass.h`、`PBRDeferredLightBuffer.h`、`PBRDeferredTiledLightGrid.h` 与 `PBRDeferredClusteredLightGrid.h` 不再 include 完整 material binding context、mesh 或 GL core headers，只保留必要的 light culling config/stats/value-member 类型与 `glm::ivec4` 轻量头；实际 context 字段读取、light packing、CPU tiled/clustered grid 构建、GPU clustered dispatch、lighting quad mesh 和 GL buffer 操作依赖集中到对应 `.cpp`。
- Renderer Infrastructure and Runtime Input Header Boundary Cleanup 已接入：`RenderQueue.h`、`ShadowRenderer.h`、`ShaderLibrary.h`、`PBRShadowAtlasRenderTargets.h` 与 `RuntimeInputController.h` 不再传播 camera/scene/mesh/shader/core/camera-control 等 implementation-only headers；实际 render queue projection/sort、shadow renderer pass dispatch、shader construction、shadow atlas GL texture allocation 和 input controller camera/control 操作依赖集中到对应 `.cpp`。
- Renderer Facade PImpl Header Boundary Cleanup 已接入：`renderer.h` 不再传播 render pass、queue、shadow renderer、shader library、render target、scene/camera/light/mesh/shader/core 等 implementation-only headers；`Renderer` 内部渲染状态迁入 `Renderer::Impl`，完整依赖集中到 `renderer.cpp`，实际读取 frame stats/profile/environment/scene 的 runtime/editor 调用点改为显式 include。
- SceneSetup Context Header Boundary Cleanup 已接入：`SceneSetup.h` 不再传播 scene/light/material/mesh/Bloom/environment/frame-target/renderer/profile 完整 headers，只保留 `SetupContext` 引用/shared_ptr 契约和前置声明；实际 scene setup 构造、pipeline context 字段读取和 runtime lifecycle 按值持有完整 context 的依赖集中到对应 `.cpp`。
- Editor Panels Public Header Boundary Cleanup 已接入：`EditorPanels.h` 不再传播完整 camera/light/shadow/object/scene headers，只保留 selection/context DTO、edit transaction log、`glm` 值类型和前置声明；实际 hierarchy/inspector/selection 绘制依赖集中到 `EditorPanels.cpp`，runtime editor panel coordinator 显式 include `scene.h` 以支持 `Scene -> Object` shared_ptr 转换。
- Runtime Editor Panel Coordinator Header Boundary Cleanup 已接入：`RuntimeEditorPanelCoordinator.h` 不再传播完整 `AppRuntimeContext`、debug controller panel 或 editor panels headers，只 forward declare facade 参数/返回类型；完整 runtime context 字段读取、debug/editor panel context 构造和 draw function 调用依赖集中到 coordinator implementation。
- Editor Selection State Header Extraction 已接入：新增 `EditorSelectionState.h` 承载 selection context、edit transaction log 与 selection helper 声明；`RuntimeEditorLifecycleState.h` 不再 include 完整 `EditorPanels.h`，`EditorPanels.h` 收敛为 panel context/draw facade。
- Editor Diagnostics Context Header Extraction 已接入：新增 `DebugControllerContext.h` 与 `EngineDiagnosticsContext.h` 承载 debug/diagnostics DTO；`DebugControllerPanel.h` 与 `EngineDiagnosticsPanel.h` 收敛为 draw facade，实际 context 构造/字段读取依赖集中到 implementation 和 coordinator。
- Runtime Editor Lifecycle State Owner Boundary Cleanup 已接入：`RuntimeEditorLifecycleState.h` 不再 include `EditorSelectionState.h` 或暴露 selection/transaction 字段；完整 editor state 由 `RuntimeEditorLifecycleState.cpp` 通过 PImpl 拥有，runtime editor lifecycle 通过访问器取得引用。
- Runtime Viewport Header Boundary Cleanup 已接入：`RuntimeViewport.h` 不再传播完整 camera、screen material 或 frame render targets headers；实际 camera aspect、post-process input texture sync 和 GLFW framebuffer size 依赖集中到 implementation 使用点。
- Runtime Window Lifecycle Header Boundary Cleanup 已接入：`RuntimeWindowLifecycle.h` 不再传播 window lifecycle DTO 完整定义；实际 callback context、snapshot 构造和 frame/window startup DTO 字段读取依赖集中到 implementation 使用点。
- Runtime GUI Host Types Header Extraction 已接入：新增 `RuntimeGuiHostTypes.h` 承载 GUI init/frame context；`RuntimeGuiHost.h` 收敛为 host facade，不再传播 `<functional>` 或 DTO 字段。
- Runtime Graphics Lifecycle Types Header Extraction 已接入：新增 `RuntimeGraphicsLifecycleTypes.h` 承载 graphics lifecycle config；`RuntimeGraphicsLifecycle.h` 收敛为 graphics facade，不再传播 config DTO 字段。
- Runtime Frame Lifecycle State Owner Boundary Cleanup 已接入：`RuntimeFrameLifecycleState.h` 不再传播 `RuntimeFrameClock.h`、`<chrono>` 或 frame state 字段 layout；完整 state 由 implementation 通过 PImpl 拥有。
- Runtime Application Config Backend Key Default Boundary Cleanup 已接入：`RuntimeApplicationConfig.h` 不再传播 `RuntimeRendererBackendKeys.h`；默认 renderer backend key 由 config implementation 设置。
- Engine Actor Component Header Boundary Cleanup 已接入：`Actor.h` 不再传播完整 `ActorComponent.h`，Actor 析构和 component lifecycle API 调用集中到 `Actor.cpp`。
- Engine Subsystem Public Header Boundary Cleanup 已接入：`Engine.h` 不再传播完整 `EngineSubsystem.h`，完整 subsystem lifecycle/diagnostics API 调用集中到 `Engine.cpp`。
- Legacy Scene World Stats Header Extraction 已接入：新增 `LegacySceneWorldStats.h` 承载 legacy import/export stats DTO，scene setup pipeline public headers 不再传播完整 builder/exporter 行为头。
- World Driven Scene Stats Header Extraction 已接入：新增 `WorldDrivenSceneStats.h` 承载 world-driven scene probe/minimal scene stats DTO，`SceneSetupPipeline.h` 不再为了 result stats 传播完整 `WorldDrivenSceneSetup.h` 行为头，formatter/scene builder 依赖改由 implementation 显式 include。
- PBR Light Rig Profile Header Boundary Cleanup 已接入：`PBRLightRigProfile.h` 不再传播完整 ambient/directional/point/spot light 行为头，只保留 `glm` 值类型和 light 参数前置声明；实际 light 创建、字段读写和 point shadow count 更新依赖集中到 `PBRLightRigProfile.cpp`。
- PBR Experiment Profile Header Boundary Cleanup 已接入：`PBRExperimentProfile.h` 不再传播 environment/postprocess/preview/light/camera profile 完整头，只保留 storage facade 与引用参数前置声明；实际 profile 复制、property builder 和 config 读写依赖集中到 `PBRExperimentProfile.cpp`。
- PBR Material Profile Header Extraction 已接入：新增 `PBRMaterialProfile.h` 承载 material profile/storage 窄接口，`PBRPreviewProfile.h` 不再为了 by-value material preset 传播完整 `PBRMaterial.h` runtime material 行为头。
- Assimp Loader Public Header Boundary Cleanup 已接入：`AssimpMaterialImporter.h`、`assimpLoader.h` 与 `assimpInstanceLoader.h` 不再传播 full material/Assimp/mesh/renderer/texture/shader implementation headers，import helper 细节下沉到 `.cpp` 匿名命名空间。
- Material Types Header Extraction 已接入：新增 `MaterialTypes.h` 承载 `MaterialType` / `PreStencilType`，`ShaderLibrary.h` 不再为了 shader map key 传播完整 `material.h`。
- Legacy Experiment Runner Implementation Split 已接入：`LegacyExperimentRunner` 不再是 header-only；历史实验构建/更新逻辑迁入 `LegacyExperimentRunner.cpp`，public header 只保留 `RuntimeContext`、API 声明和类型前置声明。
- Legacy Experiment Runner Private State PIMPL Cleanup 已接入：`LegacyExperimentRunner.h` 不再暴露 `SolarSystemState`、`OrbitingPointLightState`、历史实验 enable flags 或 `Object` 私有布局，完整历史实验状态由 `LegacyExperimentRunner.cpp` 中的 `Impl` 拥有。
- Runtime Frame Clock Private State PIMPL Cleanup 已接入：`RuntimeFrameClock.h` 不再传播 `<chrono>` 或 `RuntimeFrameClockTypes.h`，完整 steady-clock time point 与 tick state 由 `RuntimeFrameClock.cpp` 中的 `Impl` 拥有。
- Application Header Boundary Cleanup 已接入：`Application.h` 不再传播 `texture.h`、`Logger.h` 或未使用的 `extern Logger logger`，窗口/application facade 只保留 callback、window 和 lifecycle API。
- Assimp Instance Loader GLM Header Boundary Cleanup 已接入：`assimpInstanceLoader.h` 不再传播完整 `glm.hpp`，只保留 `glm/fwd.hpp` 与 `const glm::mat4&` 参数契约；完整矩阵定义和 instanced matrix 写入依赖局部化到 implementation。
- Runtime Profile State Storage Path Boundary Cleanup 已接入：`RuntimeProfileState.h` 不再为了 default path 初始化传播 `RendererFramePassProfile.h` 或 `PBRExperimentProfile.h`；storage-only 依赖和 path 初始化局部化到 `RuntimeProfileState.cpp`，profile loader 显式 include 真实 storage 使用点。
- Runtime Profile State Camera Rig Owner Boundary Cleanup 已接入：`RuntimeProfileState.h` 不再传播 `PBRCameraRigProfile.h`，camera rig profile 由 implementation-owned pointer 持有；profile loader、PBR light/camera verification 和 debug controller context 构造通过访问器取得引用。
- Runtime Profile State Environment Profile Owner Boundary Cleanup 已接入：`RuntimeProfileState.h` 不再传播 `EnvironmentProfile.h`，environment profile 由 implementation-owned pointer 持有；startup verification、profile loader、scene setup 和 debug controller context 构造通过访问器取得引用。
- Runtime Profile State PostProcess Settings Owner Boundary Cleanup 已接入：`RuntimeProfileState.h` 不再传播 `PostProcessSettings.h`，post-process settings 由 implementation-owned pointer 持有；profile loader、startup verification、runtime frame pass、renderer backend readiness 和 debug controller context 构造通过访问器取得引用。
- Runtime Profile State Light Rig Owner Boundary Cleanup 已接入：`RuntimeProfileState.h` 不再传播 `PBRLightRigProfile.h`，light rig profile 由 implementation-owned pointer 持有；PBR light/camera verification、profile loader、scene setup 和 debug controller context 构造通过访问器取得引用。
- Runtime Profile State Preview Profile Owner Boundary Cleanup 已接入：`RuntimeProfileState.h` 不再传播 `PBRPreviewProfile.h`，preview profile 由 implementation-owned pointer 持有；PBR preview verification、profile loader、scene setup 和 debug controller context 构造通过访问器取得引用。
- Runtime Profile State Frame Pipeline Profile Owner Boundary Cleanup 已接入：`RuntimeProfileState.h` 不再传播 `RuntimeFramePipelineProfile.h`，frame pipeline profile 由 implementation-owned pointer 持有；startup verification、profile loader、frame pass registry、frame pipeline、renderer backend frame plan key 和 debug controller context 构造通过访问器取得引用。
- Runtime Render Resource PostProcessPass Owner Boundary Cleanup 已接入：`RuntimeRenderResourceState.h` 不再传播 `PostProcessPass.h`，post-process pass 由 implementation-owned pointer 持有；frame pass implementation 显式 include 并通过访问器执行 resolve/bloom/composite。
- Runtime Render Resource FrameRenderTargets Owner Boundary Cleanup 已接入：`RuntimeRenderResourceState.h` 不再传播 `FrameRenderTargets.h`，frame render targets 由 implementation-owned pointer 持有；runtime frame pass、backend readiness、scene setup 和 resize callback 路径通过访问器取得引用。
- Runtime Render Resource Bloom Owner Boundary Cleanup 已接入：`RuntimeRenderResourceState.h` 不再公开暴露 Bloom shared_ptr owner，Bloom owner 由 private `mBloom` 持有；scene setup 注入、Bloom frame pass 和 backend readiness 通过访问器取得引用。
- Runtime Render Resource Screen Quad Owner Boundary Cleanup 已接入：`RuntimeRenderResourceState.h` 不再公开暴露 screen quad shared_ptr owner，screen quad owner 由 private `mScreenQuad` 持有；scene setup 注入、screen composite pass 和 backend readiness 通过访问器取得引用。
- Runtime Render Resource Screen Material Owner Boundary Cleanup 已接入：`RuntimeRenderResourceState.h` 不再公开暴露 screen material shared_ptr owner，screen material owner 由 private `mScreenMaterial` 持有；scene setup 注入和 resize 后 post-process input texture sync 通过访问器取得引用。
- Runtime Render Resource Scene Mesh/Material Owner Boundary Cleanup 已接入：`RuntimeRenderResourceState.h` 不再公开暴露 scene/legacy mesh/material shared_ptr owners，`grassMaterial`、`skyBoxMesh`、`movePlane`、`textD`、`csmShadowMaterial` owner 由 private 成员持有；scene setup、legacy experiment 和 editor debug panel 注入通过访问器取得引用。
- Runtime Render Resource Dead Point Light Mesh Owner Removal 已接入：`RuntimeRenderResourceState.h` 删除无源码使用点的 `meshPointLight` 公开 owner 字段；未新增 replacement accessor。
- Runtime Render Resource Renderer/Scene Owner Boundary Cleanup 已接入：`RuntimeRenderResourceState.h` 不再公开暴露 `renderer`、`sceneOffScreen`、`sceneInScreen` shared_ptr owners，三者由 private 成员持有；frame pass、scene setup、legacy experiment、editor context、renderer backend readiness 和 verification/report 路径通过访问器取得引用。
- Runtime Render Resource Clear Color State Boundary Cleanup 已接入：`RuntimeRenderResourceState.h` 不再公开暴露 `clearColor` 值型字段，clear color 由 private `mClearColor` 持有；frame runner 通过访问器把当前 clear color 同步到 renderer。
- Runtime Render Resource ReadOnly View Facade Cleanup 已接入：新增 `RuntimeRenderResourceView` 与 `readOnlyView()`，renderer backend readiness、renderer backend attachment 和 verification report 的只读路径先迁到 read-only facade。
- Runtime Render Resource ReadOnly View PBR Stats Consumer Cleanup 已接入：PBR renderer stats 与 prepared scene stats 两个只读 verification collector 改为通过 `RuntimeRenderResourceView` 读取 renderer / scene，不再直接依赖 mutable render resource accessor。
- Runtime Render Resource Renderer Pass Profile Access Boundary Cleanup 已接入：`RuntimeRenderResourceState` 新增 `rendererFramePassProfile()`，PBR pass profile verification 与 runtime profile loader 不再直接取得 renderer owner 写 frame pass profile。
- Runtime Render Resource Renderer Clear Color Sync Boundary Cleanup 已接入：`RuntimeRenderResourceState` 新增 `syncClearColorToRenderer()`，frame runner 不再直接取得 renderer owner 只为同步 clear color。
- Runtime Render Resource PBR Scene Probe Boundary Cleanup 已接入：PBR scene probe verification 通过 `pbrMaterialShader()` 与 `addOffScreenSceneChild(...)` 取得 shader / 添加 probe，不再直接访问 renderer/scene owner。
- Runtime Render Resource Imported Asset Probe Scene Boundary Cleanup 已接入：imported asset probe verification 通过 `hasOffScreenSceneAndRenderer()` 与 `addOffScreenSceneChild(...)` 判断 readiness / 添加 probe，不再直接访问 offscreen scene owner；`AssimpLoader::loadPBR` 的 renderer 依赖保留为后续 asset-loading adapter 任务。
- Runtime Asset Import Service Adapter Cleanup 已接入：新增 `RuntimeAssetImportService` 隔离 Assimp PBR loader 对 renderer 的依赖，`RuntimeImportedAssetVerification` 不再直接访问 renderer/scene owner 或 `AssimpLoader`。
- Runtime Engine World Verification ReadOnly Resource Cleanup 已接入：Engine World verification 的 prepared scene stats 与 scene package round-trip resolver 创建改为通过 `RuntimeRenderResourceView` 读取 render resources，不再直接访问 mutable renderer/scene owner。
- Runtime Frame Render Resource Adapter Cleanup 已接入：新增 `RuntimeFrameRenderResourceAdapter` 集中 runtime frame pass execution 对 renderer/scene/frame-target/post-process 资源的访问，`RuntimeFramePasses` 不再直接访问 render resource owner。
- Engine AssetSubsystem Registry Header Boundary Cleanup 已接入：`AssetSubsystem.h` 不再 include 完整 `AssetRegistry.h`，registry 通过 private owning pointer 隐藏；实际访问 registry API 的实现文件显式 include `AssetRegistry.h`。
- Runtime Application Shutdown Cleanup Verification Config Boundary Cleanup 已接入：shutdown cleanup bridge 改为接收 `RuntimeVerificationConfig`，完整 shell config 到 verification config 的映射集中到 shutdown lifecycle facade。
- Runtime Application Shutdown Lifecycle Verification Config Boundary Cleanup 已接入：shutdown lifecycle facade 改为接收 `RuntimeVerificationConfig`，完整 shell config 到 verification config 的映射上移到 callback binder。
- Runtime Application Callback Binder Shutdown Bridge Boundary Cleanup 已接入：新增 shutdown callback bridge，callback binder 不再直接 include shutdown lifecycle 或 config policy，shutdown callback 的 verification config 映射集中到 bridge implementation。
- Runtime Application Callback Binder Frame Bridge Boundary Cleanup 已接入：新增 frame callback bridge，callback binder 不再直接 include frame lifecycle，frame shouldContinue/runFrame 转发集中到 bridge implementation。
- Runtime Application Callback Binder Startup Bridge Boundary Cleanup 已接入：新增 startup callback bridge，callback binder 不再直接 include startup lifecycle，startup initialize 转发集中到 bridge implementation。
- Runtime Bootstrapper Callbacks Header Extraction 已接入：新增 `RuntimeBootstrapperCallbacks.h` 承载 callback DTO，`RuntimeBootstrapper.h` 只保留 runner facade 与 DTO 前置声明；callback binder / shell 只依赖 DTO 头，runner 同时显式依赖 runner facade 与 DTO。
- Runtime Engine Lifecycle Header Type Include Surface Cleanup 已接入：`RuntimeEngineLifecycle.h` 改为 forward declare lifecycle state/cleanup refs；完整 state/cleanup refs 依赖当前已局部化到 implementation、state owner、frame 字段读取和 cleanup refs 字段访问方。
- Runtime Renderer Backend Key String View Boundary Cleanup 已接入：renderer backend key 在 content/engine/attachment/catalog/registry 只读传递路径中改为 `std::string_view`，config DTO、selection 和 attachment desc 仍保留 `std::string` 持久化字段。
- Renderer Backend Registry Types Header Extraction 已接入：新增 `RendererBackendRegistryTypes.h` 承载 attachment desc、registration 与 selection metadata，registry/catalog/factory metadata 路径不再通过完整 `RendererBackend.h` 传递依赖。
- Renderer Backend Frame Types Header Extraction 已接入：新增 `RendererBackendFrameTypes.h` 承载 `RendererFrameIntent` / `RendererFrameResult`，frame bridge public headers 不再为了 frame DTO 或 backend slot snapshot 传递完整 `RendererBackend.h` / `RendererSubsystemBackendSlot.h`。
- RendererSubsystem Backend Slot Header Boundary Cleanup 已接入：`RendererSubsystemBackendSlot.h` 不再 include 完整 `RendererBackend.h`，backend owner 通过 forward declaration + out-of-line destructor 隐藏；实际调用 backend virtual API 的 implementation 显式 include `RendererBackend.h`。
- Runtime Renderer Backend Catalog Registry Header Boundary Cleanup 已接入：`RuntimeRendererBackendCatalog.h` 不再 include 完整 `RendererBackendRegistry.h`，catalog public surface 只传播 registry DTO/types 与 registry forward declaration；完整 registry 构造和查询依赖局部化到 catalog implementation。
- Runtime Renderer Backend Catalog Registry Object API Cleanup 已接入：`RuntimeRendererBackendCatalog.h` 不再公开返回具体 `RendererBackendRegistry` object 的 `makeRegistry()` API；registry 构造收敛为 catalog implementation-local helper，public facade 只保留轻量 key/query/selection/attachment API。
- Runtime Renderer Backend Keys Header Extraction 已接入：新增 `RuntimeRendererBackendKeys.h` 承载 runtime/default/no-op backend key helper，config、verification args 与 factory implementation 不再为了 key 常量依赖 catalog/registry。
- Runtime Window Lifecycle Types Header Extraction 已接入：新增 `RuntimeWindowLifecycleTypes.h` 承载 window config/snapshot/callback DTO，application config 不再为了 `RuntimeWindowConfig` 间接包含完整 window lifecycle 和 runtime context。
- Runtime Frame Clock Config Header Extraction 已接入：新增 `RuntimeFrameClockTypes.h` 承载 `RuntimeFrameClockConfig`，application config 不再为了 frame clock config 间接包含完整 frame clock 行为头和 `<chrono>`。
- Runtime Frame Lifecycle Config/State Header Split 已接入：新增 `RuntimeFrameLifecycleConfig.h` 与 `RuntimeFrameLifecycleState.h`，只构造 frame lifecycle config 的路径不再被 state 的完整 frame clock 行为头和 `<chrono>` 依赖污染。
- Runtime Frame Lifecycle Types Compatibility Aggregator Removal 已接入：无源码 include 的旧 frame lifecycle config/state 聚合头已删除，VS project/filter 注册同步移除，`RuntimeFrameLifecycleConfig.h` 与 `RuntimeFrameLifecycleState.h` 保持唯一 canonical 窄头入口。
- Runtime Application Public Header Include Boundary Cleanup 已接入：`RuntimeApplicationCallbackBinder.h` 不再传递 `RuntimeBootstrapper.h`，`RuntimeApplicationWindowStartupLifecycle.h` 不再传递 `RuntimeWindowLifecycleTypes.h`，完整 callback/window DTO 依赖局部化到实际构造或按值返回的 implementation。
- Runtime PBR Verification Config Include Boundary Cleanup 已接入：PBR profile facade 和 prepared-scene stats implementation 不再 include 完整 `RuntimeVerificationConfig.h`；完整 config 依赖保留在实际读取字段的 PBR verification 子模块。
- Runtime Editor Lifecycle Callback DTO Header Boundary Cleanup 已接入：`RuntimeEditorLifecycle.h` 不再 include `RuntimeFrameCallbacks.h`，只 forward declare callback DTO；完整 callback 依赖局部化到 `RuntimeEditorLifecycle.cpp` 和 frame editor callback bridge implementation。
- Engine Lifecycle Snapshot Type Header Extraction 已接入：新增 `EngineLifecycleSnapshot.h` 承载 `EngineSubsystemLifecycleSummary` / `EngineLifecycleSnapshot`；runtime engine verification report formatter 不再为了读取快照字段 include 完整 `Engine.h`。
- Engine Run Mode Header Extraction 已接入：新增 `EngineRunMode.h` 单独承载 `EngineRunMode`；`EngineLifecycleSnapshot.h` 不再为了 run mode 枚举 include 完整 `EngineContext.h`。
- Engine Desc Header Extraction 已接入：新增 `EngineDesc.h` 单独承载 `EngineDesc`；application config policy / engine startup bridge 不再为了构造启动 desc include 完整 `EngineContext.h`。
- Runtime Editor Lifecycle Config/State Header Split 已接入：新增 `RuntimeEditorLifecycleConfig.h` 与 `RuntimeEditorLifecycleState.h`，application state 不再为了 editor lifecycle state 间接包含完整 editor lifecycle 行为头和 frame callback 依赖。
- Runtime Application State Engine Owner Boundary Cleanup 已接入：新增 `RuntimeApplicationState.cpp`，application state header 只 forward declare `GLengine::Engine`，Engine owner 的完整 `Engine.h` 依赖局部化到 state implementation。
- Runtime Application State Legacy Runner Owner Boundary Cleanup 已接入：application state header 只 forward declare `LegacyExperimentRunner`，legacy runner owner 的完整 legacy experiment implementation 依赖局部化到 state implementation。
- Runtime Application State Runtime Context Owner Boundary Cleanup 已接入：application state header 只 forward declare `AppRuntimeContext`，runtime context owner 的完整 `AppRuntimeContext.h` 依赖局部化到 state implementation，并通过 `runtime()` accessor 供 startup/frame/shutdown bridge 使用。
- Runtime Application State Editor Lifecycle State Owner Boundary Cleanup 已接入：application state header 只 forward declare `RuntimeEditorLifecycleState`，editor lifecycle state 的完整 `RuntimeEditorLifecycleState.h` / `EditorPanels.h` 依赖局部化到 state implementation，并通过 `editorLifecycle()` accessor 供 frame editor callback bridge 使用。
- Runtime Application State Frame Lifecycle State Owner Boundary Cleanup 已接入：application state header 只 forward declare `RuntimeFrameLifecycleState`，frame lifecycle state 的完整 `RuntimeFrameLifecycleState.h` / `RuntimeFrameClock.h` / `<chrono>` 依赖局部化到 state implementation，并通过 `frameLifecycle()` accessor 供 frame startup/continue/run bridge 使用。
- Runtime Application State Engine Lifecycle State Accessor Boundary Cleanup 已接入：application state header 只 forward declare `RuntimeEngineLifecycleState`，engine lifecycle state 的完整依赖局部化到 state implementation 和 frame run 字段读取，shutdown cleanup refs 依赖局部化到 cleanup/report 路径，并通过 `engineLifecycle()` accessor 供 startup/content/frame/shutdown bridge 使用。
- Runtime Content Verification Sub-Lifecycle Facade Dependency Cleanup 已接入：`RuntimeContentVerificationLifecycle.h` 已确认只保留 forward declaration，implementation 不再依赖 generic `RuntimeVerificationLifecycle` facade，startup profile 与 prepared-scene report 分别直接委托到更小的 verification sub-lifecycle。
- Runtime Application Shutdown Verification Bridge Cleanup Lifecycle Direct Dependency Cleanup 已接入：shutdown verification bridge 不再依赖 generic `RuntimeVerificationLifecycle` facade，renderer subsystem cleanup 与 Engine cleanup report 直接委托 `RuntimeVerificationCleanupLifecycle`。
- Runtime Verification Lifecycle Facade Removal 已接入：frame lifecycle 的 stop/capture 路径直接依赖 `RuntimeVerificationStopPolicy` 与 `RuntimeVerificationFrameCaptureLifecycle`，无调用者的 `RuntimeVerificationLifecycle.h/.cpp` 已删除并从 VS project/filter 注册中移除。
- Runtime Application Editor Startup State Parameter and Callback Binder Include Cleanup 已接入：editor startup lifecycle 不再接收未使用的 `RuntimeApplicationState&`，callback binder implementation 不再 include 完整 config/state header，实际 state accessor 调用点仍显式保留 state header 依赖。
- Runtime Application Config Include Surface Follow-up Cleanup 已接入：frame editor callback bridge implementation 移除冗余完整 config include，runner public header 改为 forward declare shell config，完整 config include 保留在 runner implementation。
- Runtime Verification Args Public Header Config Forward Boundary Cleanup 已接入：verification args public header 不再传递完整 application config header，完整 config 依赖局部化到 args implementation 和 application entry 调用点。
- Runtime PBR Verification Args Compatibility Facade Removal 已接入：无外部引用的 `RuntimePBRVerificationArgs.h/.cpp` 兼容空壳已删除并从 VS project/filter 注册中移除，verification args 唯一入口收敛到 runtime 命名。
- Runtime Camera/Scene Prepare Config Consumer Header Forward Boundary Cleanup 已接入：`RuntimeCameraLifecycle`、`RuntimeLegacyExperimentLifecycle`、`RuntimeSceneSetupContextFactory` 与 `RuntimeSceneSetupPipelineLifecycle` public headers 不再传递完整 camera/scene prepare config，完整 DTO 依赖局部化到对应 implementation。
- Runtime Engine Lifecycle State/Cleanup Refs Header Split 已接入：旧 `RuntimeEngineLifecycleTypes.h` 拆为 `RuntimeEngineLifecycleState.h` 与 `RuntimeEngineLifecycleCleanupRefs.h`，frame/state 路径与 shutdown cleanup/report 路径不再共享同一个宽类型头。
- Runtime Content Config Policy extraction 已接入：`RuntimeApplicationShell` 不再直接组装 `RuntimeContentLifecycleConfig`，verification scene policy 到 content lifecycle config 的映射已迁入 `RuntimeContentConfigPolicy`。
- Runtime Frame Lifecycle extraction 已接入：`RuntimeApplicationShell` 不再直接管理 frame clock、rendered frame count、verification capture flag、frame runner 调用和 max-frame continue 条件，这些职责已迁入 `RuntimeFrameLifecycle`。
- Runtime Editor Lifecycle extraction 已接入：`RuntimeApplicationShell` 不再直接初始化 `RuntimeGuiHost` 或调用 `RuntimeEditorPanelCoordinator`，editor selection 与 transaction state 已迁入 `RuntimeEditorLifecycleState`。
- Runtime Graphics Lifecycle extraction 已接入：`RuntimeApplicationShell` 不再直接执行 viewport 初始化、clear color 设置或 OpenGL capability 输出，这些 startup graphics/diagnostics 细节已迁入 `RuntimeGraphicsLifecycle`。
- Engine Lifecycle Snapshot 已接入：`Engine::captureLifecycleSnapshot()` 提供 Engine-owned lifecycle 快照，Editor diagnostics 与 verification 共用该快照观察 initialized/run mode/viewport/tick/subsystem/active World 状态。
- Runtime Application Config Policy extraction 已接入：`RuntimeApplicationShell` 不再直接组装 Engine desc、frame lifecycle config、editor lifecycle config 或 graphics lifecycle config，这些非 content config 映射已迁入 `RuntimeApplicationConfigPolicy`。
- Runtime Window Lifecycle Snapshot Boundary 已接入：`RuntimeApplicationShell` 不再直接读取 `Application` 单例的 width/height/window 或 destroy，当前窗口快照和销毁入口已集中到 `RuntimeWindowLifecycle`。
- Engine Subsystem Lifecycle Summary Snapshot 已接入：`EngineSubsystem` 提供通用只读诊断接口，`Engine::captureLifecycleSnapshot()` 现在可枚举 Engine-owned subsystem 的 name、initialized 和 tick count，diagnostics 与 verification 共用该 summary。
- Runtime Application Startup Lifecycle extraction 已接入：`RuntimeApplicationShell::initialize()` 不再直接展开 Engine / Window / Graphics / Content / Editor / Frame reset 启动顺序，startup 编排已迁入 `RuntimeApplicationStartupLifecycle`。
- Runtime Application Shutdown Lifecycle extraction 已接入：`RuntimeApplicationShell::cleanup()` / `destroy()` 不再直接展开 renderer cleanup report、camera cleanup、runtime context detach、Engine shutdown、Engine cleanup report 或 window destroy，shutdown 编排已迁入 `RuntimeApplicationShutdownLifecycle`。
- Runtime Application Frame Lifecycle extraction 已接入：`RuntimeApplicationShell::shouldContinue()` / `runFrame()` 不再直接组装 frame config、window snapshot、editor callbacks 或调用 `RuntimeFrameLifecycle`，frame 编排已迁入 `RuntimeApplicationFrameLifecycle`。
- Runtime Application State Context extraction 已接入：`RuntimeApplicationShell` 不再分散持有 Engine、runtime context、engine/editor/frame lifecycle state 和 legacy experiments，而是通过 `RuntimeApplicationState` 统一持有 application runtime state。
- Engine diagnostics panel first slice 已接入：`EngineDiagnosticsPanel` 接管 RendererSubsystem frame bridge diagnostics 绘制，DebugControllerPanel 不再直接读取 RendererSubsystem stats。
- Engine diagnostics unified context 已接入：`AppRuntimeContext` 暴露非拥有 Engine 指针，Engine diagnostics panel 同时显示 Engine runtime、World、AssetSubsystem 和 RendererSubsystem 基础状态；verification 断言 `runtimeContextEngineAttached=yes`。
- Engine-driven subsystem health counters 已接入：Engine / World / AssetSubsystem / RendererSubsystem 都记录 tick count，Engine diagnostics panel 显示统一 health stats，verification 断言四个 tick counter 大于 0 且相等，并确认 context World 匹配 active World。
- Runtime Editor Render Resource Adapter Cleanup 已接入：新增 `RuntimeEditorRenderResourceAdapter` 集中 editor panel/debug controller 对 renderer/text object/offscreen scene/inscreen scene/default selection scene 的访问，`RuntimeEditorPanelCoordinator` 不再直接访问 render resource owner。
- Runtime Scene Setup Resource Adapter Cleanup 已接入：新增 `RuntimeSceneSetupResourceAdapter` 集中 scene setup 与 legacy experiment DTO 构造对 renderer/scene/frame-target/Bloom/screen/legacy mesh-material 资源的访问，`RuntimeSceneSetupContextFactory` 与 `RuntimeLegacyExperimentLifecycle` 不再直接访问 render resource owner。
- Runtime Window Resize Resource Adapter Cleanup 已接入：新增 `RuntimeWindowRenderResourceAdapter` 集中 window resize callback 对 frame render targets / screen material 的访问，`RuntimeWindowLifecycle` 不再直接访问 resize render resource owner 或 `RuntimeViewport` implementation。
- Runtime Renderer Backend Resource Adapter Cleanup 已接入：新增 `RuntimeRendererBackendResourceAdapter` 集中 renderer backend attachment/report 对 runtime renderer pointer 的存在性检查、subsystem attachment 和 attachment comparison，content renderer backend lifecycle、attachment lifecycle 与 verification report 不再为了 renderer pointer 创建过宽 `RuntimeRenderResourceView`。
- Runtime PBR Stats Resource Adapter Cleanup 已接入：新增 `RuntimePBRStatsResourceAdapter` 集中 PBR renderer stats 与 prepared-scene stats 对 renderer / offscreen scene 的只读访问和 prepared scene traversal，PBR stats report 模块不再直接创建 `RuntimeRenderResourceView` 或依赖 scene/object/material/mesh/renderer implementation headers。
- Runtime Frame Readiness Resource Adapter Cleanup 已接入：新增 `RuntimeFrameReadinessResourceAdapter` 集中 runtime frame pass readiness 对 renderer / offscreen scene / frame render targets / Bloom / screen quad 的只读资源判断，`RuntimeRendererFrameBridgeAdapter` 不再直接创建 `RuntimeRenderResourceView` 或依赖 frame target / post-process implementation headers。
- Runtime Engine World Verification Resource Adapter Cleanup 已接入：新增 `RuntimeEngineWorldVerificationResourceAdapter` 集中 Engine World prepared-scene mesh stats traversal 与 runtime-generated scene package resolver load，`RuntimeEngineWorldVerification.cpp` 不再直接创建 `RuntimeRenderResourceView`、调用 `readOnlyView()`、读取 renderer/offscreen scene accessor 或持有 scene traversal/resolver implementation。
- Runtime Probe Scene Resource Adapter Cleanup 已接入：新增 `RuntimeProbeSceneResourceAdapter` 集中 verification probe 对 offscreen scene readiness、PBR probe geometry 创建和 probe object 注入的访问，`RuntimePBRSceneProbeVerification.cpp` 与 `RuntimeImportedAssetVerification.cpp` 不再直接调用 render resource probe helper，`RuntimeRenderResourceState` 删除 probe-only public helper。
- Runtime Renderer State Resource Adapter Cleanup 已接入：新增 `RuntimeRendererStateResourceAdapter` 集中 frame runner clear color sync 与 renderer frame pass profile access，`RuntimeFrameRunner.cpp`、`RuntimePBRPassProfileVerification.cpp` 与 `RuntimeProfileLoader.cpp` 不再直接调用 render resource state 窄 helper，`RuntimeRenderResourceState` 删除 `syncClearColorToRenderer()` 与 `rendererFramePassProfile()` public helper。
- Runtime Render Resource ReadOnly View Facade Removal 已接入：`RuntimeFrameReadinessResourceAdapter.cpp` 改为直接使用 `RuntimeRenderResourceState` const accessor，`RuntimeRenderResourceState` 删除 `RuntimeRenderResourceView` class 与 `readOnlyView()` public facade，application 源码不再存在 read-only view 过渡 API。
- Runtime Frame Pass Registry Profile Predicate Cleanup 已接入：`RuntimeFramePassRegistry` 的 pass enabled predicate 从完整 `AppRuntimeContext` 收窄到 `RuntimeFramePipelineProfile`，registry implementation 不再 include `AppRuntimeContext.h`，frame pipeline 与 renderer frame bridge readiness 共用 profile 引用判断 pass enabled。
- Runtime Inspector Implementation Split 已接入：`PropertyInspector.h` 与 `MaterialInspector.h` 不再作为 header-only implementation 传播 ImGui、完整 material/texture 或 `PropertyInspector.h` 间接依赖，property/material inspector 绘制实现迁入 `tools/inspector/*.cpp` 并注册到 VS 工程。
- Runtime Scene Object Inspector Schema Cleanup 已接入：新增 `SceneObjectInspector` 集中 Light / Shadow / Camera 的 property schema 与 type name 判断，`EditorPanels.cpp` 不再直接写这些 inspector 的 ImGui 控件；`PropertySchema` 新增 `InputFloat` / `InputInt` 以保留原输入框控件语义。
- Runtime Legacy Object Transform Inspector Schema Cleanup 已接入：legacy object Position / Rotation / Scale 已迁入 `SceneObjectInspector::buildObjectTransformPropertySchema(...)`，`PropertySchema` 新增 `SliderVec3`，`EditorPanels.cpp` 不再直写 object transform 的 `InputFloat3` / `SliderFloat3` 控件。
- Runtime Engine World Inspector Schema Extraction 已接入：新增 `EngineWorldInspector` 集中 Actor / Component schema builder、SceneComponent transform edit、legacy Object transform sync、type/display name helper 与 undo helper；`EditorPanels.cpp` 只保留 Components tree、selection、transaction summary 和 snapshot action 编排。
- Runtime Asset Inspector Schema Extraction 已接入：新增 `AssetInspector` 集中 AssetDescriptor display name、imported-source 判断和 read-only property schema；`EditorPanels.cpp` 不再直写 Asset inspector 的 `PropertyBuilder`。
- Runtime Selection Inspector Panel Extraction 已接入：新增 `SelectionInspectorPanel.cpp` 承载 selection target dispatch、各类对象 inspector render helper 与 edit transaction summary；`EditorPanels.cpp` 进一步收敛为 hierarchy / asset browser / selection click shell。
- Runtime Hierarchy and Asset Browser Panel Extraction 已接入：新增 `HierarchyPanel.cpp` 与 `AssetBrowserPanel.cpp` 承载两个 editor panel 的 tree/display helper；`EditorPanels.cpp` 只保留 selection state helper。
- Runtime Editor Panel Header Boundary Split 已接入：新增 `EditorPanelContext.h` 与 `EditorPanelFacades.h`，`EditorPanels.h` 收敛为兼容聚合头；runtime coordinator、render resource adapter 与 panel implementation 改为按需 include 窄头。
- Runtime Selection Inspector Provider Registry 已接入：新增 `SelectionInspectorProviderRegistry`，selection inspector 的 Asset / Component / Actor / Shadow / Camera / Object 顶层目标分发改为默认 provider 注册与匹配。
- Runtime Selection Inspector Provider Factory Extraction 已接入：新增 `SelectionInspectorProviders` 集中默认 provider 注册和绘制 helper，`SelectionInspectorPanel.cpp` 收敛为薄 panel shell。
- Runtime ActorComponent Property Provider Registry 已接入：新增 `ActorComponentPropertyProviderRegistry` 与默认 `ActorComponentPropertyProviders`，Component 基础字段与 SceneComponent / adapter 专属字段拆成 registry 构建边界。
- Runtime Actor Property Provider Registry 已接入：新增 `ActorPropertyProviderRegistry` 与默认 `ActorPropertyProviders`，Actor 基础字段与 Root SceneComponent section 拆成 registry 构建边界。
- Runtime Material Property Provider Registry 已接入：新增 `MaterialPropertyProviderRegistry` 与默认 `MaterialPropertyProviders`，`MaterialInspector` 通过默认 provider registry 构建 Material 属性；默认兼容 provider 仍委托现有 `Material::visitEditableProperties(...)`。
- Runtime Material Property Provider Schema Extraction 已接入：`MaterialPropertyProviderRegistry` 新增 `buildMatching(...)`，Material inspector schema 由通用 `render-state` provider 与具体 Material 类型 provider 叠加构建；runtime material 类不再声明或实现 inspector `visitEditableProperties(...)` override。
- Runtime Material Editable Accessor Boundary 已接入：Phong / Grass / Screen / PBR material 新增 provider 所需 edit accessors，Material provider 不再直接访问这些字段名。
- Runtime Material Edit Controls DTO 已接入：新增 `MaterialEditControls.h` 聚合 Phong / Grass / Screen / PBR provider 所需编辑入口，Material provider 消费 DTO 而不是零散单字段 accessors。
- Screen Material Input Texture Encapsulation 已接入：`ScreenMaterial` 的 screen/bloom/depth-stencil 输入纹理字段已下沉为 private，scene setup / resize 同步通过 `setInputTextures(...)` 写入，post-process composite 与 inspector 通过 `inputTextures()` DTO 只读访问。
- Phong Surface Runtime State Encapsulation 已接入：`PhongMaterial`、`PhongPointShadowMaterial` 与 `PhongCSMShadowMaterial` 的 diffuse/specular/shininess 字段已下沉为 private，renderer 通过 `surfaceState()` 读取，setup/import/legacy 路径通过 setter 或 `setSurface(...)` 写入。
- Grass Surface Runtime State Encapsulation 已接入：`GrassInstanceMaterial` 的 diffuse/specular/opacity/cloud/shininess 字段已下沉为 private，renderer 通过 `surfaceState()` 读取，legacy grass field 与 instanced loader 通过 setter 写入。
- PBR Material Runtime State API 已接入：`PBRMaterial` 新增 surface/texture/channel/alpha/IBL input 与 runtime state DTO，profile、renderer binder/pass 和 PBR stats 已迁入 setter/state API；public fields 尚未私有化，作为后续 private-field migration 的桥接层。
- PBR Material Private Field Encapsulation 已接入：scene setup、Assimp PBR importer、engine world scene setup/package resolver 与 PBR verification probes 已迁入 `PBRMaterial` setter/API；PBR texture、surface、channel、alpha mask 与 IBL 字段已下沉为 private。
- PBR Material Profile Config Schema Adapter 已接入：新增 `PBRMaterialProfileConfig` schema adapter 与独立 `PBRMaterialProfile.cpp`；`PBRMaterialProfile.h` 不再声明 `visitEditableProperties(PropertyBuilder&)`，`PBRMaterial.cpp` 不再承载 profile storage 或 editor/config schema。
- Post Process Settings Config Schema Adapter 已接入：新增 `PostProcessSettingsConfig` schema adapter；`PostProcessSettings.h` 不再声明 `visitEditableProperties(PropertyBuilder&)`，DebugControllerPanel 与 PBR experiment preset 的 `postprocess.*` 子配置改为通过 adapter 构建 schema。
- Environment Profile Config Schema Adapter 已接入：新增 `EnvironmentProfileConfig` schema adapter；`EnvironmentProfile.h` 不再声明 `visitEditableProperties(PropertyBuilder&)`，DebugControllerPanel 与 PBR experiment preset 的 `environment.*` 子配置改为通过 adapter 构建 schema。
- Renderer Frame Pass Profile Config Schema Adapter 已接入：新增 `RendererFramePassProfileConfig` schema adapter；`RendererFramePassProfile.h` 不再声明 `visitEditableProperties(PropertyBuilder&)`，DebugControllerPanel 与 renderer frame pass profile storage 改为通过 adapter 构建 schema。
- PBR Preview Profile Config Schema Adapter 已接入：新增 `PBRPreviewProfileConfig` schema adapter；`PBRPreviewProfile.h` 不再声明 `visitEditableProperties(PropertyBuilder&)`，DebugControllerPanel、PBR preview profile storage 与 PBR experiment preset 的 `pbrPreview.*` 子配置改为通过 adapter 构建 schema。
- PBR Light/Camera Rig Config Schema Adapter 已接入：新增 `PBRLightRigProfileConfig` 与 `PBRCameraRigProfileConfig` schema adapter；`PBRLightRigProfile.h` 和 `PBRCameraRigProfile.h` 不再声明 `visitEditableProperties(PropertyBuilder&)`，PBR experiment preset 的 `lightRig.*` 与 `cameraRig.*` 子配置改为通过 adapter 构建 schema。
- Runtime Frame Pipeline Profile Config Schema Adapter 已接入：新增 `RuntimeFramePipelineProfileConfig` schema adapter；`RuntimeFramePipelineProfile.h` 不再声明 `visitEditableProperties(PropertyBuilder&)`，Runtime Frame Pipeline debug panel 与 profile storage 改为通过 adapter 构建 schema。
- Debug Profile Controls Panel Extraction 已接入：新增 `DebugProfileControlsPanel` facade；Post Process、Runtime Frame Pipeline、Renderer Frame Pass、PBR Preview、PBR Experiment 与 Environment profile 控制从 `DebugControllerPanel.cpp` 迁出，DebugControllerPanel 只保留高层编排。
- Debug Controller Remaining Panel Extraction 已接入：新增 `DebugLegacyControlsPanel` 与 `RendererFrameStatsPanel` facade；legacy debug controls 与 renderer frame stats 从 `DebugControllerPanel.cpp` 迁出，DebugControllerPanel 收敛为 Debug Controller section 顺序编排 shell。
- Debug Controller Section Registry 已接入：新增 `DebugControllerSectionRegistry` 与默认 `DebugControllerSections` factory；Debug Controller 默认 section 顺序从 `DebugControllerPanel.cpp` 迁出到可注册 section registry。
- Debug Profile Control Section Registry 已接入：新增 `DebugProfileControlSectionRegistry` 与默认 `DebugProfileControlSections` factory；pipeline/scene profile control section 顺序从 `DebugProfileControlsPanel.cpp` 迁出到可注册 section registry。
- Keyed Section Registry Extraction 已接入：新增通用 `KeyedSectionRegistry<Section, Context>`；Debug Controller 与 Debug Profile Control 两套 section registry 复用同一套 key 校验、重复 key 拒绝和顺序绘制逻辑，重复 registry `.cpp` 已删除。
- Keyed Section Ordering and Diagnostics 已接入：`KeyedSectionRegistry` 支持按 `section.order` 稳定插入，记录最近一次注册失败原因，并提供 `sectionCount()`；默认 Debug Controller/Profile section factory 均显式声明 order 并在 Debug 构建下 assert 注册结果。
- Debug Pipeline Profile Control Provider Extraction 已接入：新增 `DebugPipelineProfileControlSections` provider；Post Process、Runtime Frame Pipeline、Renderer Frame Pass Plan 三个 pipeline profile section 的绘制与注册从 `DebugProfileControlSections.cpp` 迁出。
- Debug Scene Profile Control Provider Extraction 已接入：新增 `DebugSceneProfileControlSections` provider；PBR Preview、PBR Experiment Preset、Environment / IBL 三个 scene profile section 的绘制与注册从 `DebugProfileControlSections.cpp` 迁出。
- Debug Section Registration Helper Extraction 已接入：新增 `DebugSectionRegistration.h`；Debug Controller、pipeline profile provider 与 scene profile provider 共用 `registerRequiredDebugSection(...)`，注册失败断言与 diagnostics 检查集中到 helper。
- Debug Controller Section Registration Entry 已接入：`DebugControllerSections.h` 暴露 `registerDefaultDebugControllerSections(...)`，外部 registry 可复用默认 Debug Controller section 注册，静态默认 registry 继续作为兼容入口保留。
- Editor UI Module Registry Composer 已接入：新增 `EditorUiModuleRegistry`，聚合 Debug Controller sections、pipeline profile controls、scene profile controls 和 selection inspector providers，三条 panel 消费路径统一从 `defaultEditorUiModuleRegistries()` 读取 registry。
- Editor UI Module Registration List 已接入：`EditorUiModuleRegistry` 新增 `EditorUiModule` / `EditorUiModuleList`，支持按外部 module list 构建 UI registries；默认列表当前包含 `core-editor-ui`。
- Sample Editor UI Module 已接入：新增 `SampleEditorUiModule`，通过 `EditorUiModuleList` 注册 `sample-editor-ui-module` Debug Controller section，验证外部 module 可不修改 panel 代码扩展 UI。
- Editor UI Module Composition Policy 已接入：新增 `EditorUiModuleComposition`，默认 module list 由 `EditorUiModuleCompositionPolicy` 生成，registry 不再直接依赖 core provider 或 sample module。
- Runtime Editor UI Module State Injection 已接入：`RuntimeEditorLifecycleState` 持有默认构建的 `EditorUiModuleRegistries`，coordinator 将其注入 Debug/Profile/Selection panel context，panel 不再只依赖静态默认 registries。
- Runtime Editor UI Module Config Policy 已接入：`RuntimeApplicationShellConfig` 新增 core/sample editor UI module 开关，`RuntimeEditorLifecycleConfig` 携带 `EditorUiModuleCompositionPolicy`，editor startup 阶段按 config policy 配置 state registries。
- Runtime Editor UI Module CLI Policy 已接入：`RuntimeVerificationArgs.cpp` 支持 `--enable/--disable-core-editor-ui-module` 与 `--enable/--disable-sample-editor-ui-module`，module policy 可以从命令行覆盖 shell config。
- Editor UI Module Diagnostics Section 已接入：`EditorUiModuleRegistries` 记录 active module keys，Debug Controller 新增 `Editor UI Modules` 诊断 section，显示 active modules 和各 registry 的 section/provider 数量。
- Editor UI Module Profile Storage 已接入：新增 `EditorUiModuleProfile` / config schema / storage，`RuntimeProfileLoader` 从 `config/editor_ui_modules.local.ini` 加载默认 module policy，CLI 显式参数保持优先。
- Editor UI Module Profile Controls 已接入：`DebugControllerContext` 注入 `EditorUiModuleProfile` 与 profile path，`Editor UI Modules` section 复用 schema 绘制 core/sample module policy，并提供 save/reload local profile 按钮；active registries 仍按 startup policy 构建。
- Runtime Editor UI Module Reapply Boundary 已接入：Debug UI 通过 callback 请求 profile reapply，`RuntimeEditorLifecycleState` 在当前 UI frame 绘制结束后应用 pending policy 并安全重建 active registries；selection/edit transaction state 不随 registry rebuild 丢失。
- Editor UI Module Profile Controls Section Extraction 已接入：新增独立 `EditorUiModuleProfileControlsSection`，profile edit/save/reload/apply 从 diagnostics section 中移出；diagnostics section 只保留 active modules 和 registry count 展示。
- Editor UI Module Policy Diagnostics 已接入：新增 `EditorUiModulePolicyDiagnostics`，`RuntimeEditorLifecycleState` 记录 active/pending/last applied policy、request/apply 计数、registry build count 和 last apply rebuild 结果；Debug Controller 的 module diagnostics section 可直接观察 runtime reapply 状态。
- Editor Settings Section Registry 已接入：新增 `EditorSettingsSectionRegistry` 与 `EditorSettingsPanel`；Editor UI module profile controls 现在注册到 `editorSettingsSections`，Debug Controller 只通过 `editor-settings` 外壳统一绘制 settings sections。
- `tools\verify_pbr.ps1 -SkipBuild -DiscardCaptures` 已通过当前默认 34 个 PBR verification mode，包含 Engine lifecycle snapshot、`engine-world-scene-package` 与 `renderer-backend-registry-noop` mode。

## 下一阶段

当前最新修正：Editor Settings Section Registry 已接入后，module diagnostics 不只显示 active modules 和 registry count，也能显示 settings section count；Editor UI module profile controls 已从 Debug Controller 顶层迁入 `Editor Settings` 外壳，运行时 reapply 仍保持 frame-end 安全应用边界。

下一阶段建议继续推进系统化 UI/inspector 与 Engine runtime ownership：profile/settings 类中直接暴露 `visitEditableProperties(PropertyBuilder&)` 的边界已清完，render resource decoupling 也已阶段性收束。下一步建议把更多系统级设置入口迁入 `EditorSettingsSectionRegistry`，或为 sample/external editor module 增加 settings section 示例；当前不建议继续扩张 PBR pass。
