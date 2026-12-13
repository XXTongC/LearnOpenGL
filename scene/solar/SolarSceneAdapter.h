#pragma once

#include "engine/serialization/SceneAsset.h"
#include "scene/solar/OrbitCameraRig.h"
#include "scene/solar/SolarSystemScene.h"

namespace GL_SOLAR
{
	// P1-4: the document <-> builder bridge (save-system design 6.10).
	//
	// A generator-built scene must be reproducible: the document stores the
	// exact SolarSystemBuildOptions that produced it (including the belt seed
	// and the layout factors) plus the simulation clock, so loading re-runs the
	// builder instead of instancing thousands of transform nodes.
	SolarSystemBuildOptions buildOptionsFromDocument(
		const GLengine::Serialization::SceneAssetSolarGenerator& generator);

	// Inverse of buildOptionsFromDocument for the fields the builder owns.
	GLengine::Serialization::SceneAssetSolarGenerator generatorFromBuildOptions(
		const SolarSystemBuildOptions& options);

	// P1-4: [scene.camera] holds the orbit-rig state (focus body + spherical
	// angles + distance), not a camera object. fov/near/far come from the live
	// camera so a reload restores the projection too.
	GLengine::Serialization::SceneAssetCameraRig cameraRigFromOrbit(
		const OrbitCameraRig& rig,
		int focusIndex,
		float focusYawOffsetDegrees,
		float fov,
		float nearClip,
		float farClip);

	// Applies a parsed rig back onto the orbit state. Returns false for an
	// unknown mode or a non-finite angle/distance; |outRig| keeps the min/max
	// distance limits the caller configured.
	bool orbitFromCameraRig(
		const GLengine::Serialization::SceneAssetCameraRig& documentRig,
		OrbitCameraRig* outRig,
		int* outFocusIndex,
		float* outFocusYawOffsetDegrees);
}
