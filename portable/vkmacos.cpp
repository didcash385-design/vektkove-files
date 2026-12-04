#include <SDL3/SDL.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits.h>
#include <mach-o/dyld.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

struct Selection {
    std::atomic<bool> done{false};
    std::string path;
    std::string error;
};

static void SDLCALL selected_file(void *userdata, const char *const *files, int) {
    auto *selection = static_cast<Selection *>(userdata);
    if (!files) {
        selection->error = SDL_GetError();
        if (selection->error.empty()) selection->error = "The file dialog failed.";
    }
    else if (files[0]) selection->path = files[0];
    selection->done.store(true, std::memory_order_release);
}

static void report(const std::string &message, bool error, bool graphical) {
    bool initialized_here = graphical && !SDL_WasInit(SDL_INIT_VIDEO);
    if (graphical && (!initialized_here || SDL_Init(SDL_INIT_VIDEO))) {
        if (SDL_ShowSimpleMessageBox(error ? SDL_MESSAGEBOX_ERROR : SDL_MESSAGEBOX_INFORMATION,
                                     error ? "Vektkove Error" : "Vektkove Output",
                                     message.c_str(), nullptr)) {
            if (initialized_here) SDL_Quit();
            return;
        }
        std::fprintf(stderr, "Could not display message: %s\n", SDL_GetError());
        if (initialized_here) SDL_Quit();
    } else if (graphical) {
        std::fprintf(stderr, "Could not initialize video: %s\n", SDL_GetError());
    }
    std::fprintf(error ? stderr : stdout, "%s", message.c_str());
}

static int run_program(const std::string &path, bool graphical) {
    char absolute[PATH_MAX];
    if (!realpath(path.c_str(), absolute)) {
        report("Could not open " + path + ": " + std::strerror(errno) + "\n", true, graphical);
        return 1;
    }
    char executable[PATH_MAX];
    char resolved[PATH_MAX];
    uint32_t size = sizeof(executable);
    if (_NSGetExecutablePath(executable, &size) != 0 || !realpath(executable, resolved)) {
        report("Could not locate the bundled runner.\n", true, graphical);
        return 1;
    }
    std::string runner(resolved);
    runner.resize(runner.find_last_of('/') + 1);
    runner += "vk";
    std::string directory(absolute);
    directory.resize(directory.find_last_of('/'));
    if (directory.empty()) directory = "/";
    int output[2];
    if (pipe(output) != 0) {
        report(std::string("Could not create output pipe: ") + std::strerror(errno) + "\n", true, graphical);
        return 1;
    }
    pid_t pid = fork();
    if (pid == -1) {
        int error = errno;
        close(output[0]);
        close(output[1]);
        report(std::string("Could not start runner: ") + std::strerror(error) + "\n", true, graphical);
        return 1;
    }
    if (pid == 0) {
        close(output[0]);
        if (dup2(output[1], STDOUT_FILENO) == -1 || dup2(output[1], STDERR_FILENO) == -1 ||
            chdir(directory.c_str()) != 0) {
            const char message[] = "Could not prepare the program process.\n";
            write(output[1], message, sizeof(message) - 1);
            _exit(127);
        }
        close(output[1]);
        char *const args[] = {const_cast<char *>(runner.c_str()), const_cast<char *>("run"),
                              absolute, const_cast<char *>("--emulate"), nullptr};
        execv(runner.c_str(), args);
        const char message[] = "Could not execute the bundled Vektkove runner.\n";
        write(STDERR_FILENO, message, sizeof(message) - 1);
        _exit(127);
    }
    close(output[1]);
    std::string text;
    bool truncated = false;
    bool read_error = false;
    char buffer[4096];
    for (;;) {
        ssize_t count = read(output[0], buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) { read_error = true; break; }
        if (count == 0) break;
        size_t available = 1024 * 1024 - text.size();
        size_t take = static_cast<size_t>(count) < available ? static_cast<size_t>(count) : available;
        text.append(buffer, take);
        if (take < static_cast<size_t>(count)) truncated = true;
    }
    close(output[0]);
    int status = 0;
    pid_t waited;
    do { waited = waitpid(pid, &status, 0); } while (waited == -1 && errno == EINTR);
    bool failed = read_error || waited == -1 || !WIFEXITED(status) || WEXITSTATUS(status) != 0;
    if (truncated) text += "\n[Output truncated at 1 MiB.]\n";
    if (read_error) text += "\nCould not read all program output.\n";
    if (waited == -1) text += "\nCould not determine the runner's exit status.\n";
    else if (!WIFEXITED(status)) text += "\nThe runner terminated unexpectedly.\n";
    else if (WEXITSTATUS(status) != 0 && text.empty()) text = "The runner failed without output.\n";
    if (!text.empty()) report(text, failed, graphical);
    return failed ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && std::strcmp(argv[1], "--run") == 0) return run_program(argv[2], false);
    if (argc != 1) {
        std::fprintf(stderr, "Usage: Vektkove [--run program.vk]\n");
        return 1;
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "Could not initialize video: %s\n", SDL_GetError());
        return 1;
    }
    Selection selection;
    const SDL_DialogFileFilter filters[] = {{"Vektkove programs", "vk;vkb"}};
    SDL_ShowOpenFileDialog(selected_file, &selection, nullptr, filters, 1, nullptr, false);
    while (!selection.done.load(std::memory_order_acquire)) {
        SDL_Event event;
        SDL_WaitEventTimeout(&event, 100);
    }
    if (!selection.error.empty()) {
        report("Could not select a program: " + selection.error + "\n", true, true);
        SDL_Quit();
        return 1;
    }
    int status = selection.path.empty() ? 0 : run_program(selection.path, true);
    SDL_Quit();
    return status;
}
