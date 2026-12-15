#pragma once

#include <cstdint>
#include <string>

#include "../engine/serialization/SceneAssetWorldBuilder.h"

namespace GLframework
{
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	using GLengine::Serialization::LoadPolicy;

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
		std::uint64_t generation{ 0 };
		std::string error{};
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

	// 把运行时相机同步进文档的 camera 段；无相机时补一条默认相机记录。
	bool captureCameraIntoDocument(
		GLframework::AppRuntimeContext& context,
		GLengine::Serialization::SceneAsset& asset
	);

	// 读取运行时相机到 scene camera 值（不改文档）；运行时无相机时返回 false。
	bool describeRuntimeCamera(
		const GLframework::AppRuntimeContext& context,
		GLengine::Serialization::SceneAssetCamera& out
	);

	// 把文档里的相机姿态应用到运行时相机；文档没有相机时复位到默认 overview 姿态。
	bool applyDocumentCamera(
		const GLengine::Serialization::SceneAsset& asset,
		GLframework::AppRuntimeContext& context
	);

	// 用文档重建引擎 World；replaceRenderScene 为真时再用 WorldSceneBuilder 重建渲染 Scene。
	SceneDocumentReloadStats reloadSceneFromDocument(
		GLframework::AppRuntimeContext& context,
		const GLengine::Serialization::SceneAsset& asset,
		bool replaceRenderScene,
		LoadPolicy policy = LoadPolicy::EditorStrict
	);
}
