#include "vkemulator.h"

#include <SDL3/SDL.h>

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "vkcompat.h"

static int click_rotated_button(void *) {
    SDL_Delay(300);
    SDL_Event event = {0};
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = 120;
    event.button.y = 90;
    int ok = SDL_PushEvent(&event);
    SDL_Delay(200);
    event = (SDL_Event){0};
    event.type = SDL_EVENT_QUIT;
    return SDL_PushEvent(&event) && ok ? 0 : 1;
}

int main(void) {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL initialization failed: %s\n", SDL_GetError());
        return 1;
    }

    VkEmulator emulator;
    vk_emulator_init(&emulator);
    if (!vk_emulator_set_window(&emulator, "emulator-test", 240, 120) ||
            !vk_emulator_add_widget(&emulator, VK_EMULATOR_INPUT, "Name", 8, 8, 100, 28, NULL) ||
            !vk_emulator_set_last_id(&emulator, "name") ||
            !vk_emulator_bind(&emulator, "name", "username") ||
            !vk_emulator_add_widget(&emulator, VK_EMULATOR_BUTTON, "Submit", 8, 48, 100, 28, NULL) ||
            !vk_emulator_set_last_id(&emulator, "submit") ||
            !vk_emulator_set_callback(&emulator, "submit", "submitted")) {
        fprintf(stderr, "Could not set up emulator test UI.\n");
        vk_emulator_destroy(&emulator);
        return 1;
    }

    SDL_Event event = {0};
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = 16;
    event.button.y = 16;
    if (!SDL_PushEvent(&event)) {
        fprintf(stderr, "Could not queue input focus event: %s\n", SDL_GetError());
        vk_emulator_destroy(&emulator);
        return 1;
    }
    event = (SDL_Event){0};
    event.type = SDL_EVENT_TEXT_INPUT;
    event.text.text = "Ada";
    if (!SDL_PushEvent(&event)) {
        fprintf(stderr, "Could not queue text input event: %s\n", SDL_GetError());
        vk_emulator_destroy(&emulator);
        return 1;
    }
    event = (SDL_Event){0};
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = 16;
    event.button.y = 56;
    if (!SDL_PushEvent(&event)) {
        fprintf(stderr, "Could not queue button event: %s\n", SDL_GetError());
        vk_emulator_destroy(&emulator);
        return 1;
    }

    vk_emulator_host_start();
    VkEmulatorEvent result = {0};
    char error[512] = {0};
    int ok = vk_emulator_wait(&emulator, &result, error, sizeof(error));
    const char *input = emulator.widget_count ? emulator.widgets[0].value : NULL;
    int passed = ok && result.button_id && !strcmp(result.button_id, "submit") &&
        input && !strcmp(input, "Ada") &&
        emulator.widgets[1].callback && !strcmp(emulator.widgets[1].callback, "submitted");
    if (!passed) {
        fprintf(stderr, "Emulator input/click test failed: %s\n", error);
        vk_emulator_destroy(&emulator);
        vk_emulator_host_stop();
        return 1;
    }
    char oversized[4098];
    memset(oversized, 'x', sizeof(oversized) - 1);
    oversized[sizeof(oversized) - 1] = '\0';
    event = (SDL_Event){0};
    event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = 16;
    event.button.y = 16;
    int focus_queued = SDL_PushEvent(&event);
    event = (SDL_Event){0};
    event.type = SDL_EVENT_TEXT_INPUT;
    event.text.text = oversized;
    int text_queued = SDL_PushEvent(&event);
    memset(error, 0, sizeof(error));
    if (!focus_queued || !text_queued) {
        snprintf(error, sizeof(error), "Could not queue oversized input test events: %s", SDL_GetError());
        passed = 0;
    } else {
        int oversized_ok = vk_emulator_wait(&emulator, &result, error, sizeof(error));
        if (oversized_ok || strcmp(error, "UI input exceeds the 4096-byte limit.")) passed = 0;
    }
    if (!passed) fprintf(stderr, "Emulator event/input validation test failed: %s\n", error);

    if (passed &&
            (!vk_emulator_set_key_shortcut(&emulator, "F1", "Help") ||
             !vk_emulator_set_key_note(&emulator, ";", 76, 0.4f))) {
        fprintf(stderr, "Could not register keyboard actions.\n");
        passed = 0;
    }
    if (passed) {
        event = (SDL_Event){0};
        event.type = SDL_EVENT_KEY_DOWN;
        event.key.key = SDLK_F1;
        if (!SDL_PushEvent(&event) ||
                !vk_emulator_wait(&emulator, &result, error, sizeof(error)) ||
                strcmp(result.key, "f1") || !result.shortcut_message ||
                strcmp(result.shortcut_message, "Help")) {
            fprintf(stderr, "Keyboard shortcut test failed: %s\n", error);
            passed = 0;
        }
    }
    if (passed) {
        event = (SDL_Event){0};
        event.type = SDL_EVENT_KEY_DOWN;
        event.key.key = SDLK_SEMICOLON;
        if (!SDL_PushEvent(&event) ||
                !vk_emulator_wait(&emulator, &result, error, sizeof(error)) ||
                strcmp(result.key, ";") || result.shortcut_message ||
                !(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO)) {
            fprintf(stderr, "Keyboard note test failed: %s\n", error);
            passed = 0;
        }
    }
    if (passed && (!vk_emulator_set_key_note(&emulator, "f1", 60, 0.4f) ||
            emulator.key_action_count != 2 || emulator.key_actions[0].message)) {
        fprintf(stderr, "Keyboard action replacement test failed.\n");
        passed = 0;
    }

    if (passed &&
            (!vk_emulator_add_widget(&emulator, VK_EMULATOR_SCENE2D, "",
                    120, 0, 100, 100, "#E4EAF0") ||
            !vk_emulator_add_widget(&emulator, VK_EMULATOR_CIRCLE, "",
                    130, 20, 10, 10, "#32C8B2") ||
            !vk_emulator_set_last_id(&emulator, "wall") ||
            !vk_emulator_set_2d_physics(&emulator, "wall", 0, 0.25f) ||
            !vk_emulator_add_widget(&emulator, VK_EMULATOR_RECT, "",
                    138, 20, 10, 10, "#FF7059") ||
            !vk_emulator_set_last_id(&emulator, "mover") ||
            !vk_emulator_set_2d_velocity(&emulator, "mover", -10, 0) ||
            !vk_emulator_add_2d_keymove(&emulator, "mover", "d", 5, 0))) {
        fprintf(stderr, "Could not set up 2D game physics test.\n");
        passed = 0;
    }

    VkEmulatorCollision collision = {0};
    if (passed && (!vk_emulator_step_2d(&emulator, 0.05, &collision) ||
            !collision.collision || collision.collision_count != 1 ||
            !collision.collision_entered || !collision.collision_a ||
            strcmp(collision.collision_a, "wall") || !collision.collision_b ||
            strcmp(collision.collision_b, "mover") ||
            emulator.widgets[4].velocity_x <= 0)) {
        fprintf(stderr, "2D collision response/enter state test failed.\n");
        passed = 0;
    }
    if (passed) {
        float old_x = emulator.widgets[4].x;
        event = (SDL_Event){0};
        event.type = SDL_EVENT_KEY_DOWN;
        event.key.key = SDLK_D;
        if (!SDL_PushEvent(&event) ||
                !vk_emulator_wait(&emulator, &result, error, sizeof(error)) ||
                strcmp(result.key, "d") ||
                emulator.widgets[4].x < old_x + 4.9f) {
            fprintf(stderr, "2D key movement test failed: %s\n", error);
            passed = 0;
        }
    }
    if (passed) {
        if (!vk_emulator_move_2d(&emulator, "mover", 50, 0) ||
                !vk_emulator_step_2d(&emulator, 0, &collision) ||
                collision.collision || !collision.collision_exited ||
                !collision.collision_a || strcmp(collision.collision_a, "wall")) {
            fprintf(stderr, "2D collision exit state test failed.\n");
            passed = 0;
        }
    }
    size_t key_moves_before_3d = emulator.key_move_count;
    if (passed &&
            (!vk_emulator_add_widget(&emulator, VK_EMULATOR_SCENE3D, "",
                    0, 0, 120, 100, NULL) ||
            !vk_emulator_add_3d_primitive(&emulator, NULL,
                    VK_EMULATOR_3D_BOX, 0, 0, 0, 10, 10, 10, "#5387D8") ||
            !vk_emulator_set_last_3d_id(&emulator, "moving-3d") ||
            !vk_emulator_add_3d_keymove(&emulator, "moving-3d", "x",
                    1, 0, 0))) {
        fprintf(stderr, "Could not set up 3D key movement test.\n");
        passed = 0;
    }
    if (passed) {
        event = (SDL_Event){0};
        event.type = SDL_EVENT_KEY_DOWN;
        event.key.key = SDLK_X;
        memset(&result, 0, sizeof(result));
        if (!SDL_PushEvent(&event) ||
                !vk_emulator_wait(&emulator, &result, error, sizeof(error)) ||
                strcmp(result.key, "x")) {
            fprintf(stderr, "3D key movement test failed: %s\n", error);
            passed = 0;
        }
    }
    if (passed &&
            (!vk_emulator_remove_3d(&emulator, "moving-3d") ||
            emulator.key_move_count != key_moves_before_3d)) {
        fprintf(stderr, "3D removal did not clear key movement state.\n");
        passed = 0;
    }
    if (passed) {
        event = (SDL_Event){0};
        event.type = SDL_EVENT_KEY_DOWN;
        event.key.key = SDLK_X;
        memset(&result, 0, sizeof(result));
        memset(error, 0, sizeof(error));
        if (!SDL_PushEvent(&event) ||
                !vk_emulator_wait(&emulator, &result, error, sizeof(error)) ||
                result.key[0]) {
            fprintf(stderr, "Removed 3D object retained key movement: %s\n",
                    error);
            passed = 0;
        }
    }
    if (passed &&
            (!vk_emulator_add_widget(&emulator, VK_EMULATOR_INPUT, "City",
                    125, 8, 100, 25, NULL) ||
             !vk_emulator_set_last_id(&emulator, "city") ||
             !vk_emulator_set_value(&emulator, "city", "Paris") ||
             !vk_emulator_add_widget(&emulator, VK_EMULATOR_BUTTON, "Greet",
                    125, 90, 100, 25, NULL) ||
             !vk_emulator_set_last_button_message(&emulator, "Hello {input} ({Name}), {City}!"))) {
        fprintf(stderr, "Could not set up ordinary button test.\n");
        passed = 0;
    }
    if (passed) {
        event = (SDL_Event){0};
        event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        event.button.button = SDL_BUTTON_LEFT;
        event.button.x = 130;
        event.button.y = 95;
        if (!SDL_PushEvent(&event) ||
                !vk_emulator_wait(&emulator, &result, error, sizeof(error)) ||
                result.button_id || result.button_index_plus_one != emulator.widget_count) {
            fprintf(stderr, "Button without an ID was not clicked: %s\n", error);
            passed = 0;
        } else {
            char *text = vk_emulator_button_message(&emulator, result.button_index_plus_one - 1);
            if (!text || strcmp(text, "Hello Ada (Ada), Paris!")) {
                fprintf(stderr, "Button input substitutions failed: %s\n", text ? text : "(null)");
                passed = 0;
            }
            free(text);
            if (!vk_emulator_set_last_button_message(&emulator, "")) passed = 0;
            text = vk_emulator_button_message(&emulator, result.button_index_plus_one - 1);
            if (!text || strcmp(text, "Button clicked")) passed = 0;
            free(text);
        }
    }
    if (!passed) fprintf(stderr, "Emulator physics/input integration test failed.\n");
    vk_emulator_destroy(&emulator);
    if (passed) {
        VkEmulator rotating;
        vk_emulator_init(&rotating);
        if (!vk_emulator_set_window(&rotating, "rotating-control", 200, 150) ||
                !vk_emulator_add_widget(&rotating, VK_EMULATOR_BUTTON, "Turn",
                        50, 60, 100, 20, NULL) ||
                !vk_emulator_set_last_id(&rotating, "turn") ||
                !vk_emulator_set_last_auto_turn(&rotating, 2)) {
            fprintf(stderr, "Could not set up rotating control.\n");
            passed = 0;
        } else {
            rotating.widgets[0].width = INFINITY;
            if (vk_emulator_set_last_auto_turn(&rotating, 2)) passed = 0;
            rotating.widgets[0].width = (float)INT_MAX;
            if (vk_emulator_set_last_auto_turn(&rotating, 2)) passed = 0;
            rotating.widgets[0].width = 100;
            if (vk_emulator_set_last_auto_turn(&rotating, NAN) ||
                    vk_emulator_set_last_auto_turn(&rotating, 0.09f) ||
                    vk_emulator_set_last_auto_turn(&rotating, 3601)) passed = 0;
            if (!passed) fprintf(stderr, "Invalid rotation dimensions or duration accepted.\n");
            SDL_Thread *clicker = SDL_CreateThread(click_rotated_button, "rotating-click", NULL);
            if (!clicker) {
                fprintf(stderr, "Could not start rotating control test: %s\n", SDL_GetError());
                passed = 0;
            } else {
                int clicked = vk_emulator_wait(&rotating, &result, error, sizeof(error));
                int thread_status = 0;
                SDL_WaitThread(clicker, &thread_status);
                if (!clicked || thread_status || !result.button_id ||
                        strcmp(result.button_id, "turn") || result.frame_tick ||
                        !rotating.widgets[0].turn_texture || rotating.widgets[0].turn_angle < 30 ||
                        rotating.widgets[0].turn_angle > 80) {
                    fprintf(stderr, "Rotating control rendering or hit test failed: %s\n", error);
                    passed = 0;
                }
            }
        }
        vk_emulator_destroy(&rotating);
    }
    vk_emulator_host_stop();
    return passed ? 0 : 1;
}
