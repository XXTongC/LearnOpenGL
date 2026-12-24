#pragma once
#include "core.h"

namespace GLframework
{
	class Texture
	{
	public:
		static std::shared_ptr<Texture> createTexture(const std::string& path, unsigned int unit);
		static std::shared_ptr<Texture> createSolidTexture(
			unsigned char r,
			unsigned char g,
			unsigned char b,
			unsigned char a = 255,
			unsigned int unit = 0
		);
		static std::shared_ptr<Texture> createTextureFromMemory(
			const std::string& path,
			unsigned int unit,
			unsigned char* dataIn,
			uint32_t widthIn,
			uint32_t heightIn
		);
		static std::shared_ptr<Texture> createColorAttachment(
			unsigned int width, 
			unsigned int height, 
			unsigned int unit
		);
		static std::shared_ptr<Texture> createDepthStencilAttachment(
			unsigned int width,
			unsigned int height,
			unsigned int unit
		);
		static std::shared_ptr<Texture> createDepthAttachment(
			unsigned int width,
			unsigned int height,
			unsigned int unit
		);
		static std::shared_ptr<Texture> createDepthAttachmentCSMArray(
			unsigned int width,
			unsigned int height,
			unsigned int layerNum,
			unsigned int unit
		); 
		static std::shared_ptr<Texture> createDepthCubemap(
			unsigned int size, 
			unsigned int unit
		);
		static std::shared_ptr<Texture> createHDRTexture(
			unsigned int width,
			unsigned int height,
			unsigned int unit
		);
		static std::shared_ptr<Texture> createMultiSampleTexture(
			unsigned int width,
			unsigned int height,
			unsigned int samplesNumber,
			unsigned int format,
			unsigned int unit
		);

		Texture(){}
		Texture(const std::string& path, unsigned int unit, unsigned int internalFormat = GL_RGBA);
		Texture(
			unsigned int unit,
			unsigned char* dataIn,
			uint32_t widthIn,
			uint32_t heightIn,
			unsigned int internalFormat = GL_RGBA
		);
		Texture(const std::vector<std::string>& paths,unsigned int unit, unsigned int internalFormat = GL_RGBA);
		Texture(unsigned int width, unsigned int height, unsigned int unit, unsigned int internalFormat = GL_RGBA);

		~Texture();
		void Bind();
		void setUnit(unsigned int unit);
		// Source path when the texture was loaded from disk (empty for
		// procedural / render-target textures). Persisted by the scene archive.
		void setSourcePath(const std::string& value);
		const std::string& getSourcePath() const;
		GLuint getTexture() const { return mTexture; }
		void setTexture(GLuint value);
		void setWidth(GLuint value);
		void setHeight(GLuint value);
		GLuint getWidth()const;
		GLuint getHeight() const;
		void setTextureTarget(unsigned int value);
		unsigned int getTextureTarget() const;
		unsigned int getUnit()const;
		static std::shared_ptr<Texture> createTexture2DArray(
			unsigned int width,
			unsigned int height,
			unsigned int layers,
			unsigned int unit,
			unsigned int internalFormat = GL_RGBA
		);
		void setLayerCount(unsigned int layers);
		unsigned int getLayerCount() const;
		// Releases every cached texture while the GL context is still current.
		static void releaseCache();

	private:
		GLuint mTexture{ 0 };
		int mWidth{ 0 };
		int mHeight{ 0 };
		unsigned int mUnit{ 0 };
		std::string mSourcePath{};
		int mTextureTarget{ GL_TEXTURE_2D };
		unsigned int mLayers{ 1 };
		//添加静态成员变量
		static std::map<std::string, std::shared_ptr<Texture>> mTextureCache;
	};
}
