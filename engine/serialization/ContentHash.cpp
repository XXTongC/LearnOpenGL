#define _CRT_SECURE_NO_WARNINGS
#include "engine/serialization/ContentHash.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace GLengine
{
	namespace Serialization
	{
		namespace
		{
			inline uint32_t rotateLeft(uint32_t value, int bits)
			{
				return (value << bits) | (value >> (32 - bits));
			}

			void sha1Transform(uint32_t state[5], const uint8_t block[64])
			{
				uint32_t words[80];
				for (int index = 0; index < 16; ++index)
				{
					words[index] = (static_cast<uint32_t>(block[index * 4]) << 24)
						| (static_cast<uint32_t>(block[index * 4 + 1]) << 16)
						| (static_cast<uint32_t>(block[index * 4 + 2]) << 8)
						| static_cast<uint32_t>(block[index * 4 + 3]);
				}
				for (int index = 16; index < 80; ++index)
				{
					words[index] = rotateLeft(words[index - 3] ^ words[index - 8] ^ words[index - 14] ^ words[index - 16], 1);
				}

				uint32_t a = state[0];
				uint32_t b = state[1];
				uint32_t c = state[2];
				uint32_t d = state[3];
				uint32_t e = state[4];

				for (int index = 0; index < 80; ++index)
				{
					uint32_t f = 0;
					uint32_t k = 0;
					if (index < 20)
					{
						f = (b & c) | ((~b) & d);
						k = 0x5A827999u;
					}
					else if (index < 40)
					{
						f = b ^ c ^ d;
						k = 0x6ED9EBA1u;
					}
					else if (index < 60)
					{
						f = (b & c) | (b & d) | (c & d);
						k = 0x8F1BBCDCu;
					}
					else
					{
						f = b ^ c ^ d;
						k = 0xCA62C1D6u;
					}
					const uint32_t temp = rotateLeft(a, 5) + f + e + k + words[index];
					e = d;
					d = c;
					c = rotateLeft(b, 30);
					b = a;
					a = temp;
				}

				state[0] += a;
				state[1] += b;
				state[2] += c;
				state[3] += d;
				state[4] += e;
			}

			std::string toHex(const uint8_t* data, size_t size)
			{
				static const char* digits = "0123456789abcdef";
				std::string result;
				result.reserve(size * 2);
				for (size_t index = 0; index < size; ++index)
				{
					result.push_back(digits[data[index] >> 4]);
					result.push_back(digits[data[index] & 0x0F]);
				}
				return result;
			}
		}

		bool ContentHash::hashBytes(const void* data, size_t size, std::string* hex)
		{
			if (hex == nullptr)
			{
				return false;
			}
			uint32_t state[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };

			const uint8_t* bytes = static_cast<const uint8_t*>(data);
			size_t offset = 0;
			while (size - offset >= 64)
			{
				sha1Transform(state, bytes + offset);
				offset += 64;
			}

			uint8_t tail[128] = { 0 };
			const size_t remainder = size - offset;
			if (remainder > 0)
			{
				std::memcpy(tail, bytes + offset, remainder);
			}
			tail[remainder] = 0x80;
			const size_t tailLength = (remainder < 56) ? 64 : 128;
			const uint64_t bitLength = static_cast<uint64_t>(size) * 8u;
			for (int index = 0; index < 8; ++index)
			{
				tail[tailLength - 1 - index] = static_cast<uint8_t>((bitLength >> (index * 8)) & 0xFF);
			}
			sha1Transform(state, tail);
			if (tailLength == 128)
			{
				sha1Transform(state, tail + 64);
			}

			uint8_t digest[20];
			for (int index = 0; index < 5; ++index)
			{
				digest[index * 4] = static_cast<uint8_t>((state[index] >> 24) & 0xFF);
				digest[index * 4 + 1] = static_cast<uint8_t>((state[index] >> 16) & 0xFF);
				digest[index * 4 + 2] = static_cast<uint8_t>((state[index] >> 8) & 0xFF);
				digest[index * 4 + 3] = static_cast<uint8_t>(state[index] & 0xFF);
			}
			*hex = toHex(digest, kHashHexLength / 2);
			return true;
		}

		bool ContentHash::hashFile(const std::string& absolutePath, std::string* hex, std::string* error)
		{
			std::FILE* file = std::fopen(absolutePath.c_str(), "rb");
			if (file == nullptr)
			{
				if (error != nullptr)
				{
					*error = "cannot open " + absolutePath + " for hashing";
				}
				return false;
			}
			std::vector<uint8_t> bytes;
			uint8_t buffer[16384];
			size_t read = 0;
			while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0)
			{
				bytes.insert(bytes.end(), buffer, buffer + read);
			}
			std::fclose(file);
			return hashBytes(bytes.empty() ? nullptr : bytes.data(), bytes.size(), hex);
		}

		std::string ContentHash::makeAssetReference(std::string_view path, std::string_view hash)
		{
			if (hash.empty())
			{
				return std::string(path);
			}
			return std::string(path) + "#" + std::string(hash);
		}

		bool ContentHash::parseAssetReference(std::string_view reference, std::string* path, std::string* hash)
		{
			const size_t separator = reference.find_last_of('#');
			if (separator == std::string_view::npos || separator + 1 >= reference.size())
			{
				if (path != nullptr)
				{
					*path = std::string(reference);
				}
				if (hash != nullptr)
				{
					hash->clear();
				}
				return false;
			}
			if (path != nullptr)
			{
				*path = std::string(reference.substr(0, separator));
			}
			if (hash != nullptr)
			{
				*hash = std::string(reference.substr(separator + 1));
			}
			return true;
		}

		bool ContentHash::verifyAssetReference(
			const std::string& absolutePath,
			std::string_view reference,
			bool* mismatch,
			std::string* error)
		{
			if (mismatch != nullptr)
			{
				*mismatch = false;
			}
			std::string expected;
			if (!parseAssetReference(reference, nullptr, &expected) || expected.empty())
			{
				return true; // No hash recorded: nothing to verify.
			}
			std::string actual;
			if (!hashFile(absolutePath, &actual, error))
			{
				return false;
			}
			if (actual != expected)
			{
				if (mismatch != nullptr)
				{
					*mismatch = true;
				}
			}
			return true;
		}
	}
}
