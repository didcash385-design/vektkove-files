#define main vkport_cli_main
#include "vkport.cpp"
#undef main

#include <SDL3/SDL.h>
#include <atomic>
#include "vkcompat.h"

static int queue_game_events(void *userdata) {
    (void)userdata;
    SDL_Delay(350);
    SDL_Event event = {0};
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = 16;
    event.button.y = 90;
    int status = SDL_PushEvent(&event) ? 0 : 1;
    SDL_Delay(20);
    event = (SDL_Event){0};
    event.type = SDL_EVENT_QUIT;
    return SDL_PushEvent(&event) ? status : 1;
}

static int queue_keyboard_events(void *userdata) {
    std::atomic<int> *status_out = (std::atomic<int> *)userdata;
    SDL_Delay(200);
    SDL_Event event = {0};
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.key = SDLK_SEMICOLON;
    int status = SDL_PushEvent(&event) ? 0 : 1;
    SDL_Delay(200);
    if (!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO)) status = 1;
    status_out->store(status);
    event = (SDL_Event){0};
    event.type = SDL_EVENT_QUIT;
    return SDL_PushEvent(&event) ? status : 1;
}

static int queue_rotated_overlay_click(void *userdata) {
    std::atomic<int> *status_out = (std::atomic<int> *)userdata;
    SDL_Delay(350);
    SDL_Event event = {0};
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = 120;
    event.button.y = 90;
    int status = SDL_PushEvent(&event) ? 0 : 1;
    SDL_Delay(120);
    status_out->store(status);
    event = (SDL_Event){0};
    event.type = SDL_EVENT_QUIT;
    if (!SDL_PushEvent(&event)) {
        status_out->store(1);
        return 1;
    }
    return status;
}

static int queue_worker_ui_events(void *userdata) {
    std::atomic<int> *finished = (std::atomic<int> *)userdata;
    SDL_Delay(350);
    SDL_Event event = {0};
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = 16;
    event.button.y = 16;
    if (!SDL_PushEvent(&event)) return 1;
    for (int attempt = 0; attempt < 100 && !finished->load(); attempt++)
        SDL_Delay(10);
    if (finished->load()) return 0;
    event = (SDL_Event){0};
    event.type = SDL_EVENT_QUIT;
    return SDL_PushEvent(&event) ? 0 : 1;
}

int main(void) {
    char argument_error[128] = {0};
    size_t invalid_ui_total = 0;
    if (vk_runtime_execute(NULL, 1, NULL, argument_error, sizeof(argument_error), &invalid_ui_total, 0) ||
            strcmp(argument_error, "Invalid runtime arguments.")) {
        fprintf(stderr, "Runtime argument validation failed: %s\n", argument_error);
        return 1;
    }
    const char program[] =
        "text username \"guest\"\n"
        "import ui\n"
        "window \"callback-test\" 240 120\n"
        "ui_input \"Name\" 8 8 100 28\n"
        "ui_id \"name\"\n"
        "ui_bind \"name\" username\n"
        "ui_button \"Submit\" 8 48 100 28 \"default\"\n"
        "ui_id \"submit\"\n"
        "ui_onclick \"submit\" submitted\n"
        "ui_keyboard \"piano\" 60\n"
        "halt\n"
        "label submitted\n"
        "text greeting \"Hello \"\n"
        "concat greeting $username\n"
        "out $greeting\n"
        "out $event_button_id\n"
        "out $event_button_text\n"
        "halt\n";
    Buffer bytecode = {0}, output = {0};
    char error[512] = {0};
    size_t ui_total = 0;
    if (!vk_compile_source(program, sizeof(program) - 1, &bytecode, error, sizeof(error))) {
        fprintf(stderr, "Could not compile emulator integration fixture: %s\n", error);
        free(bytecode.data);
        return 1;
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL initialization failed: %s\n", SDL_GetError());
        free(bytecode.data);
        return 1;
    }

    SDL_Event event = {0};
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = 16;
    event.button.y = 16;
    if (!SDL_PushEvent(&event)) return 1;
    for (int deletion = 0; deletion < 5; deletion++) {
        event = (SDL_Event){0};
        event.type = SDL_EVENT_KEY_DOWN;
        event.key.key = SDLK_BACKSPACE;
        if (!SDL_PushEvent(&event)) return 1;
    }
    event = (SDL_Event){0};
    event.type = SDL_EVENT_TEXT_INPUT;
    event.text.text = "Ada";
    if (!SDL_PushEvent(&event)) return 1;
    event = (SDL_Event){0};
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.key = SDLK_A;
    if (!SDL_PushEvent(&event)) return 1;
    event = (SDL_Event){0};
    event.type = SDL_EVENT_TEXT_INPUT;
    event.text.text = "!";
    if (!SDL_PushEvent(&event)) return 1;
    event = (SDL_Event){0};
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = 16;
    event.button.y = 56;
    if (!SDL_PushEvent(&event)) return 1;
    event = (SDL_Event){0};
    event.type = SDL_EVENT_QUIT;
    if (!SDL_PushEvent(&event)) return 1;

    int ok = vk_runtime_execute(bytecode.data, bytecode.size, &output, error, sizeof(error),
                          &ui_total, 1);
    const char expected[] = "Hello Ada!\nsubmit\nSubmit\n";
    int passed = ok && ui_total > 0 && output.size == sizeof(expected) - 1 &&
        !memcmp(output.data, expected, sizeof(expected) - 1);
    if (!passed) {
        fprintf(stderr, "Emulator callback test failed (ok=%d, ui=%zu, bytes=%zu): %s\n",
                ok, ui_total, output.size, error);
        if (output.size) fwrite(output.data, 1, output.size, stderr);
    }

    const char game_program[] =
        "set frames 0\n"
        "set hits 0\n"
        "import ui\n"
        "window \"game-callback-test\" 240 120\n"
        "ui_scene2d 0 0 240 70\n"
        "ui_rect2d \"wall\" 80 20 12 30 \"#FF7059\"\n"
        "ui_physics2d \"wall\" 0 0.25\n"
        "ui_circle2d \"ball\" 10 20 10 \"#32C8B2\"\n"
        "ui_velocity2d \"ball\" 220 0\n"
        "ui_button \"Inspect\" 8 82 100 28 \"default\"\n"
        "ui_id \"inspect\"\n"
        "ui_onclick \"inspect\" report\n"
        "ui_frame2d\n"
        "add frames 1\n"
        "if $collision_entered hit\n"
        "jump done\n"
        "label hit\n"
        "set hits 1\n"
        "ui_force2d \"ball\" -40 -18\n"
        "label done\n"
        "ui_end_frame2d\n"
        "halt\n"
        "label report\n"
        "out $frames\n"
        "out $hits\n"
        "halt\n";
    Buffer game_bytecode = {0}, game_output = {0};
    char game_error[512] = {0};
    size_t game_ui_total = 0;
    if (passed && !vk_compile_source(game_program, sizeof(game_program) - 1,
            &game_bytecode, game_error, sizeof(game_error))) {
        fprintf(stderr, "Could not compile 2D game callback fixture: %s\n",
                game_error);
        passed = 0;
    }
    SDL_Thread *event_thread = NULL;
    if (passed) {
        event_thread = SDL_CreateThread(queue_game_events,
                "vk-emulator-game-events", NULL);
        if (!event_thread) {
            fprintf(stderr, "Could not start 2D game event thread: %s\n",
                    SDL_GetError());
            passed = 0;
        }
    }
    if (passed) {
        int game_ok = vk_runtime_execute(game_bytecode.data, game_bytecode.size,
                &game_output, game_error, sizeof(game_error), &game_ui_total, 1);
        SDL_WaitThread(event_thread, NULL);
        event_thread = NULL;
        char output_text[128] = {0};
        if (game_output.size >= sizeof(output_text)) {
            passed = 0;
        } else {
            memcpy(output_text, game_output.data, game_output.size);
            unsigned long frames = 0, hits = 0;
            int parsed = sscanf(output_text, "%lu\n%lu", &frames, &hits);
            passed = game_ok && game_ui_total > 0 && parsed == 2 &&
                    frames >= 5 && hits == 1;
        }
        if (!passed) {
            fprintf(stderr, "2D game frame/physics callback test failed "
                    "(ok=%d, ui=%zu, output=%s): %s\n",
                    game_ok, game_ui_total, output_text, game_error);
        }
    }
    if (event_thread) {
        SDL_Event quit = {0};
        quit.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&quit);
        SDL_WaitThread(event_thread, NULL);
    }
    const char game3d_program[] =
        "set frames 0\n"
        "set hits 0\n"
        "import ui\n"
        "window \"3d-game-callback-test\" 240 120\n"
        "ui_scene3d 0 0 240 70\n"
        "ui_camera3d 0 0 100\n"
        "ui_light3d 4 7 9 900\n"
        "ui_box3d 0 20 20 10 10 10 \"#FF7059\"\n"
        "ui_id \"fixed\"\n"
        "ui_physics3d \"fixed\" 0 0.25\n"
        "ui_box3d 5 20 20 10 10 10 \"#32C8B2\"\n"
        "ui_id \"mover\"\n"
        "ui_physics3d \"mover\" 1 0.25\n"
        "ui_velocity3d \"mover\" 0 0 0\n"
        "ui_mesh3d \"portable/triangle.obj\" 30 20 20 5 \"#5387D8\"\n"
        "ui_id \"mesh\"\n"
        "ui_button \"Inspect\" 8 82 100 28 \"default\"\n"
        "ui_id \"inspect\"\n"
        "ui_onclick \"inspect\" report\n"
        "ui_frame3d\n"
        "add frames 1\n"
        "if $collision_entered hit\n"
        "jump done\n"
        "label hit\n"
        "add hits 1\n"
        "ui_move3d \"mover\" 0.25 0 0\n"
        "ui_remove3d \"mesh\"\n"
        "label done\n"
        "ui_end_frame3d\n"
        "halt\n"
        "label report\n"
        "out $frames\n"
        "out $hits\n"
        "halt\n";
    Buffer game3d_bytecode = {0}, game3d_output = {0};
    char game3d_error[512] = {0};
    size_t game3d_ui_total = 0;
    if (passed && !vk_compile_source(game3d_program,
            sizeof(game3d_program) - 1, &game3d_bytecode, game3d_error,
            sizeof(game3d_error))) {
        fprintf(stderr, "Could not compile 3D game callback fixture: %s\n",
                game3d_error);
        passed = 0;
    }
    if (passed) {
        event_thread = SDL_CreateThread(queue_game_events,
                "vk-emulator-3d-events", NULL);
        if (!event_thread) {
            fprintf(stderr, "Could not start 3D game event thread: %s\n",
                    SDL_GetError());
            passed = 0;
        }
    }
    if (passed) {
        int game3d_ok = vk_runtime_execute(game3d_bytecode.data,
                game3d_bytecode.size, &game3d_output, game3d_error,
                sizeof(game3d_error), &game3d_ui_total, 1);
        SDL_WaitThread(event_thread, NULL);
        event_thread = NULL;
        char output_text[128] = {0};
        if (game3d_output.size >= sizeof(output_text)) {
            passed = 0;
        } else {
            memcpy(output_text, game3d_output.data, game3d_output.size);
            unsigned long frames = 0, hits = 0;
            int parsed = sscanf(output_text, "%lu\n%lu", &frames, &hits);
            passed = game3d_ok && game3d_ui_total > 0 && parsed == 2 &&
                    frames >= 5 && hits == 1;
        }
        if (!passed) {
            fprintf(stderr, "3D game frame/physics callback test failed "
                    "(ok=%d, ui=%zu, output=%s): %s\n",
                    game3d_ok, game3d_ui_total, output_text, game3d_error);
        }
    }
    if (event_thread) {
        SDL_Event quit = {0};
        quit.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&quit);
        SDL_WaitThread(event_thread, NULL);
    }
    const char keyboard_program[] =
        "import ui\n"
        "window \"keyboard-test\" 240 120\n"
        "ui_keyboard \"piano\" 60\n"
        "halt\n";
    Buffer keyboard_bytecode = {0}, keyboard_output = {0};
    char keyboard_error[512] = {0};
    size_t keyboard_ui_total = 0;
    std::atomic<int> keyboard_event_status(-1);
    if (passed && !vk_compile_source(keyboard_program, sizeof(keyboard_program) - 1,
            &keyboard_bytecode, keyboard_error, sizeof(keyboard_error))) {
        fprintf(stderr, "Could not compile keyboard fixture: %s\n", keyboard_error);
        passed = 0;
    }
    if (passed) {
        event_thread = SDL_CreateThread(queue_keyboard_events, "vk-emulator-keyboard-events", &keyboard_event_status);
        if (!event_thread) {
            fprintf(stderr, "Could not start keyboard event thread: %s\n", SDL_GetError());
            passed = 0;
        }
    }
    if (passed) {
        int keyboard_ok = vk_runtime_execute(keyboard_bytecode.data, keyboard_bytecode.size,
                &keyboard_output, keyboard_error, sizeof(keyboard_error), &keyboard_ui_total, 1);
        SDL_WaitThread(event_thread, NULL);
        event_thread = NULL;
        if (!keyboard_ok || keyboard_event_status.load() || !keyboard_ui_total) {
            fprintf(stderr, "Keyboard integration test failed (ok=%d, event=%d, ui=%zu): %s\n",
                    keyboard_ok, keyboard_event_status.load(), keyboard_ui_total, keyboard_error);
            passed = 0;
        }
    }
    const char rotate_program[] =
        "import ui\n"
        "window \"rotation-test\" 200 150\n"
        "ui_button \"Under\" 110 80 30 20 \"default\"\n"
        "ui_id \"under\"\n"
        "ui_onclick \"under\" clicked\n"
        "ui_label \"Rotating\" 50 60 100 20\n"
        "auto_turn 2.8\n"
        "halt\n"
        "label clicked\n"
        "out \"unexpected click\"\n"
        "halt\n";
    Buffer rotate_bytecode = {0}, rotate_output = {0};
    char rotate_error[512] = {0};
    size_t rotate_ui_total = 0;
    std::atomic<int> rotate_event_status(-1);
    if (passed && !vk_compile_source(rotate_program, sizeof(rotate_program) - 1,
            &rotate_bytecode, rotate_error, sizeof(rotate_error))) {
        fprintf(stderr, "Could not compile rotating control fixture: %s\n", rotate_error);
        passed = 0;
    }
    if (passed) {
        if (!SDL_Init(SDL_INIT_VIDEO)) {
            fprintf(stderr, "SDL initialization failed: %s\n", SDL_GetError());
            passed = 0;
        }
    }
    if (passed) {
        event_thread = SDL_CreateThread(queue_rotated_overlay_click, "vk-rotating-click", &rotate_event_status);
        if (!event_thread) {
            fprintf(stderr, "Could not start rotating control test: %s\n", SDL_GetError());
            passed = 0;
        }
    }
    if (passed) {
        int rotate_ok = vk_runtime_execute(rotate_bytecode.data, rotate_bytecode.size,
                &rotate_output, rotate_error, sizeof(rotate_error), &rotate_ui_total, 1);
        SDL_WaitThread(event_thread, NULL);
        event_thread = NULL;
        if (!rotate_ok || rotate_event_status.load() || rotate_output.size || !rotate_ui_total) {
            fprintf(stderr, "Rotating control runtime test failed (ok=%d, events=%d, ui=%zu, output=%zu): %s\n",
                    rotate_ok, rotate_event_status.load(), rotate_ui_total, rotate_output.size, rotate_error);
            passed = 0;
        }
    }
    const char worker_ui_program[] =
        "import ui\n"
        "function worker_ui\n"
        "window \"worker-ui-test\" 120 80\n"
        "ui_button \"Worker\" 8 8 100 28 \"default\"\n"
        "ui_id \"worker\"\n"
        "ui_onclick \"worker\" clicked\n"
        "halt\n"
        "label clicked\n"
        "out $event_button_id\n"
        "return 7\n"
        "end_function\n"
        "task_start ui_task worker_ui\n"
        "task_wait result $ui_task\n"
        "out $result\n";
    Buffer worker_ui_bytecode = {0}, worker_ui_output = {0};
    char worker_ui_error[512] = {0};
    SDL_Thread *worker_ui_thread = NULL;
    std::atomic<int> worker_ui_finished(0);
    if (passed && !vk_compile_source(worker_ui_program,
            sizeof(worker_ui_program) - 1, &worker_ui_bytecode,
            worker_ui_error, sizeof(worker_ui_error))) {
        fprintf(stderr, "Could not compile worker UI fixture: %s\n",
                worker_ui_error);
        passed = 0;
    }
    if (passed) {
        worker_ui_thread = SDL_CreateThread(queue_worker_ui_events,
                "vk-emulator-worker-ui-events", &worker_ui_finished);
        if (!worker_ui_thread) {
            fprintf(stderr, "Could not start worker UI event thread: %s\n",
                    SDL_GetError());
            passed = 0;
        }
    }
    if (passed) {
        int worker_ui_ok = vk_runtime_execute(worker_ui_bytecode.data,
                worker_ui_bytecode.size, &worker_ui_output, worker_ui_error,
                sizeof(worker_ui_error), &ui_total, 1);
        worker_ui_finished.store(1);
        int event_status = 1;
        SDL_WaitThread(worker_ui_thread, &event_status);
        worker_ui_thread = NULL;
        const char worker_ui_expected[] = "worker\n7\n";
        passed = worker_ui_ok && !event_status &&
                worker_ui_output.size == sizeof(worker_ui_expected) - 1 &&
                !memcmp(worker_ui_output.data, worker_ui_expected,
                        sizeof(worker_ui_expected) - 1);
        if (!passed) {
            fprintf(stderr, "Worker UI callback test failed (ok=%d, event=%d, "
                    "bytes=%zu): %s\n", worker_ui_ok, event_status,
                    worker_ui_output.size, worker_ui_error);
            if (worker_ui_output.size)
                fwrite(worker_ui_output.data, 1, worker_ui_output.size, stderr);
        }
    }
    if (worker_ui_thread) {
        SDL_Event quit = {0};
        quit.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&quit);
        SDL_WaitThread(worker_ui_thread, NULL);
    }
    free(rotate_bytecode.data);
    free(rotate_output.data);
    free(worker_ui_bytecode.data);
    free(worker_ui_output.data);
    free(keyboard_bytecode.data);
    free(keyboard_output.data);
    free(bytecode.data);
    free(output.data);
    free(game_bytecode.data);
    free(game_output.data);
    free(game3d_bytecode.data);
    free(game3d_output.data);
    return passed ? 0 : 1;
}
