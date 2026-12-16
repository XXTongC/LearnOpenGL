#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../engine/serialization/SceneAssetWorldBuilder.h"

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GLengine
{
	class World;
}

namespace GL_EDITOR
{
	class EditCommandStack;
	class EditTransactionLog;
	struct SelectionContext;
}

namespace GL_RUNTIME
{
	using GLengine::Serialization::LoadPolicy;

	// ISS-W03: one document light row and whether it currently occupies a render
	// input slot. `reason` is empty for the active row and names why the row is
	// kept but not shaded otherwise (occupied-by-<id>, capacity-exceeded,
	// missing-light, type-mismatch, invalid-id, duplicate-id, unsupported-class).
	struct DocumentLightSlot
	{
		int id{ 0 };
		std::string kind{};
		bool active{ false };
		std::string reason{};
	};

	// ISS-W03: the actual render inputs derived from a document's light rows.
	struct DocumentLightProjectionStats
	{
		bool defaultsCaptured{ false };
		int directionalRowCount{ 0 };
		int activeDirectionalId{ 0 };
		bool directionalFromDocument{ false };
		int pointRowCount{ 0 };
		int pointCapacity{ 0 };
		int forwardPointCapacity{ 0 };
		int deferredPointCapacity{ 0 };
		std::vector<int> activePointIds{};
		bool pointLightsFromDocument{ false };
		std::vector<DocumentLightSlot> slots{};
		std::string diagnostic{};
	};

	// 保存/加载后场景重建与相机复位的统计结果（P3-4 / AC-3）。
	struct SceneDocumentReloadStats
	{
		bool ok{ false };
		bool renderSceneRebuilt{ false };
		bool cameraApplied{ false };
		// F2-8 post-commit lifecycle evidence (design 02 §9.1 C): the previous
		// world was ended and released before the adopted world was beginPlay'ed,
		// and the concrete generation advanced exactly once for this commit.
		bool previousWorldEnded{ false };
		bool newWorldPlaying{ false };
		bool oldWorldReleased{ false };
		bool engineInitialized{ false };
		bool previousWorldPresent{ false };
		// ISS-W03: document light rows projected onto the runtime light rig.
		bool lightsApplied{ false };
		int activeDirectionalId{ 0 };
		std::vector<int> activePointIds{};
		std::uint64_t generation{ 0 };
		std::string error{};
		// W6 (world-authority V09/V12): session receipt carried over from the
		// reload transaction. `committedWithWarning` / `quarantineRequired` mean
		// the swap happened but the post-commit phase threw; `staleRejected` /
		// `duplicateCommit` mean the candidate was not exchanged at all.
		bool cameraPlanned{ false };
		bool lightsPlanned{ false };
		bool committedWithWarning{ false };
		bool quarantineRequired{ false };
		bool staleRejected{ false };
		bool duplicateCommit{ false };
		std::string warning{};
		int documentObjects{ 0 };
		int documentLights{ 0 };
		int documentCameras{ 0 };
		int documentMeshes{ 0 };
		int actors{ 0 };
		int worldMeshes{ 0 };
		int worldLights{ 0 };
		int worldCameras{ 0 };
		int sceneObjects{ 0 };
		int sceneRoots{ 0 };
	};

	// ISS-W04: 把运行时相机姿态写回文档绑定的相机行（加载时绑定的首行）。
	// 未绑定、绑定行已不存在或绑定行挂在变换父节点下（局部到世界不等价）时
	// 不写任何行并返回 false；普通保存绝不隐式创建相机行。行的 aspect 字段
	// 来自文档而非运行时显示宽高比（窗口缩放只改显示），其余姿态字段写回。
	bool captureCameraIntoDocument(
		GLframework::AppRuntimeContext& context,
		GLengine::Serialization::SceneAsset& asset
	);

	// 读取运行时相机到 scene camera 值（不改文档）；运行时无相机时返回 false。
	bool describeRuntimeCamera(
		const GLframework::AppRuntimeContext& context,
		GLengine::Serialization::SceneAssetCamera& out
	);

	// ISS-W04: 返回运行时视口相机当前绑定的文档相机行；未绑定时返回 nullptr。
	const GLengine::Serialization::SceneAssetCamera* findBoundCameraRow(
		const GLengine::Serialization::SceneAsset& asset,
		const GLframework::AppRuntimeContext& context
	);

	// ISS-W04: 该相机行的持久化字段是否就是运行时视口姿态（无父变换介于其间）。
	// 挂在变换父节点下的行保留原文档字段与既有展示，视口浏览不写它。
	bool cameraRowDrivesViewportPose(
		const GLengine::Serialization::SceneAssetCamera& row
	);

	// 把文档里的相机姿态应用到运行时相机；文档没有相机时复位到默认 overview 姿态。
	// 应用首行后把视口相机绑定到该行身份（行号 + 持久标识）；无相机时解除绑定。
	bool applyDocumentCamera(
		const GLengine::Serialization::SceneAsset& asset,
		GLframework::AppRuntimeContext& context
	);

	// ISS-W03: 用文档灯光行决定实际渲染输入。存在文档方向光时最小有效行 ID 占用
	// 唯一方向光槽；点光按稳定行号排序占满实际渲染容量，超额行保留并诊断；
	// 某类文档灯全部不存在/无效/被删除时恢复该类原场景默认配置。
	// `world` 为空时使用 context.engineAttachments.engineWorld（验证可传入隔离世界）。
	bool applyDocumentLights(
		const GLengine::Serialization::SceneAsset& asset,
		GLframework::AppRuntimeContext& context,
		GLengine::World* world = nullptr,
		DocumentLightProjectionStats* outStats = nullptr
	);

	// ISS-W03: 一行诊断文本：实际槽位、容量与未参与绘制的行及原因。
	std::string describeDocumentLightProjection(const DocumentLightProjectionStats& stats);

	// A07: 已提交态渲染投影。渲染侧入参（灯光槽位、方向光/点光选择）只从
	// 已提交文档行 + 已提交 World 组件重新计算；相机只在视口已绑定到文档行
	// 时把该行姿态镜像给运行时相机，绝不因逐帧投影重新绑定/复位视图（浏览
	// 只影响视图）。编辑器每帧 renderUi 末尾调用，真实命令 apply/undo/redo
	// 修改 World 后下一帧渲染即与已提交状态一致，保存不再是唯一同步点。
	bool projectCommittedRenderState(
		GLframework::AppRuntimeContext& context,
		const GLengine::Serialization::SceneAsset& asset,
		GLengine::World* world = nullptr,
		DocumentLightProjectionStats* outLights = nullptr
	);
	// A07: 真实编辑器帧的已提交态渲染投影入口。renderUi 每帧调用本函数；
	// 验证通过同一入口重放，避免验证只测函数本体而漏掉接线。
	bool applyEditorCommittedRenderState(
		GLframework::AppRuntimeContext& context,
		const GLengine::Serialization::SceneAsset& asset,
		GLengine::World* world = nullptr,
		DocumentLightProjectionStats* outLights = nullptr
	);

	// 用文档重建引擎 World；replaceRenderScene 为真时再用 WorldSceneBuilder 重建渲染 Scene。
	SceneDocumentReloadStats reloadSceneFromDocument(
		GLframework::AppRuntimeContext& context,
		const GLengine::Serialization::SceneAsset& asset,
		bool replaceRenderScene,
		LoadPolicy policy = LoadPolicy::EditorStrict
	);

	// A02: verification-only hooks around the editor adoption path. Empty in
	// production. `lifecycle` observes "beforeEndPlay" / "afterEndPlay" /
	// "beforeBeginPlay" / "afterBeginPlay" of the reload transaction;
	// `afterPrepare` runs at the start of commit, after prepare recorded the
	// expected session stamp and before it is validated, so a scenario can
	// mutate the live session to force the StaleCommit rollback path.
	struct EditorReloadVerificationHooks
	{
		std::function<void(const char*)> lifecycle{};
		std::function<void()> afterPrepare{};
	};
	void setEditorReloadVerificationHooks(EditorReloadVerificationHooks hooks);
	EditorReloadVerificationHooks& editorReloadVerificationHooks();

	// A02: the live editor session a document adoption belongs to. The stamp is
	// the shared document generation combined with both edit histories, so any
	// edit, undo/redo, reload or replace that happens between prepare and commit
	// makes the prepared candidate stale.
	struct EditorSessionHistorySource
	{
		const GL_EDITOR::EditCommandStack* commands{ nullptr };
		const GL_EDITOR::EditTransactionLog* transactions{ nullptr };
		GL_EDITOR::SelectionContext* selection{ nullptr };
	};

	// A02: production adoption path used by the editor's adopt hook and by the
	// session verification. reloadSceneFromDocument() plus the session stamp
	// provider, the generation-advance binding of the selection, and the
	// verification hooks when installed.
	SceneDocumentReloadStats reloadEditorSceneFromDocument(
		GLframework::AppRuntimeContext& context,
		const GLengine::Serialization::SceneAsset& asset,
		const EditorSessionHistorySource& session,
		bool replaceRenderScene = true
	);
}
