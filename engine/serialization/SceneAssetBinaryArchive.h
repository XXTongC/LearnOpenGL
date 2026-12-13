#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "engine/serialization/SceneAsset.h"

namespace GLengine
{
	namespace Serialization
	{
		// P4-3: compact, dependency-free binary archive for SceneAsset.
		// Designed for fast serialization/deserialization of large scenes (1k+
		// objects) with an FNV-1a 64-bit payload checksum to detect truncation or
		// corruption.
		class SceneAssetBinaryArchive
		{
		public:
			// v2 (P1-4) appends the [scene.generator.solar] and [scene.camera]
			// rig blocks after the unknown-section payload. Older archives are
			// rejected by the version check below; the text format stays the
			// durable, forward-compatible record.
			static constexpr uint32_t kFormatVersion = 2u;
			static constexpr std::size_t kMagicSize = 8u;

			static bool isBinaryHeader(const uint8_t* data, std::size_t size);
			static bool isBinaryFile(const std::string& path);

			static bool toBytes(
				const SceneAsset& asset,
				std::vector<uint8_t>& out,
				std::string* error = nullptr
			);

			static bool fromBytes(
				const std::vector<uint8_t>& bytes,
				SceneAsset& out,
				std::string* error = nullptr
			);

			static bool writeFile(
				const SceneAsset& asset,
				const std::string& path,
				std::string* error = nullptr
			);

			static bool readFile(
				const std::string& path,
				SceneAsset& out,
				std::string* error = nullptr
			);
		};
	}
}
