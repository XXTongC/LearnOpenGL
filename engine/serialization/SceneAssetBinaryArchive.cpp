#include "engine/serialization/SceneAssetBinaryArchive.h"

#include <cstring>
#include <fstream>
#include <limits>

namespace
{
	constexpr uint8_t kMagic[8] = { 'T', 'X', '2', 'S', 'B', 'I', 'N', 0 };
	constexpr std::size_t kHeaderSize = 8u + 4u + 4u + 4u + 8u + 8u; // 36 bytes
	// ISS-E41 / F6-6: set when the trailing trailer carries the E41 extensions
	// (always-present component block, explicit identity table, [scene.ids]
	// high-water marks). Archives without the flag keep the legacy layout byte
	// for byte.
	constexpr uint32_t kFlagExtendedTrailer = 1u;

	bool fail(std::string* error, const std::string& message)
	{
		if (error != nullptr)
		{
			*error = message;
		}
		return false;
	}

	uint64_t fnv1a64(const uint8_t* data, std::size_t size)
	{
		uint64_t hash = 1469598103934665603ULL;
		for (std::size_t i = 0; i < size; ++i)
		{
			hash ^= static_cast<uint64_t>(data[i]);
			hash *= 1099511628211ULL;
		}
		return hash;
	}

	class BinaryWriter
	{
	public:
		explicit BinaryWriter(std::vector<uint8_t>& buffer)
			: mBuffer(buffer)
		{
		}

		void writeU8(uint8_t value)
		{
			mBuffer.push_back(value);
		}

		void writeBool(bool value)
		{
			writeU8(value ? 1u : 0u);
		}

		void writeU32(uint32_t value)
		{
			mBuffer.push_back(static_cast<uint8_t>(value & 0xFFu));
			mBuffer.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
			mBuffer.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
			mBuffer.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));
		}

		void writeI32(int32_t value)
		{
			writeU32(static_cast<uint32_t>(value));
		}

		void writeU64(uint64_t value)
		{
			for (int shift = 0; shift < 64; shift += 8)
			{
				mBuffer.push_back(static_cast<uint8_t>((value >> shift) & 0xFFu));
			}
		}

		void writeF32(float value)
		{
			uint32_t bits = 0u;
			static_assert(sizeof(float) == sizeof(uint32_t), "IEEE-754 32-bit float required");
			std::memcpy(&bits, &value, sizeof(bits));
			writeU32(bits);
		}

		void writeVec3(const GLengine::Vector3& value)
		{
			writeF32(value.x);
			writeF32(value.y);
			writeF32(value.z);
		}

		void writeString(const std::string& value)
		{
			writeU32(static_cast<uint32_t>(value.size()));
			if (!value.empty())
			{
				const auto* begin = reinterpret_cast<const uint8_t*>(value.data());
				mBuffer.insert(mBuffer.end(), begin, begin + value.size());
			}
		}

		void writePropertyBag(const GLengine::Serialization::PropertyBag& bag)
		{
			using GLengine::Serialization::PropertyKind;
			const auto& entries = bag.entries();
			writeU32(static_cast<uint32_t>(entries.size()));
			for (const auto& entry : entries)
			{
				writeString(entry.first);
				const auto& v = entry.second;
				writeU8(static_cast<uint8_t>(v.kind));
				switch (v.kind)
				{
				case PropertyKind::Bool:
					writeBool(v.b);
					break;
				case PropertyKind::Int:
					writeI32(static_cast<int32_t>(v.i));
					break;
				case PropertyKind::Float:
					writeF32(v.f);
					break;
				case PropertyKind::Vec3:
				case PropertyKind::Color3:
					writeVec3(v.v);
					break;
				case PropertyKind::String:
				case PropertyKind::Enum:
				case PropertyKind::AssetRef:
					writeString(v.s);
					break;
				case PropertyKind::ObjectRef:
					writeU64(v.ref);
					break;
				case PropertyKind::StringList:
					writeU32(static_cast<uint32_t>(v.strings.size()));
					for (const std::string& item : v.strings)
					{
						writeString(item);
					}
					break;
				case PropertyKind::Struct:
					writeString(v.s);
					break;
				}
			}
		}

	private:
		std::vector<uint8_t>& mBuffer;
	};

	class BinaryReader
	{
	public:
		BinaryReader(const uint8_t* data, std::size_t size)
			: mData(data)
			, mSize(size)
		{
		}

		std::size_t remaining() const { return mSize - mOffset; }

		bool readU8(uint8_t& out)
		{
			if (remaining() < 1u) { return false; }
			out = mData[mOffset++];
			return true;
		}

		bool readBool(bool& out)
		{
			uint8_t raw = 0u;
			if (!readU8(raw) || raw > 1u) { return false; }
			out = (raw != 0u);
			return true;
		}

		bool readU32(uint32_t& out)
		{
			if (remaining() < 4u) { return false; }
			out = static_cast<uint32_t>(mData[mOffset])
				| (static_cast<uint32_t>(mData[mOffset + 1]) << 8)
				| (static_cast<uint32_t>(mData[mOffset + 2]) << 16)
				| (static_cast<uint32_t>(mData[mOffset + 3]) << 24);
			mOffset += 4u;
			return true;
		}

		bool readI32(int32_t& out)
		{
			uint32_t raw = 0u;
			if (!readU32(raw)) { return false; }
			out = static_cast<int32_t>(raw);
			return true;
		}

		bool readU64(uint64_t& out)
		{
			if (remaining() < 8u) { return false; }
			out = 0u;
			for (int i = 0; i < 8; ++i)
			{
				out |= static_cast<uint64_t>(mData[mOffset + i]) << (i * 8);
			}
			mOffset += 8u;
			return true;
		}

		bool readF32(float& out)
		{
			uint32_t bits = 0u;
			if (!readU32(bits)) { return false; }
			std::memcpy(&out, &bits, sizeof(out));
			return true;
		}

		bool readVec3(GLengine::Vector3& out)
		{
			return readF32(out.x) && readF32(out.y) && readF32(out.z);
		}

		bool readString(std::string& out)
		{
			uint32_t len = 0u;
			if (!readU32(len) || len > remaining()) { return false; }
			out.assign(reinterpret_cast<const char*>(mData + mOffset), len);
			mOffset += len;
			return true;
		}

		bool readPropertyBag(GLengine::Serialization::PropertyBag& bag)
		{
			using GLengine::Serialization::PropertyKind;
			uint32_t count = 0u;
			if (!readU32(count) || count > remaining()) { return false; }
			bag.clear();
			for (uint32_t i = 0; i < count; ++i)
			{
				std::string name;
				uint8_t kindRaw = 0u;
				if (!readString(name) || !readU8(kindRaw))
				{
					return false;
				}
				if (kindRaw > static_cast<uint8_t>(PropertyKind::Struct))
				{
					return false;
				}
				const auto kind = static_cast<PropertyKind>(kindRaw);
				switch (kind)
				{
				case PropertyKind::Bool:
				{
					bool b = false;
					if (!readBool(b)) { return false; }
					bag.setBool(name, b);
					break;
				}
				case PropertyKind::Int:
				{
					int32_t v = 0;
					if (!readI32(v)) { return false; }
					bag.setInt(name, static_cast<int>(v));
					break;
				}
				case PropertyKind::Float:
				{
					float v = 0.0f;
					if (!readF32(v)) { return false; }
					bag.setFloat(name, v);
					break;
				}
				case PropertyKind::Vec3:
				{
					GLengine::Vector3 v{};
					if (!readVec3(v)) { return false; }
					bag.setVec3(name, v);
					break;
				}
				case PropertyKind::Color3:
				{
					GLengine::Vector3 v{};
					if (!readVec3(v)) { return false; }
					bag.setColor3(name, v);
					break;
				}
				case PropertyKind::String:
				{
					std::string s;
					if (!readString(s)) { return false; }
					bag.setString(name, s);
					break;
				}
				case PropertyKind::Enum:
				{
					std::string s;
					if (!readString(s)) { return false; }
					bag.setEnum(name, s);
					break;
				}
				case PropertyKind::AssetRef:
				{
					std::string s;
					if (!readString(s)) { return false; }
					bag.setAssetRef(name, s);
					break;
				}
				case PropertyKind::ObjectRef:
				{
					uint64_t ref = 0u;
					if (!readU64(ref)) { return false; }
					bag.setObjectRef(name, ref);
					break;
				}
				case PropertyKind::StringList:
				{
					uint32_t itemCount = 0u;
					if (!readU32(itemCount) || itemCount > remaining()) { return false; }
					std::vector<std::string> items;
					items.reserve(itemCount);
					for (uint32_t j = 0; j < itemCount; ++j)
					{
						std::string item;
						if (!readString(item)) { return false; }
						items.push_back(std::move(item));
					}
					bag.setStringList(name, items);
					break;
				}
				case PropertyKind::Struct:
				{
					std::string s;
					if (!readString(s)) { return false; }
					bag.setString(name, s);
					break;
				}
				}
			}
			return true;
		}

	private:
		const uint8_t* mData{ nullptr };
		std::size_t mSize{ 0u };
		std::size_t mOffset{ 0u };
	};
}

namespace GLengine
{
	namespace Serialization
	{
		bool SceneAssetBinaryArchive::isBinaryHeader(const uint8_t* data, std::size_t size)
		{
			return data != nullptr && size >= kMagicSize && std::memcmp(data, kMagic, kMagicSize) == 0;
		}

		bool SceneAssetBinaryArchive::isBinaryFile(const std::string& path)
		{
			std::ifstream stream(path, std::ios::binary);
			if (!stream)
			{
				return false;
			}
			uint8_t header[kMagicSize]{};
			stream.read(reinterpret_cast<char*>(header), static_cast<std::streamsize>(kMagicSize));
			return stream.gcount() == static_cast<std::streamsize>(kMagicSize) && isBinaryHeader(header, kMagicSize);
		}

		bool SceneAssetBinaryArchive::toBytes(
			const SceneAsset& asset,
			std::vector<uint8_t>& out,
			std::string* error
		)
		{
			std::vector<uint8_t> payload;
			payload.reserve(256u + asset.objects.size() * 96u + asset.geometries.size() * 48u + asset.materials.size() * 64u);
			BinaryWriter writer(payload);

			writer.writeString(asset.schema);
			writer.writeString(asset.id.empty() ? std::string("0") : asset.id);
			writer.writeString(asset.mode);
			writer.writeString(asset.name);
			writer.writeString(asset.generator);
			writer.writeString(asset.generatorVersion);
			writer.writePropertyBag(asset.settings);

			writer.writeU32(static_cast<uint32_t>(asset.geometries.size()));
			for (const SceneAssetGeometry& geo : asset.geometries)
			{
				writer.writeI32(geo.id);
				writer.writeU8(static_cast<uint8_t>(geo.source.kind));
				writer.writeF32(geo.source.a);
				writer.writeF32(geo.source.b);
				writer.writeF32(geo.source.c);
				writer.writeI32(geo.source.intA);
				writer.writeI32(geo.source.intB);
				writer.writeU32(geo.source.seed);
				writer.writeF32(geo.source.lumpiness);
				writer.writeString(geo.source.path);
			}

			writer.writeU32(static_cast<uint32_t>(asset.materials.size()));
			for (const SceneAssetMaterial& mat : asset.materials)
			{
				writer.writeI32(mat.id);
				writer.writeString(mat.className);
				writer.writeString(mat.name);
				writer.writePropertyBag(mat.parameters);
			}

			writer.writeU32(static_cast<uint32_t>(asset.lights.size()));
			for (const SceneAssetLight& light : asset.lights)
			{
				writer.writeI32(light.id);
				writer.writeString(light.className);
				writer.writeString(light.name);
				writer.writeI32(light.parent);
				writer.writeVec3(light.position);
				writer.writeVec3(light.rotation);
				writer.writeVec3(light.color);
				writer.writeF32(light.intensity);
				writer.writeF32(light.specularIntensity);
				writer.writeF32(light.k0);
				writer.writeF32(light.k1);
				writer.writeF32(light.k2);
				writer.writeBool(light.castShadow);
			}

			writer.writeU32(static_cast<uint32_t>(asset.cameras.size()));
			for (const SceneAssetCamera& cam : asset.cameras)
			{
				writer.writeI32(cam.id);
				writer.writeString(cam.className);
				writer.writeString(cam.name);
				writer.writeI32(cam.parent);
				writer.writeVec3(cam.position);
				writer.writeVec3(cam.up);
				writer.writeVec3(cam.right);
				writer.writeF32(cam.fov);
				writer.writeF32(cam.aspect);
				writer.writeF32(cam.nearClip);
				writer.writeF32(cam.farClip);
			}

			writer.writeU32(static_cast<uint32_t>(asset.assets.size()));
			for (const SceneAssetAssetManifest& entry : asset.assets)
			{
				writer.writeI32(entry.id);
				writer.writeString(entry.kind);
				writer.writeString(entry.path);
				writer.writeString(entry.handle);
				writer.writeString(entry.hash);
			}

			writer.writeU32(static_cast<uint32_t>(asset.objects.size()));
			for (const SceneAssetObject& obj : asset.objects)
			{
				writer.writeI32(obj.id);
				writer.writeString(obj.className);
				writer.writeString(obj.name);
				writer.writeI32(obj.parent);
				writer.writeVec3(obj.position);
				writer.writeVec3(obj.rotation);
				writer.writeVec3(obj.scale);
				writer.writeBool(obj.castShadow);
				writer.writeI32(obj.geometry);
				writer.writeI32(obj.material);
			}

			writer.writeU32(static_cast<uint32_t>(asset.unknownSections.size()));
			for (const std::string& section : asset.unknownSections)
			{
				writer.writeString(section);
			}

			// P1-4: generator parameters + orbit rig (format v2).
			const SceneAssetSolarGenerator& solar = asset.solarGenerator;
			writer.writeBool(asset.hasSolarGenerator);
			writer.writeBool(solar.realScale);
			writer.writeF32(solar.timeScale);
			writer.writeF32(solar.orbitSpacing);
			writer.writeF32(solar.orbitRadiusScale);
			writer.writeF32(solar.simTime);
			writer.writeBool(solar.beltEnabled);
			writer.writeF32(solar.beltDensity);
			writer.writeF32(solar.beltRadiusFactor);
			writer.writeF32(solar.beltWidthFactor);
			writer.writeU32(solar.beltSeed);
			writer.writeF32(solar.beltSizeFactor);
			writer.writeBool(solar.beltCastShadows);

			const SceneAssetCameraRig& rig = asset.cameraRig;
			writer.writeBool(asset.hasCameraRig);
			writer.writeString(rig.mode);
			writer.writeString(rig.targetNode);
			writer.writeI32(rig.focus);
			writer.writeF32(rig.focusYawOffset);
			writer.writeF32(rig.yaw);
			writer.writeF32(rig.pitch);
			writer.writeF32(rig.distance);
			writer.writeF32(rig.fov);
			writer.writeF32(rig.nearClip);
			writer.writeF32(rig.farClip);

			// ISS-E39: optional non-root component block. Only written when the
			// document actually carries components, so component-less archives keep
			// their exact byte layout and older archives remain readable.
			// ISS-E41 / F6-6: rows whose persistent ids deviate from the legacy
			// derivation travel in a trailing identity table; when that table is
			// present the component block is always written (possibly empty) so the
			// reader can tell the two layouts apart.
			struct ExplicitIdentity
			{
				uint8_t kind{ 0u }; // 0 object, 1 light, 2 camera
				int id{ 0 };
				std::string actorPersistentId;
				std::string rootPersistentId;
			};
			const auto explicitText = [](const std::string& value, const std::string& derived)
			{
				return value.empty() || value == derived ? std::string{} : value;
			};
			std::vector<ExplicitIdentity> identities;
			for (const SceneAssetObject& object : asset.objects)
			{
				ExplicitIdentity entry{ 0u, object.id,
					explicitText(object.actorPersistentId, defaultSceneAssetActorPersistentId("object", object.id)),
					explicitText(object.rootPersistentId, defaultSceneAssetRootPersistentId("object", object.id)) };
				if (!entry.actorPersistentId.empty() || !entry.rootPersistentId.empty())
				{
					identities.push_back(std::move(entry));
				}
			}
			for (const SceneAssetLight& light : asset.lights)
			{
				ExplicitIdentity entry{ 1u, light.id,
					explicitText(light.actorPersistentId, defaultSceneAssetActorPersistentId("light", light.id)),
					explicitText(light.rootPersistentId, defaultSceneAssetRootPersistentId("light", light.id)) };
				if (!entry.actorPersistentId.empty() || !entry.rootPersistentId.empty())
				{
					identities.push_back(std::move(entry));
				}
			}
			for (const SceneAssetCamera& camera : asset.cameras)
			{
				ExplicitIdentity entry{ 2u, camera.id,
					explicitText(camera.actorPersistentId, defaultSceneAssetActorPersistentId("camera", camera.id)),
					explicitText(camera.rootPersistentId, defaultSceneAssetRootPersistentId("camera", camera.id)) };
				if (!entry.actorPersistentId.empty() || !entry.rootPersistentId.empty())
				{
					identities.push_back(std::move(entry));
				}
			}
			// ISS-E41 / F6-6: the trailer is written whenever the document carries
			// explicit identities or [scene.ids] marks; it then always starts with
			// the component block (possibly empty), followed by the identity table
			// and the three id high-water marks.
			const bool extendedTrailer = !identities.empty() || asset.hasIds;
			if (extendedTrailer || !asset.components.empty())
			{
				writer.writeU32(static_cast<uint32_t>(asset.components.size()));
				for (const SceneAssetComponent& component : asset.components)
				{
					writer.writeString(component.ownerKind);
					writer.writeI32(component.ownerId);
					writer.writeString(component.persistentId);
					writer.writeString(component.parentPersistentId);
					writer.writeString(component.name);
					writer.writeVec3(component.position);
					writer.writeVec3(component.rotation);
					writer.writeVec3(component.scale);
				}
			}
			if (extendedTrailer)
			{
				writer.writeU32(static_cast<uint32_t>(identities.size()));
				for (const ExplicitIdentity& entry : identities)
				{
					writer.writeU8(entry.kind);
					writer.writeI32(entry.id);
					writer.writeString(entry.actorPersistentId);
					writer.writeString(entry.rootPersistentId);
				}
				writer.writeI32(asset.ids.nextObject);
				writer.writeI32(asset.ids.nextLight);
				writer.writeI32(asset.ids.nextCamera);
			}

			const uint64_t payloadChecksum = fnv1a64(payload.data(), payload.size());

			out.clear();
			out.reserve(kHeaderSize + payload.size());
			out.insert(out.end(), kMagic, kMagic + kMagicSize);
			BinaryWriter headerWriter(out);
			headerWriter.writeU32(kFormatVersion);
			headerWriter.writeU32(static_cast<uint32_t>(asset.version));
			headerWriter.writeU32(extendedTrailer ? kFlagExtendedTrailer : 0u); // flags
			headerWriter.writeU64(static_cast<uint64_t>(payload.size()));
			headerWriter.writeU64(payloadChecksum);
			out.insert(out.end(), payload.begin(), payload.end());

			if (error != nullptr)
			{
				error->clear();
			}
			return true;
		}

		bool SceneAssetBinaryArchive::fromBytes(
			const std::vector<uint8_t>& bytes,
			SceneAsset& out,
			std::string* error
		)
		{
			if (bytes.size() < kHeaderSize)
			{
				return fail(error, "binary scene archive truncated before header");
			}
			if (!isBinaryHeader(bytes.data(), bytes.size()))
			{
				return fail(error, "invalid binary scene archive magic");
			}

			BinaryReader headerReader(bytes.data() + kMagicSize, kHeaderSize - kMagicSize);
			uint32_t formatVersion = 0u;
			uint32_t sceneVersion = 0u;
			uint32_t flags = 0u;
			uint64_t payloadSize = 0u;
			uint64_t expectedChecksum = 0u;
			if (!headerReader.readU32(formatVersion)
				|| !headerReader.readU32(sceneVersion)
				|| !headerReader.readU32(flags)
				|| !headerReader.readU64(payloadSize)
				|| !headerReader.readU64(expectedChecksum))
			{
				return fail(error, "failed to decode binary scene archive header");
			}

			if (formatVersion != kFormatVersion)
			{
				return fail(error, "unsupported binary scene format version " + std::to_string(formatVersion));
			}
			if (sceneVersion != static_cast<uint32_t>(SceneAsset::kVersion))
			{
				return fail(error, "unsupported binary scene asset version " + std::to_string(sceneVersion));
			}
			if ((flags & ~kFlagExtendedTrailer) != 0u)
			{
				return fail(error, "unsupported binary scene archive flags " + std::to_string(flags));
			}
			const bool extendedTrailer = (flags & kFlagExtendedTrailer) != 0u;
			if (payloadSize != static_cast<uint64_t>(bytes.size() - kHeaderSize))
			{
				return fail(error, "binary scene archive payload size mismatch");
			}

			const uint8_t* payloadData = bytes.data() + kHeaderSize;
			const uint64_t actualChecksum = fnv1a64(payloadData, static_cast<std::size_t>(payloadSize));
			if (actualChecksum != expectedChecksum)
			{
				return fail(error, "binary scene archive checksum mismatch");
			}

			BinaryReader reader(payloadData, static_cast<std::size_t>(payloadSize));
			SceneAsset asset;
			asset.version = static_cast<int>(sceneVersion);

			if (!reader.readString(asset.schema)
				|| !reader.readString(asset.id)
				|| !reader.readString(asset.mode)
				|| !reader.readString(asset.name)
				|| !reader.readString(asset.generator)
				|| !reader.readString(asset.generatorVersion)
				|| !reader.readPropertyBag(asset.settings))
			{
				return fail(error, "failed to decode binary scene header/settings");
			}
			if (asset.schema != "engine.scene")
			{
				return fail(error, "invalid scene schema '" + asset.schema + "' in binary archive");
			}

			uint32_t geoCount = 0u;
			if (!reader.readU32(geoCount) || geoCount > reader.remaining())
			{
				return fail(error, "invalid geometry count in binary archive");
			}
			asset.geometries.reserve(geoCount);
			for (uint32_t i = 0; i < geoCount; ++i)
			{
				SceneAssetGeometry geo;
				uint8_t kindRaw = 0u;
				if (!reader.readI32(geo.id)
					|| !reader.readU8(kindRaw)
					|| kindRaw > static_cast<uint8_t>(GeometryKind::Loaded)
					|| !reader.readF32(geo.source.a)
					|| !reader.readF32(geo.source.b)
					|| !reader.readF32(geo.source.c)
					|| !reader.readI32(geo.source.intA)
					|| !reader.readI32(geo.source.intB)
					|| !reader.readU32(geo.source.seed)
					|| !reader.readF32(geo.source.lumpiness)
					|| !reader.readString(geo.source.path))
				{
					return fail(error, "failed to decode geometry entry in binary archive");
				}
				geo.source.kind = static_cast<GeometryKind>(kindRaw);
				asset.geometries.push_back(std::move(geo));
			}

			uint32_t matCount = 0u;
			if (!reader.readU32(matCount) || matCount > reader.remaining())
			{
				return fail(error, "invalid material count in binary archive");
			}
			asset.materials.reserve(matCount);
			for (uint32_t i = 0; i < matCount; ++i)
			{
				SceneAssetMaterial mat;
				if (!reader.readI32(mat.id)
					|| !reader.readString(mat.className)
					|| !reader.readString(mat.name)
					|| !reader.readPropertyBag(mat.parameters))
				{
					return fail(error, "failed to decode material entry in binary archive");
				}
				asset.materials.push_back(std::move(mat));
			}

			uint32_t lightCount = 0u;
			if (!reader.readU32(lightCount) || lightCount > reader.remaining())
			{
				return fail(error, "invalid light count in binary archive");
			}
			asset.lights.reserve(lightCount);
			for (uint32_t i = 0; i < lightCount; ++i)
			{
				SceneAssetLight light;
				if (!reader.readI32(light.id)
					|| !reader.readString(light.className)
					|| !reader.readString(light.name)
					|| !reader.readI32(light.parent)
					|| !reader.readVec3(light.position)
					|| !reader.readVec3(light.rotation)
					|| !reader.readVec3(light.color)
					|| !reader.readF32(light.intensity)
					|| !reader.readF32(light.specularIntensity)
					|| !reader.readF32(light.k0)
					|| !reader.readF32(light.k1)
					|| !reader.readF32(light.k2)
					|| !reader.readBool(light.castShadow))
				{
					return fail(error, "failed to decode light entry in binary archive");
				}
				asset.lights.push_back(std::move(light));
			}

			uint32_t camCount = 0u;
			if (!reader.readU32(camCount) || camCount > reader.remaining())
			{
				return fail(error, "invalid camera count in binary archive");
			}
			asset.cameras.reserve(camCount);
			for (uint32_t i = 0; i < camCount; ++i)
			{
				SceneAssetCamera cam;
				if (!reader.readI32(cam.id)
					|| !reader.readString(cam.className)
					|| !reader.readString(cam.name)
					|| !reader.readI32(cam.parent)
					|| !reader.readVec3(cam.position)
					|| !reader.readVec3(cam.up)
					|| !reader.readVec3(cam.right)
					|| !reader.readF32(cam.fov)
					|| !reader.readF32(cam.aspect)
					|| !reader.readF32(cam.nearClip)
					|| !reader.readF32(cam.farClip))
				{
					return fail(error, "failed to decode camera entry in binary archive");
				}
				asset.cameras.push_back(std::move(cam));
			}

			uint32_t assetCount = 0u;
			if (!reader.readU32(assetCount) || assetCount > reader.remaining())
			{
				return fail(error, "invalid asset manifest count in binary archive");
			}
			asset.assets.reserve(assetCount);
			for (uint32_t i = 0; i < assetCount; ++i)
			{
				SceneAssetAssetManifest entry;
				if (!reader.readI32(entry.id)
					|| !reader.readString(entry.kind)
					|| !reader.readString(entry.path)
					|| !reader.readString(entry.handle)
					|| !reader.readString(entry.hash))
				{
					return fail(error, "failed to decode asset manifest entry in binary archive");
				}
				asset.assets.push_back(std::move(entry));
			}

			uint32_t objCount = 0u;
			if (!reader.readU32(objCount) || objCount > reader.remaining())
			{
				return fail(error, "invalid object count in binary archive");
			}
			asset.objects.reserve(objCount);
			for (uint32_t i = 0; i < objCount; ++i)
			{
				SceneAssetObject obj;
				if (!reader.readI32(obj.id)
					|| !reader.readString(obj.className)
					|| !reader.readString(obj.name)
					|| !reader.readI32(obj.parent)
					|| !reader.readVec3(obj.position)
					|| !reader.readVec3(obj.rotation)
					|| !reader.readVec3(obj.scale)
					|| !reader.readBool(obj.castShadow)
					|| !reader.readI32(obj.geometry)
					|| !reader.readI32(obj.material))
				{
					return fail(error, "failed to decode object entry in binary archive");
				}
				asset.objects.push_back(std::move(obj));
			}

			uint32_t unknownCount = 0u;
			if (!reader.readU32(unknownCount) || unknownCount > reader.remaining())
			{
				return fail(error, "invalid unknown section count in binary archive");
			}
			asset.unknownSections.reserve(unknownCount);
			for (uint32_t i = 0; i < unknownCount; ++i)
			{
				std::string section;
				if (!reader.readString(section))
				{
					return fail(error, "failed to decode unknown section in binary archive");
				}
				asset.unknownSections.push_back(std::move(section));
			}

			// P1-4: generator parameters + orbit rig (format v2).
			SceneAssetSolarGenerator& solar = asset.solarGenerator;
			SceneAssetCameraRig& rig = asset.cameraRig;
			if (!reader.readBool(asset.hasSolarGenerator)
				|| !reader.readBool(solar.realScale)
				|| !reader.readF32(solar.timeScale)
				|| !reader.readF32(solar.orbitSpacing)
				|| !reader.readF32(solar.orbitRadiusScale)
				|| !reader.readF32(solar.simTime)
				|| !reader.readBool(solar.beltEnabled)
				|| !reader.readF32(solar.beltDensity)
				|| !reader.readF32(solar.beltRadiusFactor)
				|| !reader.readF32(solar.beltWidthFactor)
				|| !reader.readU32(solar.beltSeed)
				|| !reader.readF32(solar.beltSizeFactor)
				|| !reader.readBool(solar.beltCastShadows)
				|| !reader.readBool(asset.hasCameraRig)
				|| !reader.readString(rig.mode)
				|| !reader.readString(rig.targetNode)
				|| !reader.readI32(rig.focus)
				|| !reader.readF32(rig.focusYawOffset)
				|| !reader.readF32(rig.yaw)
				|| !reader.readF32(rig.pitch)
				|| !reader.readF32(rig.distance)
				|| !reader.readF32(rig.fov)
				|| !reader.readF32(rig.nearClip)
				|| !reader.readF32(rig.farClip))
			{
				return fail(error, "failed to decode generator/camera rig block in binary archive");
			}

			// ISS-E39: optional trailing component block (only present when the
			// document carries non-root components). ISS-E41 / F6-6: archives with
			// the extended trailer flag always write this block (possibly empty),
			// followed by the identity table and the [scene.ids] high-water marks.
			if (extendedTrailer || reader.remaining() > 0u)
			{
				uint32_t componentCount = 0u;
				if (!reader.readU32(componentCount) || componentCount > reader.remaining())
				{
					return fail(error, "invalid component count in binary archive");
				}
				asset.components.reserve(componentCount);
				for (uint32_t i = 0; i < componentCount; ++i)
				{
					SceneAssetComponent component;
					component.index = static_cast<int>(i + 1u);
					if (!reader.readString(component.ownerKind)
						|| !reader.readI32(component.ownerId)
						|| !reader.readString(component.persistentId)
						|| !reader.readString(component.parentPersistentId)
						|| !reader.readString(component.name)
						|| !reader.readVec3(component.position)
						|| !reader.readVec3(component.rotation)
						|| !reader.readVec3(component.scale))
					{
						return fail(error, "failed to decode component entry in binary archive");
					}
					asset.components.push_back(std::move(component));
				}
			}
			if (extendedTrailer)
			{
				uint32_t identityCount = 0u;
				if (!reader.readU32(identityCount) || identityCount > reader.remaining())
				{
					return fail(error, "invalid explicit identity count in binary archive");
				}
				for (uint32_t i = 0; i < identityCount; ++i)
				{
					uint8_t kind = 0u;
					int id = 0;
					std::string actorPersistentId;
					std::string rootPersistentId;
					if (!reader.readU8(kind)
						|| kind > 2u
						|| !reader.readI32(id)
						|| !reader.readString(actorPersistentId)
						|| !reader.readString(rootPersistentId))
					{
						return fail(error, "failed to decode explicit identity entry in binary archive");
					}
					bool found = false;
					if (kind == 0u)
					{
						for (SceneAssetObject& object : asset.objects)
						{
							if (object.id == id)
							{
								object.actorPersistentId = actorPersistentId;
								object.rootPersistentId = rootPersistentId;
								found = true;
								break;
							}
						}
					}
					else if (kind == 1u)
					{
						for (SceneAssetLight& light : asset.lights)
						{
							if (light.id == id)
							{
								light.actorPersistentId = actorPersistentId;
								light.rootPersistentId = rootPersistentId;
								found = true;
								break;
							}
						}
					}
					else
					{
						for (SceneAssetCamera& camera : asset.cameras)
						{
							if (camera.id == id)
							{
								camera.actorPersistentId = actorPersistentId;
								camera.rootPersistentId = rootPersistentId;
								found = true;
								break;
							}
						}
					}
					if (!found)
					{
						return fail(error, "binary scene archive identity entry references a missing row");
					}
				}
				if (!reader.readI32(asset.ids.nextObject)
					|| !reader.readI32(asset.ids.nextLight)
					|| !reader.readI32(asset.ids.nextCamera))
				{
					return fail(error, "failed to decode id high-water marks in binary archive");
				}
				asset.hasIds = true;
			}

			if (reader.remaining() != 0u)
			{
				return fail(error, "trailing unread bytes in binary scene archive");
			}

			normalizeSceneAssetPersistentIds(asset);
			out = std::move(asset);
			if (error != nullptr)
			{
				error->clear();
			}
			return true;
		}

		bool SceneAssetBinaryArchive::writeFile(
			const SceneAsset& asset,
			const std::string& path,
			std::string* error
		)
		{
			std::vector<uint8_t> bytes;
			if (!toBytes(asset, bytes, error))
			{
				return false;
			}
			std::ofstream stream(path, std::ios::binary | std::ios::trunc);
			if (!stream)
			{
				return fail(error, "cannot open " + path + " for binary writing");
			}
			stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
			if (!stream)
			{
				return fail(error, "binary write failed for " + path);
			}
			return true;
		}

		bool SceneAssetBinaryArchive::readFile(
			const std::string& path,
			SceneAsset& out,
			std::string* error
		)
		{
			std::ifstream stream(path, std::ios::binary | std::ios::ate);
			if (!stream)
			{
				return fail(error, "cannot open " + path + " for binary reading");
			}
			const std::streamsize size = stream.tellg();
			if (size < 0)
			{
				return fail(error, "failed to determine size of " + path);
			}
			stream.seekg(0, std::ios::beg);
			std::vector<uint8_t> bytes(static_cast<std::size_t>(size));
			if (size > 0)
			{
				stream.read(reinterpret_cast<char*>(bytes.data()), size);
				if (!stream)
				{
					return fail(error, "binary read failed for " + path);
				}
			}
			return fromBytes(bytes, out, error);
		}
	}
}
