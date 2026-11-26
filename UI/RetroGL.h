#pragma once

// Tryled: an OpenGL / OpenGL ES context for libretro cores that draw with the GPU
// (RETRO_ENVIRONMENT_SET_HW_RENDER, e.g. Play! for PS2). The context is offscreen (EGL pbuffer)
// and private to the core's thread, so it never touches PPSSPP's own Vulkan or GL context. The
// core draws into a framebuffer object; each frame is read back and shown like a software frame.

#include <cstdint>
#include <string>
#include <vector>

class RetroGL {
public:
	~RetroGL() { Destroy(); }

	// gles: OpenGL ES (major.minor) or desktop OpenGL (core profile when major >= 3).
	bool Create(bool gles, int major, int minor, bool depth, bool stencil, int maxW, int maxH, std::string *error);
	void Destroy();
	bool IsValid() const { return context_ != nullptr; }

	uintptr_t Framebuffer() const { return fbo_; }
	void *GetProcAddress(const char *name);

	// Reads the last frame (w x h) as RGBA8888, top row first.
	bool ReadFrame(int w, int h, bool bottomLeftOrigin, std::vector<uint32_t> *out);

private:
	void *egl_ = nullptr;      // libEGL handle
	void *glLib_ = nullptr;    // libGLESv3 / libGL, for functions eglGetProcAddress doesn't give
	void *display_ = nullptr;
	void *context_ = nullptr;
	void *surface_ = nullptr;
	unsigned fbo_ = 0, color_ = 0, depth_ = 0;
	int maxW_ = 0, maxH_ = 0;
	std::vector<uint32_t> scratch_;
};
