// Tryled: minimal libretro frontend. See RetroCore.h.

#include "ppsspp_config.h"

#include <cstring>
#if !defined(_WIN32)
#include <unistd.h>
#include <pthread.h>
#include <fcntl.h>
#endif
#include <cstdarg>
#include <algorithm>

#if !PPSSPP_PLATFORM(WINDOWS)
#include <dlfcn.h>
#endif

#include "Common/Log.h"
#include "Common/File/FileUtil.h"
#include "Common/File/DirListing.h"
#include "Core/Util/PathUtil.h"
#include "Common/File/VFS/VFS.h"
#include "Common/StringUtils.h"
#include "Core/System.h"
#include "UI/libretro.h"
#include "UI/RetroCore.h"
#include "Common/Thread/ThreadUtil.h"
#include "UI/RetroVFS.h"
#include "Common/Net/URL.h"
#include "UI/GamepadEmu.h"
#include <memory>
#include <map>
#include "Core/ELF/ParamSFO.h"
#include "Core/Loaders.h"

static const RetroCoreInfo g_retroCores[] = {
	{ "GBA", "libmgba_libretro.so", "mGBA" },
	{ "GB", "libmgba_libretro.so", "mGBA" },
	{ "NES", "libfceumm_libretro.so", "FCEUmm" },
	{ "SNES", "libsnes9x_libretro.so", "Snes9x" },
	{ "PS1", "libpcsx_rearmed_libretro.so", "PCSX ReARMed" },
	{ "Mega Drive", "libgenesis_plus_gx_libretro.so", "Genesis Plus GX" },
	{ "Master System", "libgenesis_plus_gx_libretro.so", "Genesis Plus GX" },
	{ "Game Gear", "libgenesis_plus_gx_libretro.so", "Genesis Plus GX" },
	{ "PC Engine", "libbeetle_pce_fast_libretro.so", "Beetle PCE Fast" },
	{ "Atari 2600", "libstella2014_libretro.so", "Stella" },
	{ "WonderSwan", "libbeetle_wswan_libretro.so", "Beetle WonderSwan" },
	{ "Atari 7800", "libprosystem_libretro.so", "ProSystem" },
	{ "DOS", "libdosbox_pure_libretro.so", "DOSBox Pure" },
	// PS2: Play!, draws with the GPU (OpenGL ES 3 on Android), no BIOS needed.
	{ "PS2", "libplay_libretro.so", "Play!" },
	// Both DS screens side by side (big in landscape), and the touch screen driven by touch.
	{ "DS", "libdesmume2015_libretro.so", "DeSmuME", "desmume_screens_layout=left/right;desmume_pointer_type=touch;desmume_pointer_mouse=enabled" },
};

const RetroCoreInfo *RetroCoreForConsole(const std::string &console) {
	for (const auto &core : g_retroCores) {
		if (console == core.console)
			return &core;
	}
	return nullptr;
}

struct RetroCore::Api {
	void (*retro_set_environment)(retro_environment_t);
	void (*retro_set_video_refresh)(retro_video_refresh_t);
	void (*retro_set_audio_sample)(retro_audio_sample_t);
	void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
	void (*retro_set_input_poll)(retro_input_poll_t);
	void (*retro_set_input_state)(retro_input_state_t);
	void (*retro_init)(void);
	void (*retro_deinit)(void);
	void (*retro_get_system_info)(struct retro_system_info *);
	void (*retro_get_system_av_info)(struct retro_system_av_info *);
	void (*retro_set_controller_port_device)(unsigned, unsigned);
	bool (*retro_load_game)(const struct retro_game_info *);
	void (*retro_unload_game)(void);
	void (*retro_run)(void);
	void (*retro_reset)(void);
	size_t (*retro_serialize_size)(void);
	bool (*retro_serialize)(void *, size_t);
	bool (*retro_unserialize)(const void *, size_t);
	void *(*retro_get_memory_data)(unsigned);
	size_t (*retro_get_memory_size)(unsigned);
};

static RetroCore *g_activeCore = nullptr;
// Guards g_activeCore against the audio thread while a core is loaded or unloaded.
static std::mutex g_activeLock;

#if PPSSPP_PLATFORM(ANDROID)
bool Tryled_HasAllFilesAccess();
void Tryled_RequestAllFilesAccess();
#else
static bool Tryled_HasAllFilesAccess() { return false; }
static void Tryled_RequestAllFilesAccess() {}
#endif

// content://com.android.externalstorage.documents/tree/.../document/primary%3AJuegos%2FMGS.iso
//   -> /storage/emulated/0/Juegos/MGS.iso  (SD cards: XXXX-XXXX:path -> /storage/XXXX-XXXX/path)
static std::string ContentUriToFilePath(const Path &game) {
	const std::string uri = game.ToString();
	if (uri.find("com.android.externalstorage.documents") == std::string::npos)
		return "";
	const size_t pos = uri.rfind("/document/");
	if (pos == std::string::npos)
		return "";
	const std::string docId = UriDecode(uri.substr(pos + 10));
	const size_t colon = docId.find(':');
	if (colon == std::string::npos)
		return "";
	const std::string volume = docId.substr(0, colon), rel = docId.substr(colon + 1);
	if (volume == "primary")
		return "/storage/emulated/0/" + rel;
	if (volume == "home")
		return "/storage/emulated/0/Documents/" + rel;
	return "/storage/" + volume + "/" + rel;
}

// ---------------------------------------------------------------------------
// Tryled: a trace of each game launch (and of a crash, if any), in PSP/SYSTEM/TRYLED/lastrun.log,
// shown on the next start when the app closed unexpectedly.
// ---------------------------------------------------------------------------
static int g_traceFd = -1;
static int g_traceLines = 0;

void RetroTrace(const char *fmt, ...) {
#if !defined(_WIN32)
	if (g_traceFd < 0 || g_traceLines > 400)
		return;
	char buf[600];
	va_list args;
	va_start(args, fmt);
	int n = vsnprintf(buf, sizeof(buf) - 2, fmt, args);
	va_end(args);
	if (n < 0)
		return;
	n = std::min(n, (int)sizeof(buf) - 2);
	buf[n++] = '\n';
	if (write(g_traceFd, buf, n) < 0) {}
	g_traceLines++;
#endif
}

#if !defined(_WIN32)
#include <signal.h>
#include <ucontext.h>
#include <unwind.h>
#include <dlfcn.h>

static const int kCrashSignals[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
static struct sigaction g_oldActions[5];
static bool g_crashHandlerOn = false;

struct TraceBacktrace { int depth; };
static _Unwind_Reason_Code TraceFrame(struct _Unwind_Context *ctx, void *arg) {
	TraceBacktrace *bt = (TraceBacktrace *)arg;
	const uintptr_t pc = _Unwind_GetIP(ctx);
	if (pc) {
		Dl_info info{};
		if (dladdr((void *)pc, &info) && info.dli_fname) {
			const char *lib = strrchr(info.dli_fname, '/');
			RetroTrace("  en %s +0x%lx %s", lib ? lib + 1 : info.dli_fname, (unsigned long)(pc - (uintptr_t)info.dli_fbase), info.dli_sname ? info.dli_sname : "");
		}
	}
	return ++bt->depth < 16 ? _URC_NO_REASON : _URC_END_OF_STACK;
}

static void CrashHandler(int sig, siginfo_t *si, void *uc) {
	RetroTrace("CERRADO: señal %d (dirección %p)", sig, si ? si->si_addr : nullptr);
	// Where it happened: the instruction that faulted and its caller, from the signal context.
	{
		uintptr_t pc = 0, lr = 0;
#if defined(__aarch64__)
		pc = ((ucontext_t *)uc)->uc_mcontext.pc;
		lr = ((ucontext_t *)uc)->uc_mcontext.regs[30];
#elif defined(__x86_64__)
		pc = ((ucontext_t *)uc)->uc_mcontext.gregs[REG_RIP];
#endif
		const uintptr_t addrs[2] = { pc, lr };
		const char *labels[2] = { "FALLO", "llamado desde" };
		for (int i = 0; i < 2; i++) {
			if (!addrs[i])
				continue;
			Dl_info info{};
			if (dladdr((void *)addrs[i], &info) && info.dli_fname) {
				const char *lib = strrchr(info.dli_fname, '/');
				RetroTrace("%s: %s +0x%lx %s", labels[i], lib ? lib + 1 : info.dli_fname, (unsigned long)(addrs[i] - (uintptr_t)info.dli_fbase), info.dli_sname ? info.dli_sname : "");
			} else {
				RetroTrace("%s: %p", labels[i], (void *)addrs[i]);
			}
		}
	}
	TraceBacktrace bt{ 0 };
	_Unwind_Backtrace(&TraceFrame, &bt);
	for (int i = 0; i < 5; i++) {
		if (kCrashSignals[i] != sig)
			continue;
		const struct sigaction &old = g_oldActions[i];
		if ((old.sa_flags & SA_SIGINFO) && old.sa_sigaction) {
			old.sa_sigaction(sig, si, uc);  // e.g. PPSSPP's own handler; it may fix the fault.
			return;
		}
		if (old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN && old.sa_handler) {
			old.sa_handler(sig);
			return;
		}
		sigaction(sig, &old, nullptr);  // Default action: the fault happens again and ends the app.
		return;
	}
}

// g_oldActions: what we pass signals on to (the core's handler once it installs one).
// g_origActions: what was there before the game; restored when the game ends (the core's
// handler code is unloaded with it).
static struct sigaction g_origActions[5];

static void InstallCrashTrace(bool on) {
	if (!on) {
		if (g_crashHandlerOn) {
			for (int i = 0; i < 5; i++)
				sigaction(kCrashSignals[i], &g_origActions[i], nullptr);
		}
		g_crashHandlerOn = false;
		return;
	}
	struct sigaction sa{};
	sa.sa_sigaction = &CrashHandler;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigemptyset(&sa.sa_mask);
	for (int i = 0; i < 5; i++) {
		struct sigaction current{};
		sigaction(kCrashSignals[i], &sa, &current);
		if (!g_crashHandlerOn)
			g_origActions[i] = current;
		// Chain to whatever was installed, unless it's us already.
		if (!((current.sa_flags & SA_SIGINFO) && current.sa_sigaction == &CrashHandler))
			g_oldActions[i] = current;
	}
	g_crashHandlerOn = true;
}
#else
static void InstallCrashTrace(bool) {}
#endif

Path RetroTracePath() {
	// The app's own cache folder: always a plain, writable path (the PSP folder may be a
	// storage-framework folder on Android).
	return GetSysDirectory(DIRECTORY_APP_CACHE) / "tryled-lastrun.log";
}

static void BeginTrace(const RetroCoreInfo &info, const Path &game) {
#if !defined(_WIN32)
	if (g_traceFd >= 0)
		close(g_traceFd);
	File::CreateFullPath(GetSysDirectory(DIRECTORY_APP_CACHE));
	g_traceFd = open(RetroTracePath().c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	g_traceLines = 0;
	RetroTrace("Juego: %s", game.GetFilename().c_str());
	RetroTrace("Emulador: %s (%s)", info.name, info.console);
	RetroTrace("Ruta del juego: %s", game.ToString().substr(0, 160).c_str());
	InstallCrashTrace(true);
#endif
}

static void EndTrace() {
#if !defined(_WIN32)
	InstallCrashTrace(false);
	RetroTrace("FIN");
	if (g_traceFd >= 0)
		close(g_traceFd);
	g_traceFd = -1;
#endif
}

std::string TryledGameTitle(const Path &game) {
	const std::string fallback = game.WithReplacedExtension("").GetFilename();
	if (game.GetFileExtension() != ".pbp")
		return fallback;
	static std::mutex lock;
	static std::map<std::string, std::string> cache;
	std::lock_guard<std::mutex> guard(lock);
	auto it = cache.find(game.ToString());
	if (it != cache.end())
		return it->second;
	std::string title = fallback;
	std::unique_ptr<FileLoader> loader(ConstructFileLoader(game));
	uint8_t header[0x28]{};
	if (loader && loader->ReadAt(0, sizeof(header), header) == sizeof(header) && memcmp(header, "\0PBP", 4) == 0) {
		auto u32at = [&](int o) { return (uint32_t)header[o] | (header[o + 1] << 8) | (header[o + 2] << 16) | ((uint32_t)header[o + 3] << 24); };
		const uint32_t sfoOff = u32at(0x08), sfoEnd = u32at(0x0C);
		if (sfoEnd > sfoOff && sfoEnd - sfoOff < 64 * 1024) {
			std::vector<uint8_t> sfo(sfoEnd - sfoOff);
			ParamSFOData data;
			if (loader->ReadAt(sfoOff, sfo.size(), sfo.data()) == sfo.size() && data.ReadSFO(sfo.data(), sfo.size())) {
				std::string t = data.GetValueString("TITLE");
				if (!t.empty())
					title = t;
			}
		}
	}
	cache[game.ToString()] = title;
	return title;
}

std::string TryledRetroGameId(const Path &game) {
	std::string id = "TRYLED-";
	for (char c : game.WithReplacedExtension("").GetFilename()) {
		if (isalnum((unsigned char)c))
			id += (char)toupper((unsigned char)c);
		else if (id.back() != '_')
			id += '_';
		if (id.size() >= 48)
			break;
	}
	return id;
}

bool RetroCore::AnyActive() {
	std::lock_guard<std::mutex> guard(g_activeLock);
	return g_activeCore != nullptr;
}

void RetroCore::MixActive(int16_t *out, int frames, int outRate) {
	std::lock_guard<std::mutex> guard(g_activeLock);
	if (g_activeCore && g_activeCore->handle_)
		g_activeCore->MixAudio(out, frames, outRate);
}

RetroCore::~RetroCore() {
	Unload();
	StopCoreThread();
}

void RetroCore::OnCoreThread(const std::function<void()> &fn) {
	if (std::this_thread::get_id() == threadId_) {
		fn();  // Already on the core thread (a call from inside the core thread).
		return;
	}
	std::unique_lock<std::mutex> lock(taskLock_);
	if (!threadRunning_) {
		quit_ = false;
		// Our own thread with a big stack: Android gives new threads ~1 MB, and heavy cores
		// (PS2...) need much more than that (desktop threads get 8 MB).
		pthread_attr_t attr;
		pthread_attr_init(&attr);
		pthread_attr_setstacksize(&attr, 32 * 1024 * 1024);
		pthread_t tid;
		const int rc = pthread_create(&tid, &attr, [](void *arg) -> void * {
			RetroCore *self = (RetroCore *)arg;
			SetCurrentThreadName("RetroCore");
			// Opening games from Android folders goes through Java (content URIs): this thread
			// must be known to the JVM, or PPSSPP aborts.
			AttachThreadToJNI();
			std::unique_lock<std::mutex> lock(self->taskLock_);
			self->threadId_ = std::this_thread::get_id();
			self->taskCv_.notify_all();
			while (true) {
				self->taskCv_.wait(lock, [self]() { return self->taskPending_ || self->quit_; });
				if (self->quit_ && !self->taskPending_)
					break;
				std::function<void()> task = std::move(self->task_);
				lock.unlock();
				task();
				lock.lock();
				self->taskPending_ = false;
				self->taskCv_.notify_all();
			}
			lock.unlock();
			DetachThreadFromJNI();
			return nullptr;
		}, this);
		pthread_attr_destroy(&attr);
		if (rc != 0) {
			lock.unlock();
			fn();  // Couldn't start the thread: run here rather than not at all.
			return;
		}
		thread_ = tid;
		threadRunning_ = true;
		taskCv_.wait(lock, [this]() { return threadId_ != std::thread::id(); });
	}
	taskCv_.wait(lock, [this]() { return !taskPending_; });
	task_ = fn;
	taskPending_ = true;
	taskCv_.notify_all();
	taskCv_.wait(lock, [this]() { return !taskPending_; });
}

void RetroCore::StopCoreThread() {
	{
		std::lock_guard<std::mutex> lock(taskLock_);
		if (!threadRunning_)
			return;
		quit_ = true;
		taskCv_.notify_all();
	}
	pthread_join(thread_, nullptr);
	threadRunning_ = false;
	threadId_ = std::thread::id();
}

bool RetroCore::Load(const RetroCoreInfo &info, const Path &game, std::string *error) {
	bool ok = false;
	OnCoreThread([&]() { ok = LoadImpl(info, game, error); });
	return ok;
}

void RetroCore::Unload() {
	OnCoreThread([&]() { UnloadImpl(); });
}

bool RetroCore::SaveState(int slot) {
	bool ok = false;
	OnCoreThread([&]() { ok = SaveStateImpl(slot); });
	return ok;
}

bool RetroCore::LoadState(int slot) {
	bool ok = false;
	OnCoreThread([&]() { ok = LoadStateImpl(slot); });
	return ok;
}

void RetroCore::SaveSRAM() {
	OnCoreThread([&]() { SaveSRAMImpl(); });
}

uintptr_t RetroCore::HwFramebuffer() {
	RetroCore *core = g_activeCore;
	return core && core->gl_ ? core->gl_->Framebuffer() : 0;
}

retro_proc_address_t RetroCore::HwProcAddress(const char *sym) {
	RetroCore *core = g_activeCore;
	return core && core->gl_ ? (retro_proc_address_t)core->gl_->GetProcAddress(sym) : nullptr;
}

// Last lines the core logged, to explain a failed load to the user.
static std::mutex g_coreLogLock;
static std::string g_coreLastLog;

static void RetroLog(enum retro_log_level level, const char *fmt, ...) {
	char buf[1024];
	va_list args;
	va_start(args, fmt);
	vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);
	{
		std::string line(buf);
		while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
			line.pop_back();
		if (!line.empty()) {
			std::lock_guard<std::mutex> guard(g_coreLogLock);
			g_coreLastLog = line;
		}
	}
	{
		std::string line(buf);
		while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
			line.pop_back();
		RetroTrace("[emulador] %s", line.c_str());
	}
	if (level >= RETRO_LOG_WARN)
		WARN_LOG(Log::System, "[core] %s", buf);
	else
		INFO_LOG(Log::System, "[core] %s", buf);
}

bool RetroCore::LoadImpl(const RetroCoreInfo &info, const Path &game, std::string *error) {
	Unload();
	BeginTrace(info, game);
	info_ = info;
	game_ = game;

#if PPSSPP_PLATFORM(WINDOWS)
	*error = "No disponible en Windows";
	return false;
#else
	RetroTrace("Cargando el emulador (%s)", info.library);
	handle_ = dlopen(info.library, RTLD_NOW | RTLD_LOCAL);
	RetroTrace(handle_ ? "Emulador cargado" : "No se pudo cargar el emulador: %s", handle_ ? "" : dlerror());
	if (!handle_) {
		*error = std::string("No se pudo cargar el emulador ") + info.name + ": " + dlerror();
		return false;
	}
	api_ = new Api();
	bool ok = true;
#define LOAD_SYM(name) do { *(void **)&api_->name = dlsym(handle_, #name); if (!api_->name) { ok = false; ERROR_LOG(Log::System, "Missing libretro symbol %s", #name); } } while (0)
	LOAD_SYM(retro_set_environment);
	LOAD_SYM(retro_set_video_refresh);
	LOAD_SYM(retro_set_audio_sample);
	LOAD_SYM(retro_set_audio_sample_batch);
	LOAD_SYM(retro_set_input_poll);
	LOAD_SYM(retro_set_input_state);
	LOAD_SYM(retro_init);
	LOAD_SYM(retro_deinit);
	LOAD_SYM(retro_get_system_info);
	LOAD_SYM(retro_get_system_av_info);
	LOAD_SYM(retro_set_controller_port_device);
	LOAD_SYM(retro_load_game);
	LOAD_SYM(retro_unload_game);
	LOAD_SYM(retro_run);
	LOAD_SYM(retro_reset);
	LOAD_SYM(retro_serialize_size);
	LOAD_SYM(retro_serialize);
	LOAD_SYM(retro_unserialize);
	LOAD_SYM(retro_get_memory_data);
	LOAD_SYM(retro_get_memory_size);
#undef LOAD_SYM
	if (!ok) {
		*error = std::string("El emulador ") + info.name + " está incompleto.";
		dlclose(handle_);
		handle_ = nullptr;
		delete api_;
		api_ = nullptr;
		return false;
	}

	// Folders: BIOS files go in PSP/TRYLED/BIOS, saves and states in PSP/TRYLED/SAVES and STATES.
	Path base = GetSysDirectory(DIRECTORY_SYSTEM) / "TRYLED";
	systemDir_ = (base / "BIOS").ToString();
	saveDir_ = (base / "SAVES").ToString();
	if (base.Type() == PathType::CONTENT_URI) {
		// Cores use plain file access: give them the app's own folder instead of a storage-framework one.
		const Path appBase = GetSysDirectory(DIRECTORY_APP_CACHE) / "TRYLED";
		systemDir_ = (appBase / "BIOS").ToString();
		saveDir_ = (appBase / "SAVES").ToString();
		File::CreateFullPath(appBase / "BIOS");
		File::CreateFullPath(appBase / "SAVES");
	}
	File::CreateFullPath(base / "BIOS");
	File::CreateFullPath(base / "SAVES");
	File::CreateFullPath(base / "STATES");

	{
		std::lock_guard<std::mutex> guard(g_activeLock);
		g_activeCore = this;
	}
	vfsUsed_ = false;
	framesRun_ = 0;
	hw_ = false;
	hwcb_ = {};
	options_.clear();
	if (info.options) {
		std::string all = info.options;
		size_t pos = 0;
		while (pos < all.size()) {
			size_t end = all.find(';', pos);
			if (end == std::string::npos)
				end = all.size();
			const std::string item = all.substr(pos, end - pos);
			const size_t eq = item.find('=');
			if (eq != std::string::npos)
				options_[item.substr(0, eq)] = item.substr(eq + 1);
			pos = end + 1;
		}
	}
	RetroTrace("Iniciando el emulador");
	api_->retro_set_environment(&RetroCore::Environment);
	api_->retro_init();
	RetroTrace("Emulador iniciado");
	api_->retro_set_video_refresh(&RetroCore::VideoRefresh);
	api_->retro_set_audio_sample(&RetroCore::AudioSample);
	api_->retro_set_audio_sample_batch(&RetroCore::AudioSampleBatch);
	api_->retro_set_input_poll(&RetroCore::InputPoll);
	api_->retro_set_input_state(&RetroCore::InputState);

	retro_system_info sysInfo{};
	api_->retro_get_system_info(&sysInfo);

	// Content may be behind an Android content:// URI, so we always read it ourselves when the core allows it.
	retro_game_info gameInfo{};
	std::string pathStr = game.ToString();
	if (sysInfo.need_fullpath && game.Type() == PathType::CONTENT_URI) {
		// This core opens the file itself, and can't open Android content:// URIs.
		const std::string ext = game.GetFileExtension();
		const bool multiFile = ext == ".cue" || ext == ".m3u" || ext == ".toc" || ext == ".ccd";
		if (!multiFile) {
			// One file: if the core reads files through our VFS, serve the game straight from an
			// open descriptor under a virtual path with the real name (cores pick the image
			// format from the extension). No copy, and no storage permission needed.
			if (vfsUsed_) {
				fd_ = File::OpenFD(game, File::OPEN_READ);
				if (fd_ >= 0) {
					const std::string virtualPath = "/tryled-game/" + game.GetFilename();
					RetroVFS::SetGameFile(virtualPath, fd_);
					pathStr = virtualPath;
				}
			}
		}
		std::string realPath;
		if (fd_ < 0 && Tryled_HasAllFilesAccess())
			realPath = ContentUriToFilePath(game);
		if (fd_ < 0 && !realPath.empty()) {
			// With "All files access", the core opens the game by its real path. No copy.
			pathStr = realPath;
			RetroTrace("Ruta real: %s", realPath.c_str());
		} else if (fd_ < 0) {
			File::FileInfo srcInfo;
			if (File::GetFileInfo(game, &srcInfo) && srcInfo.size > 256ULL * 1024 * 1024) {
				// Too big to copy (PS2 discs are GBs): this core needs to open it by path.
				Tryled_RequestAllFilesAccess();
				*error = "Para abrir este juego, Tryled necesita el permiso \"Acceso a todos los archivos\". Actívalo en la pantalla que se abre y vuelve a pulsar Jugar.";
				Unload();
				return false;
			}
		}
		if (fd_ < 0 && realPath.empty()) {
			// A .cue and its tracks (or a fallback): copy them to the app's cache folder.
			Path cacheDir = GetSysDirectory(DIRECTORY_APP_CACHE) / "TRYLED";
			File::CreateFullPath(cacheDir);
			auto copyOne = [&](const Path &from, const Path &to) {
				File::FileInfo src, dst;
				if (File::GetFileInfo(to, &dst) && File::GetFileInfo(from, &src) && src.size == dst.size)
					return true;
				return File::Copy(from, to);
			};
			Path copy = cacheDir / game.GetFilename();
			if (!copyOne(game, copy)) {
				*error = "No se pudo preparar el juego.";
				Unload();
				return false;
			}
			if (multiFile) {
				// Copy the files the sheet names (FILE "Track 1.bin" BINARY), from the same folder.
				std::string sheet;
				File::ReadTextFileToString(copy, &sheet);
				size_t pos = 0;
				while ((pos = sheet.find('"', pos)) != std::string::npos) {
					const size_t end = sheet.find('"', pos + 1);
					if (end == std::string::npos)
						break;
					const std::string name = sheet.substr(pos + 1, end - pos - 1);
					pos = end + 1;
					if (name.empty() || name.find('/') != std::string::npos || name.find('\\') != std::string::npos)
						continue;
					copyOne(game.NavigateUp() / name, cacheDir / name);
				}
			}
			pathStr = copy.ToString();
		}
	}
	gameInfo.path = pathStr.c_str();
	if (!sysInfo.need_fullpath) {
		if (!File::ReadBinaryFileToString(game, &gameData_)) {
			*error = "No se pudo leer el juego.";
			Unload();
			return false;
		}
		gameInfo.data = gameData_.data();
		gameInfo.size = gameData_.size();
	}
	{
		std::lock_guard<std::mutex> guard(g_coreLogLock);
		g_coreLastLog.clear();
	}
	RetroTrace("Abriendo el juego: %s", gameInfo.path ? gameInfo.path : "(datos)");
	if (!api_->retro_load_game(&gameInfo)) {
		*error = std::string(info.name) + " no pudo abrir este juego.";
		std::lock_guard<std::mutex> guard(g_coreLogLock);
		if (!g_coreLastLog.empty())
			*error += "\n" + g_coreLastLog.substr(0, 160);
		Unload();
		return false;
	}
	api_->retro_set_controller_port_device(0, RETRO_DEVICE_JOYPAD);

	// The core may have installed its own crash handlers while loading: put ours first again
	// (it passes every signal on to them).
	InstallCrashTrace(true);
	RetroTrace("Juego abierto");

	retro_system_av_info av{};
	api_->retro_get_system_av_info(&av);
	if (hw_) {
		const bool gles = hwcb_.context_type == RETRO_HW_CONTEXT_OPENGLES2 || hwcb_.context_type == RETRO_HW_CONTEXT_OPENGLES3 ||
			hwcb_.context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION;
		int major = (int)hwcb_.version_major, minor = (int)hwcb_.version_minor;
		if (hwcb_.context_type == RETRO_HW_CONTEXT_OPENGLES3 && major < 3) {
			major = 3;
			minor = 0;
		} else if (hwcb_.context_type == RETRO_HW_CONTEXT_OPENGLES2) {
			major = 2;
			minor = 0;
		} else if (hwcb_.context_type == RETRO_HW_CONTEXT_OPENGL && major < 2) {
			major = 2;
			minor = 1;
		}
		gl_.reset(new RetroGL());
		std::string glError;
		if (!gl_->Create(gles, major, minor, hwcb_.depth, hwcb_.stencil, (int)av.geometry.max_width, (int)av.geometry.max_height, &glError)) {
			*error = std::string(info.name) + ": " + glError;
			Unload();
			return false;
		}
		RetroTrace("Contexto GPU creado (%s %d.%d)", gles ? "OpenGL ES" : "OpenGL", major, minor);
		if (hwcb_.context_reset)
			hwcb_.context_reset();
		RetroTrace("Gráficos del emulador listos");
	}
	fps_ = av.timing.fps > 1.0 ? av.timing.fps : 60.0;
	sampleRate_ = av.timing.sample_rate > 1000.0 ? av.timing.sample_rate : 44100.0;
	aspect_ = av.geometry.aspect_ratio > 0.0f ? av.geometry.aspect_ratio : (float)av.geometry.base_width / (float)std::max(1u, av.geometry.base_height);

	{
		std::lock_guard<std::mutex> guard(audioLock_);
		audio_.assign(2 * (size_t)sampleRate_ / 2, 0);  // Half a second of stereo audio.
		audioRead_ = audioWrite_ = audioCount_ = 0;
		resamplePos_ = 0.0;
	}
	LoadSRAM();
	INFO_LOG(Log::System, "Loaded %s with %s: %.2f fps, %.0f Hz", game.c_str(), info.name, fps_, sampleRate_);
	return true;
#endif
}

void RetroCore::UnloadImpl() {
	if (!handle_) {
		EndTrace();
		return;
	}
	{
		// Stop the audio thread from touching this core from now on.
		std::lock_guard<std::mutex> guard(g_activeLock);
		if (g_activeCore == this)
			g_activeCore = nullptr;
	}
#if !PPSSPP_PLATFORM(WINDOWS)
	if (api_) {
		SaveSRAM();
		if (hw_ && hwcb_.context_destroy && gl_ && gl_->IsValid())
			hwcb_.context_destroy();
		api_->retro_unload_game();
		api_->retro_deinit();
	}
	if (gl_)
		gl_->Destroy();
	gl_.reset();
	hw_ = false;
	dlclose(handle_);
#endif
	handle_ = nullptr;
	delete api_;
	api_ = nullptr;
	gameData_.clear();
	RetroVFS::SetGameFile("", -1);
	EndTrace();
#if !defined(_WIN32)
	if (fd_ >= 0) {
		close(fd_);
		fd_ = -1;
	}
#endif
}

void RetroCore::RunFrame() {
	OnCoreThread([&]() {
		if (!api_)
			return;
		if (framesRun_ < 3)
			RetroTrace("Ejecutando el cuadro %d", framesRun_ + 1);
		api_->retro_run();
		if (framesRun_ < 3)
			RetroTrace("Cuadro %d listo", framesRun_ + 1);
		framesRun_++;
	});
}

void RetroCore::Reset() {
	OnCoreThread([&]() {
		if (api_)
			api_->retro_reset();
	});
}

bool RetroCore::TakeFrame(std::vector<uint32_t> *rgba, int *w, int *h) {
	std::lock_guard<std::mutex> guard(frameLock_);
	if (!frameNew_)
		return false;
	rgba->swap(frame_);
	*w = frameW_;
	*h = frameH_;
	frameNew_ = false;
	return true;
}

void RetroCore::MixAudio(int16_t *out, int frames, int outRate) {
	std::lock_guard<std::mutex> guard(audioLock_);
	if (audio_.empty())
		return;
	const size_t cap = audio_.size() / 2;
	const double step = sampleRate_ / (double)outRate;
	for (int i = 0; i < frames; i++) {
		if (audioCount_ < 2)
			break;  // Underrun: leave silence.
		const size_t i0 = audioRead_;
		const size_t i1 = (audioRead_ + 1) % cap;
		const float t = (float)resamplePos_;
		const int l = (int)(audio_[i0 * 2] * (1.0f - t) + audio_[i1 * 2] * t);
		const int r = (int)(audio_[i0 * 2 + 1] * (1.0f - t) + audio_[i1 * 2 + 1] * t);
		out[i * 2] = (int16_t)std::clamp(out[i * 2] + l, -32768, 32767);
		out[i * 2 + 1] = (int16_t)std::clamp(out[i * 2 + 1] + r, -32768, 32767);
		resamplePos_ += step;
		while (resamplePos_ >= 1.0 && audioCount_ > 1) {
			resamplePos_ -= 1.0;
			audioRead_ = (audioRead_ + 1) % cap;
			audioCount_--;
		}
	}
}

Path RetroCore::SRAMPath() const {
	return Path(saveDir_) / (game_.WithReplacedExtension("").GetFilename() + ".srm");
}

Path RetroCore::StatePath(int slot) const {
	return GetSysDirectory(DIRECTORY_SYSTEM) / "TRYLED" / "STATES" / StringFromFormat("%s.state%d", game_.WithReplacedExtension("").GetFilename().c_str(), slot);
}

void RetroCore::LoadSRAM() {
	void *mem = api_->retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
	size_t size = api_->retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
	if (!mem || !size)
		return;
	std::string data;
	if (File::ReadBinaryFileToString(SRAMPath(), &data))
		memcpy(mem, data.data(), std::min(size, data.size()));
}

void RetroCore::SaveSRAMImpl() {
	if (!api_)
		return;
	void *mem = api_->retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
	size_t size = api_->retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
	if (mem && size)
		File::WriteDataToFile(false, mem, size, SRAMPath());
}

bool RetroCore::SaveStateImpl(int slot) {
	if (!api_)
		return false;
	size_t size = api_->retro_serialize_size();
	if (!size)
		return false;
	std::string data(size, '\0');
	if (!api_->retro_serialize(&data[0], size))
		return false;
	return File::WriteDataToFile(false, data.data(), data.size(), StatePath(slot));
}

bool RetroCore::HasState(int slot) const {
	return File::Exists(StatePath(slot));
}

bool RetroCore::LoadStateImpl(int slot) {
	if (!api_)
		return false;
	std::string data;
	if (!File::ReadBinaryFileToString(StatePath(slot), &data))
		return false;
	return api_->retro_unserialize(data.data(), data.size());
}

// ---------------------------------------------------------------------------
// Callbacks
// ---------------------------------------------------------------------------

bool RetroCore::Environment(unsigned cmd, void *data) {
	RetroCore *core = g_activeCore;
	switch (cmd) {
	case RETRO_ENVIRONMENT_GET_CAN_DUPE:
		*(bool *)data = true;
		return true;
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
		const auto fmt = *(const enum retro_pixel_format *)data;
		if (fmt != RETRO_PIXEL_FORMAT_RGB565 && fmt != RETRO_PIXEL_FORMAT_XRGB8888 && fmt != RETRO_PIXEL_FORMAT_0RGB1555)
			return false;
		if (core)
			core->pixelFormat_ = (int)fmt;
		return true;
	}
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		*(const char **)data = core ? core->systemDir_.c_str() : nullptr;
		return core != nullptr;
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char **)data = core ? core->saveDir_.c_str() : nullptr;
		return core != nullptr;
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((retro_log_callback *)data)->log = &RetroLog;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		// Core options: Tryled's own values for this console, the core's defaults for the rest.
		retro_variable *var = (retro_variable *)data;
		var->value = nullptr;
		if (g_activeCore && var->key) {
			auto it = g_activeCore->options_.find(var->key);
			if (it != g_activeCore->options_.end()) {
				var->value = it->second.c_str();
				return true;
			}
		}
		return false;
	}
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
		*(bool *)data = false;
		return true;
	case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
		*(unsigned *)data = 0;
		return true;
	case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
	case RETRO_ENVIRONMENT_SET_GEOMETRY: {
		if (!core)
			return false;
		if (cmd == RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO) {
			const auto *av = (const retro_system_av_info *)data;
			core->fps_ = av->timing.fps > 1.0 ? av->timing.fps : core->fps_;
			if (av->geometry.aspect_ratio > 0.0f)
				core->aspect_ = av->geometry.aspect_ratio;
		} else {
			const auto *geom = (const retro_game_geometry *)data;
			if (geom->aspect_ratio > 0.0f)
				core->aspect_ = geom->aspect_ratio;
		}
		return true;
	}
	case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
	case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
	case RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS:
	case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
	case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
		return true;
	case RETRO_ENVIRONMENT_GET_VFS_INTERFACE: {
		retro_vfs_interface_info *vfs = (retro_vfs_interface_info *)data;
		const retro_vfs_interface *iface = RetroVFS::Interface();
		if (!iface || !vfs || vfs->required_interface_version > 3)
			return false;
		vfs->required_interface_version = 3;
		vfs->iface = (retro_vfs_interface *)iface;
		if (g_activeCore)
			g_activeCore->vfsUsed_ = true;
		return true;
	}
	case RETRO_ENVIRONMENT_SET_HW_RENDER: {
		// GPU cores: an offscreen GL context of their own, read back every frame.
		retro_hw_render_callback *cb = (retro_hw_render_callback *)data;
		if (!g_activeCore || !cb)
			return false;
		switch (cb->context_type) {
		case RETRO_HW_CONTEXT_OPENGL:
		case RETRO_HW_CONTEXT_OPENGL_CORE:
		case RETRO_HW_CONTEXT_OPENGLES2:
		case RETRO_HW_CONTEXT_OPENGLES3:
		case RETRO_HW_CONTEXT_OPENGLES_VERSION:
			break;
		default:
			return false;
		}
		cb->get_current_framebuffer = &RetroCore::HwFramebuffer;
		cb->get_proc_address = &RetroCore::HwProcAddress;
		g_activeCore->hwcb_ = *cb;
		g_activeCore->hw_ = true;
		return true;
	}
	case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
#if PPSSPP_PLATFORM(ANDROID)
		*(unsigned *)data = RETRO_HW_CONTEXT_OPENGLES3;
#else
		*(unsigned *)data = RETRO_HW_CONTEXT_OPENGL_CORE;
#endif
		return true;
	case RETRO_ENVIRONMENT_GET_LANGUAGE:
		*(unsigned *)data = RETRO_LANGUAGE_SPANISH;
		return true;
	default:
		return false;
	}
}

void RetroCore::VideoRefresh(const void *data, unsigned width, unsigned height, size_t pitch) {
	RetroCore *core = g_activeCore;
	if (!core || !data)
		return;  // NULL data means "duplicate the previous frame".
	if (data == RETRO_HW_FRAME_BUFFER_VALID) {
		// A GPU core finished a frame in our framebuffer: read it back.
		if (!core->gl_)
			return;
		std::vector<uint32_t> pixels;
		if (!core->gl_->ReadFrame((int)width, (int)height, core->hwcb_.bottom_left_origin, &pixels))
			return;
		std::lock_guard<std::mutex> guard(core->frameLock_);
		core->frame_.swap(pixels);
		core->frameW_ = (int)width;
		core->frameH_ = (int)height;
		core->frameNew_ = true;
		return;
	}
	std::lock_guard<std::mutex> guard(core->frameLock_);
	core->frame_.resize((size_t)width * height);
	uint32_t *dst = core->frame_.data();
	for (unsigned y = 0; y < height; y++) {
		const uint8_t *row = (const uint8_t *)data + y * pitch;
		if (core->pixelFormat_ == RETRO_PIXEL_FORMAT_XRGB8888) {
			const uint32_t *src = (const uint32_t *)row;
			for (unsigned x = 0; x < width; x++) {
				const uint32_t c = src[x];
				// XRGB8888 -> RGBA8888 (in memory: R, G, B, A)
				dst[x] = 0xFF000000 | ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF);
			}
		} else if (core->pixelFormat_ == RETRO_PIXEL_FORMAT_RGB565) {
			const uint16_t *src = (const uint16_t *)row;
			for (unsigned x = 0; x < width; x++) {
				const uint16_t c = src[x];
				const uint32_t r = ((c >> 11) & 0x1F) * 255 / 31;
				const uint32_t g = ((c >> 5) & 0x3F) * 255 / 63;
				const uint32_t b = (c & 0x1F) * 255 / 31;
				dst[x] = 0xFF000000 | (b << 16) | (g << 8) | r;
			}
		} else {  // 0RGB1555
			const uint16_t *src = (const uint16_t *)row;
			for (unsigned x = 0; x < width; x++) {
				const uint16_t c = src[x];
				const uint32_t r = ((c >> 10) & 0x1F) * 255 / 31;
				const uint32_t g = ((c >> 5) & 0x1F) * 255 / 31;
				const uint32_t b = (c & 0x1F) * 255 / 31;
				dst[x] = 0xFF000000 | (b << 16) | (g << 8) | r;
			}
		}
		dst += width;
	}
	core->frameW_ = (int)width;
	core->frameH_ = (int)height;
	core->frameNew_ = true;
}

void RetroCore::AudioSample(int16_t left, int16_t right) {
	int16_t frame[2] = { left, right };
	AudioSampleBatch(frame, 1);
}

size_t RetroCore::AudioSampleBatch(const int16_t *data, size_t frames) {
	RetroCore *core = g_activeCore;
	if (!core)
		return frames;
	std::lock_guard<std::mutex> guard(core->audioLock_);
	const size_t cap = core->audio_.size() / 2;
	if (!cap)
		return frames;
	for (size_t i = 0; i < frames; i++) {
		if (core->audioCount_ >= cap) {
			// Overrun: drop the oldest sample.
			core->audioRead_ = (core->audioRead_ + 1) % cap;
			core->audioCount_--;
		}
		core->audio_[core->audioWrite_ * 2] = data[i * 2];
		core->audio_[core->audioWrite_ * 2 + 1] = data[i * 2 + 1];
		core->audioWrite_ = (core->audioWrite_ + 1) % cap;
		core->audioCount_++;
	}
	return frames;
}

void RetroCore::InputPoll() {}

int16_t RetroCore::InputState(unsigned port, unsigned device, unsigned index, unsigned id) {
	RetroCore *core = g_activeCore;
	if (!core || port != 0)
		return 0;
	if ((device & RETRO_DEVICE_MASK) == RETRO_DEVICE_POINTER) {
		switch (id) {
		case RETRO_DEVICE_ID_POINTER_X: return core->pointerX_;
		case RETRO_DEVICE_ID_POINTER_Y: return core->pointerY_;
		case RETRO_DEVICE_ID_POINTER_PRESSED: return index == 0 && core->pointerDown_ ? 1 : 0;
		case RETRO_DEVICE_ID_POINTER_COUNT: return core->pointerDown_ ? 1 : 0;
		default: return 0;
		}
	}
	if ((device & RETRO_DEVICE_MASK) == RETRO_DEVICE_ANALOG) {
		// Sticks from a gamepad, the keyboard or the touch controls. Tryled keeps "up" positive;
		// libretro wants "down" positive.
		if (index > RETRO_DEVICE_INDEX_ANALOG_RIGHT || id > RETRO_DEVICE_ID_ANALOG_Y)
			return 0;
		float x, y;
		GamepadGetRetroAnalog((int)index, &x, &y);
		const float v = id == RETRO_DEVICE_ID_ANALOG_X ? x : -y;
		return (int16_t)std::clamp(v * 32767.0f, -32768.0f, 32767.0f);
	}
	if ((device & RETRO_DEVICE_MASK) != RETRO_DEVICE_JOYPAD)
		return 0;
	if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
		return (int16_t)core->joypad_;
	return (core->joypad_ >> id) & 1;
}
