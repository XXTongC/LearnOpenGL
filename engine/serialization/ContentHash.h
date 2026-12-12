#pragma once

#include <string>
#include <string_view>

namespace GLengine
{
	namespace Serialization
	{
		// Content hashing for asset references ("<virtual path>#<sha1-16>").
		//
		// The hash is the first 16 hex characters of the SHA-1 digest of the file
		// bytes, which is enough to detect renamed/replaced assets without being
		// cryptographic.
		class ContentHash
		{
		public:
			static constexpr size_t kHashHexLength = 16;

			static bool hashBytes(const void* data, size_t size, std::string* hex);
			static bool hashFile(const std::string& absolutePath, std::string* hex, std::string* error = nullptr);

			static std::string makeAssetReference(std::string_view path, std::string_view hash);
			// Splits "<path>#<hash>"; returns false when there is no hash suffix.
			static bool parseAssetReference(std::string_view reference, std::string* path, std::string* hash);
			// Re-hashes the file and compares with the reference hash.
			// `mismatch` is set when the file exists but the hash differs.
			static bool verifyAssetReference(
				const std::string& absolutePath,
				std::string_view reference,
				bool* mismatch,
				std::string* error = nullptr);
		};
	}
}
