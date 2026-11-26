// Tryled: offscreen GL context for GPU libretro cores. See RetroGL.h.

#include "UI/RetroGL.h"

#if defined(_WIN32)

bool RetroGL::Create(bool, int, int, bool, bool, int, int, std::string *error) {
	*error = "GPU cores aren't supported on this platform.";
	return false;
}
void RetroGL::Destroy() {}
void *RetroGL::GetProcAddress(const char *) { return nullptr; }
bool RetroGL::ReadFrame(int, int, bool, std::vector<uint32_t> *) { return false; }

#else

#include <algorithm>
#include <cstring>
#include <dlfcn.h>

// Minimal EGL / GL declarations, so this file needs no EGL or GL headers.
typedef int32_t EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;
#define EGL_SUCCESS_ 0x3000
#define EGL_NONE_ 0x3038
#define EGL_SURFACE_TYPE_ 0x3033
#define EGL_PBUFFER_BIT_ 0x0001
#define EGL_RENDERABLE_TYPE_ 0x3040
#define EGL_OPENGL_ES2_BIT_ 0x0004
#define EGL_OPENGL_ES3_BIT_ 0x0040
#define EGL_OPENGL_BIT_ 0x0008
#define EGL_RED_SIZE_ 0x3024
#define EGL_GREEN_SIZE_ 0x3023
#define EGL_BLUE_SIZE_ 0x3022
#define EGL_ALPHA_SIZE_ 0x3021
#define EGL_WIDTH_ 0x3057
#define EGL_HEIGHT_ 0x3056
#define EGL_OPENGL_ES_API_ 0x30A0
#define EGL_OPENGL_API_ 0x30A2
#define EGL_CONTEXT_MAJOR_VERSION_ 0x3098
#define EGL_CONTEXT_MINOR_VERSION_ 0x30FB
#define EGL_CONTEXT_OPENGL_PROFILE_MASK_ 0x30FD
#define EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_ 0x0001

typedef void *(*PFN_eglGetDisplay)(void *);
typedef EGLBoolean (*PFN_eglInitialize)(void *, EGLint *, EGLint *);
typedef EGLBoolean (*PFN_eglChooseConfig)(void *, const EGLint *, void **, EGLint, EGLint *);
typedef EGLBoolean (*PFN_eglBindAPI)(EGLenum);
typedef void *(*PFN_eglCreateContext)(void *, void *, void *, const EGLint *);
typedef void *(*PFN_eglCreatePbufferSurface)(void *, void *, const EGLint *);
typedef EGLBoolean (*PFN_eglMakeCurrent)(void *, void *, void *, void *);
typedef EGLBoolean (*PFN_eglDestroyContext)(void *, void *);
typedef EGLBoolean (*PFN_eglDestroySurface)(void *, void *);
typedef EGLint (*PFN_eglGetError)();
typedef void *(*PFN_eglGetProcAddress)(const char *);

#define GL_FRAMEBUFFER_ 0x8D40
#define GL_RENDERBUFFER_ 0x8D41
#define GL_TEXTURE_2D_ 0x0DE1
#define GL_RGBA_ 0x1908
#define GL_RGBA8_ 0x8058
#define GL_UNSIGNED_BYTE_ 0x1401
#define GL_COLOR_ATTACHMENT0_ 0x8CE0
#define GL_DEPTH_ATTACHMENT_ 0x8D00
#define GL_DEPTH_STENCIL_ATTACHMENT_ 0x821A
#define GL_DEPTH24_STENCIL8_ 0x88F0
#define GL_DEPTH_COMPONENT16_ 0x81A5
#define GL_FRAMEBUFFER_COMPLETE_ 0x8CD5
#define GL_TEXTURE_MIN_FILTER_ 0x2801
#define GL_TEXTURE_MAG_FILTER_ 0x2800
#define GL_NEAREST_ 0x2600
#define GL_PACK_ALIGNMENT_ 0x0D05

struct EglApi {
	PFN_eglGetDisplay GetDisplay;
	PFN_eglInitialize Initialize;
	PFN_eglChooseConfig ChooseConfig;
	PFN_eglBindAPI BindAPI;
	PFN_eglCreateContext CreateContext;
	PFN_eglCreatePbufferSurface CreatePbufferSurface;
	PFN_eglMakeCurrent MakeCurrent;
	PFN_eglDestroyContext DestroyContext;
	PFN_eglDestroySurface DestroySurface;
	PFN_eglGetError GetError;
	PFN_eglGetProcAddress GetProcAddress;
};
static EglApi g_egl;

void *RetroGL::GetProcAddress(const char *name) {
	void *p = nullptr;
	if (glLib_)
		p = dlsym(glLib_, name);
	if (!p && g_egl.GetProcAddress)
		p = g_egl.GetProcAddress(name);
	return p;
}

bool RetroGL::Create(bool gles, int major, int minor, bool depth, bool stencil, int maxW, int maxH, std::string *error) {
	Destroy();
#if defined(__ANDROID__)
	egl_ = dlopen("libEGL.so", RTLD_NOW);
	glLib_ = dlopen("libGLESv3.so", RTLD_NOW);
	if (!glLib_)
		glLib_ = dlopen("libGLESv2.so", RTLD_NOW);
#else
	egl_ = dlopen("libEGL.so.1", RTLD_NOW);
	glLib_ = gles ? dlopen("libGLESv2.so.2", RTLD_NOW) : dlopen("libOpenGL.so.0", RTLD_NOW);
	if (!glLib_ && !gles)
		glLib_ = dlopen("libGL.so.1", RTLD_NOW);
#endif
	if (!egl_) {
		*error = "No se encontró EGL.";
		return false;
	}
#define LOAD(fn) g_egl.fn = (decltype(g_egl.fn))dlsym(egl_, "egl" #fn); if (!g_egl.fn) { *error = "EGL incompleto: egl" #fn; return false; }
	LOAD(GetDisplay) LOAD(Initialize) LOAD(ChooseConfig) LOAD(BindAPI) LOAD(CreateContext) LOAD(CreatePbufferSurface)
	LOAD(MakeCurrent) LOAD(DestroyContext) LOAD(DestroySurface) LOAD(GetError) LOAD(GetProcAddress)
#undef LOAD

	display_ = g_egl.GetDisplay(nullptr);
	EGLint vmaj = 0, vmin = 0;
	if (!display_ || !g_egl.Initialize(display_, &vmaj, &vmin)) {
		*error = "No se pudo iniciar EGL.";
		return false;
	}
	const EGLint renderable = gles ? (major >= 3 ? EGL_OPENGL_ES3_BIT_ : EGL_OPENGL_ES2_BIT_) : EGL_OPENGL_BIT_;
	const EGLint cfgAttribs[] = {
		EGL_SURFACE_TYPE_, EGL_PBUFFER_BIT_, EGL_RENDERABLE_TYPE_, renderable,
		EGL_RED_SIZE_, 8, EGL_GREEN_SIZE_, 8, EGL_BLUE_SIZE_, 8, EGL_ALPHA_SIZE_, 8, EGL_NONE_,
	};
	void *config = nullptr;
	EGLint numConfigs = 0;
	if (!g_egl.ChooseConfig(display_, cfgAttribs, &config, 1, &numConfigs) || numConfigs < 1) {
		*error = "La GPU no ofrece la versión de OpenGL que pide este emulador.";
		return false;
	}
	g_egl.BindAPI(gles ? EGL_OPENGL_ES_API_ : EGL_OPENGL_API_);
	EGLint ctxAttribs[16];
	int n = 0;
	ctxAttribs[n++] = EGL_CONTEXT_MAJOR_VERSION_;
	ctxAttribs[n++] = major > 0 ? major : (gles ? 2 : 3);
	ctxAttribs[n++] = EGL_CONTEXT_MINOR_VERSION_;
	ctxAttribs[n++] = minor;
	if (!gles && major >= 3) {
		ctxAttribs[n++] = EGL_CONTEXT_OPENGL_PROFILE_MASK_;
		ctxAttribs[n++] = EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_;
	}
	ctxAttribs[n++] = EGL_NONE_;
	context_ = g_egl.CreateContext(display_, config, nullptr, ctxAttribs);
	if (!context_) {
		*error = "No se pudo crear el contexto OpenGL del emulador.";
		return false;
	}
	const EGLint pbAttribs[] = { EGL_WIDTH_, 16, EGL_HEIGHT_, 16, EGL_NONE_ };
	surface_ = g_egl.CreatePbufferSurface(display_, config, pbAttribs);
	if (!g_egl.MakeCurrent(display_, surface_, surface_, context_)) {
		*error = "No se pudo activar el contexto OpenGL.";
		Destroy();
		return false;
	}

	// The core draws into this framebuffer.
	typedef void (*GenFn)(int, unsigned *);
	typedef void (*BindFn)(unsigned, unsigned);
	typedef void (*TexImageFn)(unsigned, int, int, int, int, int, unsigned, unsigned, const void *);
	typedef void (*TexParamFn)(unsigned, unsigned, int);
	typedef void (*StorageFn)(unsigned, unsigned, int, int);
	typedef void (*FbTexFn)(unsigned, unsigned, unsigned, unsigned, int);
	typedef void (*FbRbFn)(unsigned, unsigned, unsigned, unsigned);
	typedef unsigned (*StatusFn)(unsigned);
	auto genTextures = (GenFn)GetProcAddress("glGenTextures");
	auto bindTexture = (BindFn)GetProcAddress("glBindTexture");
	auto texImage = (TexImageFn)GetProcAddress("glTexImage2D");
	auto texParam = (TexParamFn)GetProcAddress("glTexParameteri");
	auto genFramebuffers = (GenFn)GetProcAddress("glGenFramebuffers");
	auto bindFramebuffer = (BindFn)GetProcAddress("glBindFramebuffer");
	auto fbTexture = (FbTexFn)GetProcAddress("glFramebufferTexture2D");
	auto genRenderbuffers = (GenFn)GetProcAddress("glGenRenderbuffers");
	auto bindRenderbuffer = (BindFn)GetProcAddress("glBindRenderbuffer");
	auto rbStorage = (StorageFn)GetProcAddress("glRenderbufferStorage");
	auto fbRenderbuffer = (FbRbFn)GetProcAddress("glFramebufferRenderbuffer");
	auto checkStatus = (StatusFn)GetProcAddress("glCheckFramebufferStatus");
	if (!genTextures || !bindTexture || !texImage || !texParam || !genFramebuffers || !bindFramebuffer || !fbTexture ||
		!genRenderbuffers || !bindRenderbuffer || !rbStorage || !fbRenderbuffer || !checkStatus) {
		*error = "Faltan funciones de OpenGL.";
		Destroy();
		return false;
	}
	maxW_ = maxW > 0 ? maxW : 640;
	maxH_ = maxH > 0 ? maxH : 480;
	genTextures(1, &color_);
	bindTexture(GL_TEXTURE_2D_, color_);
	texParam(GL_TEXTURE_2D_, GL_TEXTURE_MIN_FILTER_, GL_NEAREST_);
	texParam(GL_TEXTURE_2D_, GL_TEXTURE_MAG_FILTER_, GL_NEAREST_);
	texImage(GL_TEXTURE_2D_, 0, GL_RGBA8_, maxW_, maxH_, 0, GL_RGBA_, GL_UNSIGNED_BYTE_, nullptr);
	bindTexture(GL_TEXTURE_2D_, 0);
	genFramebuffers(1, &fbo_);
	bindFramebuffer(GL_FRAMEBUFFER_, fbo_);
	fbTexture(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_TEXTURE_2D_, color_, 0);
	if (depth || stencil) {
		genRenderbuffers(1, &depth_);
		bindRenderbuffer(GL_RENDERBUFFER_, depth_);
		rbStorage(GL_RENDERBUFFER_, stencil ? GL_DEPTH24_STENCIL8_ : GL_DEPTH_COMPONENT16_, maxW_, maxH_);
		fbRenderbuffer(GL_FRAMEBUFFER_, stencil ? GL_DEPTH_STENCIL_ATTACHMENT_ : GL_DEPTH_ATTACHMENT_, GL_RENDERBUFFER_, depth_);
		bindRenderbuffer(GL_RENDERBUFFER_, 0);
	}
	const unsigned status = checkStatus(GL_FRAMEBUFFER_);
	bindFramebuffer(GL_FRAMEBUFFER_, 0);
	if (status != GL_FRAMEBUFFER_COMPLETE_) {
		*error = "El framebuffer del emulador no es válido.";
		Destroy();
		return false;
	}
	return true;
}

bool RetroGL::ReadFrame(int w, int h, bool bottomLeftOrigin, std::vector<uint32_t> *out) {
	if (!context_ || w <= 0 || h <= 0)
		return false;
	w = std::min(w, maxW_);
	h = std::min(h, maxH_);
	typedef void (*BindFn)(unsigned, unsigned);
	typedef void (*ReadFn)(int, int, int, int, unsigned, unsigned, void *);
	typedef void (*PixelStoreFn)(unsigned, int);
	static BindFn bindFramebuffer = nullptr;
	static ReadFn readPixels = nullptr;
	static PixelStoreFn pixelStore = nullptr;
	if (!bindFramebuffer) {
		bindFramebuffer = (BindFn)GetProcAddress("glBindFramebuffer");
		readPixels = (ReadFn)GetProcAddress("glReadPixels");
		pixelStore = (PixelStoreFn)GetProcAddress("glPixelStorei");
	}
	if (!bindFramebuffer || !readPixels)
		return false;
	bindFramebuffer(GL_FRAMEBUFFER_, fbo_);
	if (pixelStore)
		pixelStore(GL_PACK_ALIGNMENT_, 4);
	scratch_.resize((size_t)w * h);
	readPixels(0, 0, w, h, GL_RGBA_, GL_UNSIGNED_BYTE_, scratch_.data());
	out->resize((size_t)w * h);
	// GL rows start at the bottom: flip, unless the core already draws top-down.
	for (int y = 0; y < h; y++) {
		const int src = bottomLeftOrigin ? (h - 1 - y) : y;
		uint32_t *dst = out->data() + (size_t)y * w;
		const uint32_t *row = scratch_.data() + (size_t)src * w;
		for (int x = 0; x < w; x++)
			dst[x] = row[x] | 0xFF000000;
	}
	return true;
}

void RetroGL::Destroy() {
	if (context_ && g_egl.MakeCurrent) {
		g_egl.MakeCurrent(display_, nullptr, nullptr, nullptr);
		g_egl.DestroyContext(display_, context_);
	}
	if (surface_ && g_egl.DestroySurface)
		g_egl.DestroySurface(display_, surface_);
	context_ = nullptr;
	surface_ = nullptr;
	fbo_ = color_ = depth_ = 0;
	// Keep libEGL / libGL loaded: drivers don't like being unloaded and reloaded.
}

#endif
