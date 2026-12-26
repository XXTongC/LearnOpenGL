#ifdef DSH_T23_PROBE
#include "../tools/t23/Probe.h"
#endif
#include "Application.h"
#include "GL_ERROR_FIND.h"
#include "core.h"
#include "framework/texture.h"
#include <iostream>
#include "tools/Logger/LogManager.h"
#include "RuntimeGuiHost.h"

//几个静态函数的实现
//初始化静态函数的实现
GL_APPLICATION::Application* GL_APPLICATION::Application::mInstance = nullptr;

void GL_APPLICATION::Application::scrollCallback(GLFWwindow* window, double xoffset, double yoffset)
{
	std::cout << "Scroll" << std::endl;
	Application* self = static_cast<Application*>(glfwGetWindowUserPointer(window));
	if(self->mScrollCallback!=nullptr)
	{
		self->onInput([=] { self->mScrollCallback(yoffset); });
	}
}


//窗口大小静态函数实现
void GL_APPLICATION::Application::framebufferSizecallback(GLFWwindow* window, int width, int height)
{
	//std::cout << "Resize as" << width <<":" << height << std::endl;
	Application* self = static_cast<Application*>(glfwGetWindowUserPointer(window));
	++self->mSurfaceVersion;
	self->mWidth = width;
	self->mHeight = height;
	if(self->mResizeCallback!=nullptr)
	{
		self->onInput([=] { self->mResizeCallback(width, height); });
	}
	
	/*if(Application::getInstance()->mResizeCallback!=nullptr)
		Application::getInstance()->mResizeCallback(width, height);*/
}
//键盘响应静态函数实现
void GL_APPLICATION::Application::keyCallback(GLFWwindow* window, int key, int scancode, int action, int mods)
{
	std::cout << "KeyboardCallback" << std::endl;
	Application* self = static_cast<Application*>(glfwGetWindowUserPointer(window));
	if (self->mKeyboardCallback != nullptr)
		self->onInput([=] { self->mKeyboardCallback(key, action, mods); });
}

//鼠标响应静态函数实现
void GL_APPLICATION::Application::mouseCallback(GLFWwindow* window, int button, int action, int mods)
{
	std::cout << "mouseCallback" << std::endl;
	Application* self = static_cast<Application*>(glfwGetWindowUserPointer(window));
	if (self->mMouseCallback != nullptr)
		self->onInput([=] { self->mMouseCallback(button, action, mods); });
}

//位置响应静态函数实现
void GL_APPLICATION::Application::cursorCallback(GLFWwindow* window, double xpos, double ypos)
{
	//std::cout << "cursorCallback" << std::endl;
	Application* self = static_cast<Application*>(glfwGetWindowUserPointer(window));
#ifdef DSH_T23_PROBE
	T23::cursor(xpos, ypos);
#endif
	if (self->mCursorCallback != nullptr)
		self->onInput([=] { self->mCursorCallback(xpos, ypos); });
}


GL_APPLICATION::Application* GL_APPLICATION::Application::getInstance()
{
	if (mInstance == nullptr)
		mInstance = new Application();
	return mInstance;
}

void GL_APPLICATION::Application::test()
{
	std::cout << "APP TEST" << std::endl;
}

void GL_APPLICATION::Application::getCursorPosition(double* x, double* y)
{
	glfwGetCursorPos(mWindow, x, y);
}

GL_APPLICATION::Application::Application()
{
	
}



GL_APPLICATION::Application::~Application()
{
	
}
bool GL_APPLICATION::Application::init(const int& width, const int& height)
{
	mWidth = width, mHeight = height;
	glfwInit();
	glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
	glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
	glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
	mWindow = glfwCreateWindow(mWidth,mHeight , "MyFirstWindow", NULL, NULL);
	if (mWindow == NULL)
	{
		std::cerr << "Failed to create GLFW window" << std::endl;
		LogError("Failed to create GLFW window");
		glfwTerminate();
		return false;
	}

	glfwMakeContextCurrent(mWindow);

	if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress))
	{
		std::cerr << "Failed to initialize GLAD" << std::endl;
		LogError("Failed to initialize GLAD");
		return false;
	}
	// M5d: the thread that loaded glad on the current context is the single GL owner.
	GL_RHI::bindGlOwnerThread();
	//窗口大小变化响应

	glfwSetFramebufferSizeCallback(mWindow, framebufferSizecallback);
	glfwSetWindowUserPointer(mWindow, this);	//将此时的this指针存到mWindow对象里
	//键盘响应
	glfwSetKeyCallback(mWindow, keyCallback);
	glfwSetMouseButtonCallback(mWindow, mouseCallback);
	glfwSetCursorPosCallback(mWindow, cursorCallback);
	glfwSetScrollCallback(mWindow, scrollCallback);
	return true;
}
bool GL_APPLICATION::Application::shouldClose() const
{
	return glfwWindowShouldClose(mWindow) != 0;
}
void GL_APPLICATION::Application::pollEvents()
{
	glfwPollEvents();
}
void GL_APPLICATION::Application::onInput(std::function<void()> event)
{
	if (mCollecting) mPendingInput.push_back(std::move(event));
	else event();
}

void GL_APPLICATION::Application::collectInput()
{
	// GLFW and ImGui stay on the platform thread. Engine callbacks can mutate
	// cameras, the document and GL targets, so replay them against the last delivered pick snapshot.
	mCollecting = true;
	glfwPollEvents();
	mCollecting = false;
}

void GL_APPLICATION::Application::dispatchInput()
{
	for (auto& event : mPendingInput) event();
	mPendingInput.clear();
}

bool GL_APPLICATION::Application::update()
{
	if (shouldClose())
		return false;
	pollEvents();
	swapBuffers();

	return true;
}
void GL_APPLICATION::Application::swapBuffers()
{
	glfwSwapBuffers(mWindow);
}
void GL_APPLICATION::Application::destroy()
{
	// M6: release the owner-side UI drawer (program/buffers/font atlases) before
	// the framework texture cache and the GL context go away.
	GL_RUNTIME::RuntimeGuiHost::shutdown();
	GLframework::Texture::releaseCache();
	glfwTerminate();
}


