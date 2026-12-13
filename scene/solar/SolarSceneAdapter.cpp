#include "SolarSceneAdapter.h"

#include <cmath>
#include <string>

namespace GL_SOLAR
{
	SolarSystemBuildOptions buildOptionsFromDocument(
		const GLengine::Serialization::SceneAssetSolarGenerator& generator)
	{
		SolarSystemBuildOptions options{};
		options.realScale = generator.realScale;
		options.beltEnabled = generator.beltEnabled;
		options.beltDensity = generator.beltDensity;
		options.beltRadiusFactor = generator.beltRadiusFactor;
		options.beltWidthFactor = generator.beltWidthFactor;
		options.beltSeed = generator.beltSeed;
		options.beltCastShadows = generator.beltCastShadows;
		options.beltSizeFactor = generator.beltSizeFactor;
		return options;
	}

	GLengine::Serialization::SceneAssetSolarGenerator generatorFromBuildOptions(
		const SolarSystemBuildOptions& options)
	{
		GLengine::Serialization::SceneAssetSolarGenerator generator{};
		generator.realScale = options.realScale;
		generator.beltEnabled = options.beltEnabled;
		generator.beltDensity = options.beltDensity;
		generator.beltRadiusFactor = options.beltRadiusFactor;
		generator.beltWidthFactor = options.beltWidthFactor;
		generator.beltSeed = options.beltSeed;
		generator.beltCastShadows = options.beltCastShadows;
		generator.beltSizeFactor = options.beltSizeFactor;
		return generator;
	}

	GLengine::Serialization::SceneAssetCameraRig cameraRigFromOrbit(
		const OrbitCameraRig& rig,
		int focusIndex,
		float focusYawOffsetDegrees,
		float fov,
		float nearClip,
		float farClip)
	{
		GLengine::Serialization::SceneAssetCameraRig documentRig{};
		documentRig.mode = "orbit";
		documentRig.focus = focusIndex;
		documentRig.focusYawOffset = focusYawOffsetDegrees;
		documentRig.yaw = rig.yawDegrees;
		documentRig.pitch = rig.pitchDegrees;
		documentRig.distance = rig.distance;
		documentRig.fov = fov;
		documentRig.nearClip = nearClip;
		documentRig.farClip = farClip;
		return documentRig;
	}

	bool orbitFromCameraRig(
		const GLengine::Serialization::SceneAssetCameraRig& documentRig,
		OrbitCameraRig* outRig,
		int* outFocusIndex,
		float* outFocusYawOffsetDegrees)
	{
		if (outRig == nullptr || outFocusIndex == nullptr || outFocusYawOffsetDegrees == nullptr)
		{
			return false;
		}
		if (documentRig.mode != "orbit")
		{
			return false;
		}
		if (!std::isfinite(documentRig.yaw)
			|| !std::isfinite(documentRig.pitch)
			|| !std::isfinite(documentRig.distance)
			|| !std::isfinite(documentRig.focusYawOffset)
			|| documentRig.distance < 0.0f)
		{
			return false;
		}

		outRig->yawDegrees = documentRig.yaw;
		outRig->pitchDegrees = documentRig.pitch;
		outRig->distance = documentRig.distance;
		*outFocusIndex = documentRig.focus;
		*outFocusYawOffsetDegrees = documentRig.focusYawOffset;
		return true;
	}
}
