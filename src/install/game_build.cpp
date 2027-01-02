#include "install/game_build.hpp"

#include "analysis/program.hpp"
#include "install/installer.hpp"
#include "install/source.hpp"
#include "loader/eh_frame.hpp"
#include "loader/mod0.hpp"
#include "recomp/game_patches.hpp"
#include "recomp/lifter.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <exception>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>

namespace b2::install {

namespace fs = std::filesystem;

namespace {

std::wstring quoted(const fs::path& path) { return L"\"" + path.wstring() + L"\""; }

std::string last_lines(const fs::path& log) {
    std::ifstream in(log, std::ios::binary);
    std::string text(std::istreambuf_iterator<char>(in), {});
    constexpr usize kMost = 1500;
    return text.size() > kMost ? "..." + text.substr(text.size() - kMost) : text;
}

// Windows closes the programs in a job together with it: also when the installer is closed or ends unexpectedly.
class Job {
public:
    Job() : handle_(CreateJobObjectW(nullptr, nullptr)) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(handle_, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    }
    ~Job() { CloseHandle(handle_); }
    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;
    HANDLE handle() const { return handle_; }

private:
    HANDLE handle_;
};

// Runs a program without a window; what it prints goes to `log` and into the error when it fails. Calls `waiting` from time to time,
// which may throw to stop it.
void run(const Job& job, const std::function<bool()>& cancelled, const std::wstring& command, const fs::path& folder, const fs::path& log,
         const std::function<void()>& waiting = {}) {
    PROCESS_INFORMATION process{};
    {
        // Handles that a child may inherit would leak into the compilers started by other threads meanwhile
        static std::mutex mutex;
        const std::lock_guard lock(mutex);
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        const HANDLE out = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (out == INVALID_HANDLE_VALUE) throw InstallError("Could not write " + log.string() + ".");
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = startup.hStdError = out;
        std::wstring writable = command;
        const BOOL ok = CreateProcessW(nullptr, writable.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS,
                                       nullptr, folder.c_str(), &startup, &process);
        const DWORD error = GetLastError();
        CloseHandle(out);
        if (!ok) throw InstallError("Could not start the compiler (Windows error " + std::to_string(error) + "). An antivirus may have blocked it.");
    }
    AssignProcessToJobObject(job.handle(), process.hProcess);  // Before it starts others
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);
    while (WaitForSingleObject(process.hProcess, 100) == WAIT_TIMEOUT) {
        std::exception_ptr stop;
        try {
            if (cancelled()) throw InstallCancelled();
            if (waiting) waiting();
        } catch (...) {
            stop = std::current_exception();
        }
        if (!stop) continue;
        TerminateJobObject(job.handle(), 1);
        WaitForSingleObject(process.hProcess, 5000);  // Until then its files cannot be deleted
        CloseHandle(process.hProcess);
        std::rethrow_exception(stop);
    }
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    if (code != 0 && cancelled()) throw InstallCancelled();  // Another thread stopped it
    if (code != 0) throw InstallError("Compiling the game failed (code " + std::to_string(code) + "):\n" + last_lines(log));
}

// Calls work(i, failed) for 0 <= i < count on several threads and passes on the first failure. `failed` tells the others
// to stop what they are doing.
template <typename Fn>
void for_each_parallel(usize count, unsigned threads, Fn work) {
    std::atomic<usize> next = 0;
    std::atomic<bool> failed = false;
    std::mutex failure_mutex;
    std::exception_ptr failure;
    std::vector<std::thread> workers;
    for (unsigned t = 0; t < std::max(threads, 1u); ++t) {
        workers.emplace_back([&] {
            try {
                for (usize i; (i = next++) < count;) work(i, failed);
            } catch (...) {
                next = count;
                const std::lock_guard lock(failure_mutex);
                if (!failure) failure = std::current_exception();
                failed = true;  // Only now: the others end with an error too, which must not take the place of this one
            }
        });
    }
    for (std::thread& w : workers) w.join();
    if (failure) std::rethrow_exception(failure);
}

void translate(const NsoModule& game, const fs::path& folder) {
    Mod0Info mod0{};
    EhFrameInfo eh{};
    std::string error;
    if (!parse_mod0(game, mod0, error) || !parse_eh_frame(game, mod0, eh, error)) throw InstallError("Could not read the program of the game: " + error);
    recomp::RecompOptions options{};
    options.num_shards = 96;  // Keeps the largest compiler below about 750 MB
    recomp::RecompStats stats{};
    if (!recomp::emit_recompiled_project(game, mod0, analysis::analyze_program(game, mod0, eh), folder, options, stats, error)) {
        throw InstallError("Could not translate the program of the game: " + error);
    }
    if (stats.insns_unsupported != 0) throw InstallError("The program of the game has instructions that are not supported.");
    if (stats.game_patches != recomp::game_patch_count()) throw InstallError("The program of the game is not the expected version.");
}

}  // namespace

unsigned default_jobs() {
    constexpr u64 kMemoryPerJob = u64{800} << 20;
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    GlobalMemoryStatusEx(&memory);
    const u64 by_memory = std::max<u64>(memory.ullAvailPhys / kMemoryPerJob, 1);
    return static_cast<unsigned>(std::min<u64>(by_memory, std::max(std::thread::hardware_concurrency(), 1u)));
}

void build_game(const NsoModule& game, const BuildOptions& options, const std::function<void(usize, usize)>& progress) {
    fs::remove_all(options.work);
    fs::create_directories(options.work);
    translate(game, options.work);

    std::vector<fs::directory_entry> sources;
    for (const fs::directory_entry& e : fs::directory_iterator(options.work)) {
        if (e.path().extension() == ".cpp" && e.path().stem() != "recomp_hle_stubs") sources.push_back(e);  // Stubs are for tests
    }
    // The longest first, so that no processor is left with a big one at the end
    std::ranges::sort(sources, std::ranges::greater{}, [](const fs::directory_entry& e) { return e.file_size(); });
    const usize total = 2 * sources.size() + 1;  // The linker does the second half of each one
    progress(0, total);

    // -mfma and -ffp-contract decide how the game rounds its numbers, and are the same as in b2_game_code in CMake. The others are for speed:
    // the profile says what the game does most, and the linker compiles the files knowing what each one calls in the others.
    const std::wstring compiler = quoted(options.engine / "compiler" / "bin" / "x86_64-w64-mingw32-clang++.exe") + L" -O2 -flto=thin";
    const std::wstring compile = compiler + L" -std=c++20 -mfma -ffp-contract=off -fprofile-use=" + quoted(options.engine / "game.profdata") +
                                 L" -w -DNDEBUG -DNOMINMAX -DWIN32_LEAN_AND_MEAN -D_CRT_SECURE_NO_WARNINGS -I. -I" + quoted(options.engine / "include");
    const unsigned jobs = options.jobs ? options.jobs : default_jobs();
    const Job job;
    std::mutex progress_mutex;
    usize done = 0;
    for_each_parallel(sources.size(), jobs, [&](usize i, const std::atomic<bool>& failed) {
        const fs::path name = sources[i].path().filename();
        run(job, [&] { return failed || options.cancelled(); }, compile + L" -c " + name.wstring() + L" -o " + name.stem().wstring() + L".o", options.work, options.work / name.stem().concat(".log"));
        const std::lock_guard lock(progress_mutex);
        progress(++done, total);
    });

    const fs::path finished = options.work / "finished";  // The linker puts there what it compiled, one file at a time
    fs::create_directory(finished);
    std::wstring link = compiler + L" -static -Wl,--thinlto-jobs=" + std::to_wstring(jobs) + L" -Wl,--thinlto-cache-dir=" + finished.filename().wstring() +
                        L" -Wl,--pdb=b2recomp.pdb -Wl,-Xlink=/pdbaltpath:b2recomp.pdb -o b2recomp.exe";
    for (const fs::directory_entry& e : sources) link += L" " + e.path().stem().wstring() + L".o";
    for (const fs::directory_entry& e : fs::directory_iterator(options.engine / "lib")) link += L" " + quoted(e.path());
    for (const wchar_t* library : {L"dbghelp", L"winmm", L"user32", L"gdi32", L"imm32", L"ole32", L"oleaut32", L"version", L"uuid",
                                   L"advapi32", L"setupapi", L"shell32", L"dinput8",
                                   L"d2d1", L"d3d11", L"dxgi", L"dwrite", L"dxguid"}) {
        link += std::wstring(L" -l") + library;
    }
    run(job, options.cancelled, link, options.work, options.work / "link.log", [&] {
        const auto files = static_cast<usize>(std::distance(fs::directory_iterator(finished), {}));
        progress(done + std::min(files, sources.size()), total);
    });

    // They replace an earlier installation only now that everything worked
    for (const auto& [from, to] : {std::pair{options.work / "b2recomp.exe", options.program},
                                   std::pair{options.work / "b2recomp.pdb", fs::path(options.program).replace_extension(".pdb")}}) {
        if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
            throw InstallError("Could not write " + to.string() + ". Is the game still open?");
        }
    }
    progress(total, total);
}

}  // namespace b2::install
