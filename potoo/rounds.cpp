// Loads a fresh copy of the engine, plays for a while, quits and starts over, and prints what each round
// left behind. With ROUND_SAME every round uses the one copy loaded first. ROUND_END is quit or failed when
// that is how the game itself has to end, ROUND_SETTINGS the settings file it follows. ROUND_SHARE asks for the
// picture too, with so many pixels on its shorter side.
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#ifdef __APPLE__
#include <CoreVideo/CoreVideo.h>
#include <mach/mach.h>
#include <pthread.h>
#endif

#include "potoo_engine.h"

namespace fs = std::filesystem;

static std::atomic<int64_t> frames;
static std::atomic<int> failed, ended, quit_itself;
static std::string output;

static void Event(void *, int32_t event, int64_t value, const char *text) {
	if (event == POTOO_EVENT_FRAME) frames = value;
	if (event == POTOO_EVENT_OUTPUT) output += text;
	if (event == POTOO_EVENT_ENDED) ended++;
	if (event == POTOO_EVENT_QUIT) quit_itself++;
	if (event == POTOO_EVENT_FAILED) {
		failed++;
		fprintf(stderr, "failed: %s\n", text);
	}
}

static std::atomic<int> shared, wrong;

#ifdef __APPLE__
static void Picture(void *context, void *data, uint64_t) {
	const size_t side = *(const int *)context;
	auto buffer = (CVPixelBufferRef)data;
	const size_t width = CVPixelBufferGetWidth(buffer), height = CVPixelBufferGetHeight(buffer), row = CVPixelBufferGetBytesPerRow(buffer);
	CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
	auto pixels = (const uint8_t *)CVPixelBufferGetBaseAddress(buffer);
	bool drawn = false;
	for (size_t y = 0; y < height && !drawn; y++)
		for (size_t x = 0; x < width && !drawn; x++) drawn = pixels[y * row + x * 4] | pixels[y * row + x * 4 + 1] | pixels[y * row + x * 4 + 2];
	CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
	if (height != side || width != (side * 480 / 272 + 1) / 2 * 2) wrong++;
	if (drawn) shared++;
}
#endif

struct Left {
	long threads, files, resident, own;  // the last two in MB
};

#ifdef __APPLE__
// Whether it is an idle worker of the system's thread pool, which comes and goes as the system likes.
static bool Waits(thread_act_t thread) {
#ifdef __arm64__
	arm_thread_state64_t state;
	mach_msg_type_number_t size = ARM_THREAD_STATE64_COUNT;
	Dl_info at;
	return thread_get_state(thread, ARM_THREAD_STATE64, (thread_state_t)&state, &size) == KERN_SUCCESS &&
		dladdr((void *)arm_thread_state64_get_pc(state), &at) && at.dli_sname && !strcmp(at.dli_sname, "__workq_kernreturn");
#else
	return false;
#endif
}

static void Name() {
	thread_act_array_t threads;
	mach_msg_type_number_t count = 0;
	if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) return;
	for (mach_msg_type_number_t i = 0; i < count; i++) {
		char name[64] = "";
		if (pthread_t thread = pthread_from_mach_thread_np(threads[i])) pthread_getname_np(thread, name, sizeof(name));
		printf("    thread \"%s\"%s\n", name, Waits(threads[i]) ? " (the system's, idle)" : "");
		mach_port_deallocate(mach_task_self(), threads[i]);
	}
	vm_deallocate(mach_task_self(), (vm_address_t)threads, count * sizeof(*threads));
}

static Left Look() {
	Left left{};
	thread_act_array_t threads;
	mach_msg_type_number_t count = 0;
	if (task_threads(mach_task_self(), &threads, &count) == KERN_SUCCESS) {
		for (mach_msg_type_number_t i = 0; i < count; i++) {
			if (!Waits(threads[i])) left.threads++;
			mach_port_deallocate(mach_task_self(), threads[i]);
		}
		vm_deallocate(mach_task_self(), (vm_address_t)threads, count * sizeof(*threads));
	}
	for (int fd = 0; fd < 1024; fd++)
		if (fcntl(fd, F_GETFD) != -1) left.files++;
	task_vm_info_data_t info;
	mach_msg_type_number_t size = TASK_VM_INFO_COUNT;
	if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &size) == KERN_SUCCESS) {
		left.resident = (long)(info.resident_size >> 20);
		left.own = (long)(info.phys_footprint >> 20);
	}
	return left;
}
#else
static Left Look() {
	Left left{};
	std::ifstream in("/proc/self/status");
	for (std::string line; std::getline(in, line);) {
		if (line.rfind("Threads:", 0) == 0) left.threads = atol(line.c_str() + 8);
		if (line.rfind("VmRSS:", 0) == 0) left.resident = atol(line.c_str() + 6) / 1024;
		if (line.rfind("RssAnon:", 0) == 0) left.own = atol(line.c_str() + 8) / 1024;
	}
	for (auto &e : fs::directory_iterator("/proc/self/fd")) { (void)e; left.files++; }
	return left;
}

static void Name() {}
#endif

int main(int argc, char **argv) {
	if (argc < 6) {
		fprintf(stderr, "rounds <library> <assets> <work folder> <count> <game>...\n");
		return 2;
	}
	const fs::path library = argv[1], work = argv[3];
	const int count = atoi(argv[4]);
	const int milliseconds = getenv("ROUND_MS") ? atoi(getenv("ROUND_MS")) : 1000;
	const fs::path pictures = getenv("ROUND_PICTURES") ? getenv("ROUND_PICTURES") : "";
	const bool offscreen = getenv("ROUND_OFFSCREEN") != nullptr;
	const bool same = getenv("ROUND_SAME") != nullptr;
	const std::string ending = getenv("ROUND_END") ? getenv("ROUND_END") : "";
	int side = getenv("ROUND_SHARE") ? atoi(getenv("ROUND_SHARE")) : 0;
	void *handle = nullptr;
	int bad = 0;
	const Left before = Look();
	long allowed = before.threads, files = before.files;
	for (int i = 0; i < count; i++) {
		const std::string game = argv[5 + i % (argc - 5)];
		const fs::path folder = work / ("round" + std::to_string(i));
		const fs::path memory = getenv("ROUND_MEMORY") ? getenv("ROUND_MEMORY") : folder / "memory";
		fs::create_directories(memory);
		fs::create_directories(folder / "data");
		if (!same) {
			const fs::path copy = folder / library.filename();
			fs::copy_file(library, copy, fs::copy_options::overwrite_existing);
			handle = dlopen(copy.c_str(), RTLD_NOW | RTLD_LOCAL);
		} else if (!handle) {
			handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
		}
		if (!handle) {
			fprintf(stderr, "%s\n", dlerror());
			return 1;
		}
		auto start = (decltype(&potoo_engine_start))dlsym(handle, "potoo_engine_start");
		auto end = (decltype(&potoo_engine_end))dlsym(handle, "potoo_engine_end");
		auto audio = (decltype(&potoo_engine_audio))dlsym(handle, "potoo_engine_audio");
		frames = 0;
		failed = ended = quit_itself = 0;
		output.clear();
		shared = wrong = 0;
#ifdef __APPLE__
		auto share = (decltype(&potoo_engine_share))dlsym(handle, "potoo_engine_share");
		if (side && !share(side, 60, Picture, &side)) return 1;
#endif
		const std::string config = "{\"game\":\"" + game + "\",\"assets\":\"" + argv[2] + "\",\"memory\":\"" +
			memory.string() + "\",\"data\":\"" + (folder / "data").string() + "\",\"offscreen\":" + (offscreen ? "true" : "false") +
			(getenv("ROUND_SETTINGS") ? std::string(",\"settings\":\"") + getenv("ROUND_SETTINGS") + "\"" : "") +
			(getenv("ROUND_OTHERS") ? std::string(",\"others\":\"") + getenv("ROUND_OTHERS") + "\"" : "") +
			(getenv("ROUND_PATCH") ? std::string(",\"patch\":\"") + getenv("ROUND_PATCH") + "\",\"patched\":\"" + getenv("ROUND_PATCHED") + "\"" : "") +
			(pictures.empty() ? "" : ",\"picture\":\"" + (pictures / ("round" + std::to_string(i) + ".png")).string() + "\"") + "}";
		if (!start(config.c_str(), Event, nullptr)) return 1;
		int16_t sound[960];
		// The first Metal start on a fresh system takes seconds, so the time to play counts from the first frame.
		const auto started = std::chrono::steady_clock::now();
		auto until = started + std::chrono::seconds(60);
		long first = -1;
		// It also compiles the shaders during the first frames, so a shared game goes on until enough pictures came.
		const auto latest = started + std::chrono::seconds(60);
		const auto goes = [&] {
			const auto now = std::chrono::steady_clock::now();
			return now < until || (side && first >= 0 && shared <= 10 && now < latest);
		};
		while (goes() && !ended && !failed && !quit_itself) {
			if (first < 0 && frames > 0) {
				first = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
				until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
			}
			audio(sound, 480, 48000);
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		int late = 0;
#ifdef __APPLE__
		// Every second game ends while its picture is still shared.
		if (side && i % 2) {
			share(0, 0, nullptr, nullptr);
			late = shared;
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			late = shared - late;
		}
#endif
		const auto quit = std::chrono::steady_clock::now();
		end();
		const long took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - quit).count();
		if (!same && getenv("ROUND_CLOSE")) dlclose(handle);
		fs::remove_all(folder);
		// A joined thread is still counted for a moment.
		Left left = Look();
		for (int wait = 0; wait < 100 && left.threads > allowed; wait++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
			left = Look();
		}
#ifdef __APPLE__
		// The system's own (Metal, Dispatch) come with the first game and stay, so the second round sets the mark.
		if (i < 2) allowed = left.threads, files = left.files;
#endif
		const bool drew = pictures.empty() || fs::exists(pictures / ("round" + std::to_string(i) + ".png"));
		const bool good = failed == (ending == "failed") && quit_itself == (ending == "quit") && ended == 1 && frames > 0 && drew && (!side || (shared > 10 && !wrong && !late)) && left.threads <= allowed && left.files <= files;
		printf("%3d %s first %5ld ms frames %4ld quit %4ld ms threads %ld files %ld resident %ld MB own %ld MB shared %d wrong %d late %d %s\n", i, good ? "ok " : "BAD", first, (long)frames,
			took, left.threads, left.files, left.resident, left.own, (int)shared, (int)wrong, late, fs::path(game).filename().c_str());
		fflush(stdout);
		if (!good) {
			bad++;
			Name();
		}
	}
	printf("bad rounds: %d of %d\n", bad, count);
	return bad ? 1 : 0;
}
