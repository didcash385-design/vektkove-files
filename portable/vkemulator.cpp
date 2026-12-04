#include "vkemulator.h"

#include <stdio.h>
#include <stdint.h>
#include <limits.h>
#include <float.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <vector>
#include "vkcompat.h"

#ifdef VK_USE_SDL3
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>

enum class VkUiRequestKind { Wait, ShowMessage, Destroy };
struct VkUiRequest {
    VkUiRequestKind kind;
    VkEmulator *emulator;
    VkEmulatorEvent *event;
    const char *message;
    char *error;
    size_t error_size;
    std::mutex mutex;
    std::condition_variable changed;
    int completed, success;
};

static std::mutex ui_host_state_mutex;
static std::thread::id ui_host_thread;
static int ui_host_active;
static std::mutex ui_request_mutex;
static std::deque<std::shared_ptr<VkUiRequest>> pending_ui_requests;
static std::vector<std::shared_ptr<VkUiRequest>> active_ui_waits;
static int video_initialized;

static int on_ui_host_thread(void) {
    std::lock_guard<std::mutex> lock(ui_host_state_mutex);
    return ui_host_active && ui_host_thread == std::this_thread::get_id();
}

static void complete_ui_request(const std::shared_ptr<VkUiRequest> &request,
        int success,
        const char *error);
static std::shared_ptr<VkUiRequest> create_ui_request(char *error,
        size_t error_size);
static int submit_ui_request(const std::shared_ptr<VkUiRequest> &request);
static void destroy_sdl_resources(VkEmulator *emulator);
static int redraw(VkEmulator *emulator, char *error, size_t error_size);

int vk_emulator_available(void) {
    return 1;
}

static std::shared_ptr<VkUiRequest> create_ui_request(char *error,
        size_t error_size) {
    try {
        return std::make_shared<VkUiRequest>();
    } catch (const std::bad_alloc &) {
        if (error && error_size)
            snprintf(error, error_size, "Could not allocate an SDL UI request.");
        return {};
    }
}

static void complete_ui_request(const std::shared_ptr<VkUiRequest> &request,
        int success,
        const char *error) {
    {
        std::lock_guard<std::mutex> lock(request->mutex);
        if (error && request->error && request->error_size)
            snprintf(request->error, request->error_size, "%s", error);
        request->success = success;
        request->completed = 1;
    }
    request->changed.notify_one();
}

static int submit_ui_request(
        const std::shared_ptr<VkUiRequest> &request) {
    {
        std::lock_guard<std::mutex> lock(ui_host_state_mutex);
        if (!ui_host_active) {
            if (request->error && request->error_size)
                snprintf(request->error, request->error_size,
                        "The SDL UI host is not running.");
            return 0;
        }
    }
    try {
        std::lock_guard<std::mutex> lock(ui_request_mutex);
        pending_ui_requests.push_back(request);
    } catch (const std::bad_alloc &) {
        if (request->error && request->error_size)
            snprintf(request->error, request->error_size,
                    "Could not queue an SDL UI request.");
        return 0;
    }
    if (on_ui_host_thread()) {
        for (;;) {
            {
                std::lock_guard<std::mutex> lock(request->mutex);
                if (request->completed) break;
            }
            vk_emulator_host_pump(16);
        }
    } else {
        std::unique_lock<std::mutex> lock(request->mutex);
        request->changed.wait(lock, [request] { return request->completed != 0; });
    }
    return request->success;
}

static char *duplicate_text(const char *text) {
    if (!text) text = "";
    size_t length = strlen(text);
    char *copy = malloc(length + 1);
    if (copy) memcpy(copy, text, length + 1);
    return copy;
}


#define VK_AUDIO_STREAMS 64
typedef struct { float frequency, seconds; char *path; } VkQueuedSound;
static std::mutex audio_queue_mutex;
static std::vector<VkQueuedSound> queued_sounds;
static SDL_AudioStream *audio_streams[VK_AUDIO_STREAMS];
static Uint64 audio_deadlines[VK_AUDIO_STREAMS];
static size_t audio_stream_count;
static int audio_initialized;

int vk_emulator_queue_tone(float frequency, float seconds) {
    try {
        std::lock_guard<std::mutex> lock(audio_queue_mutex);
        queued_sounds.push_back((VkQueuedSound){frequency, seconds, NULL});
        return 1;
    } catch (const std::bad_alloc &) {
        return 0;
    }
}

int vk_emulator_queue_sound(const char *wav_path) {
    if (!wav_path) return 0;
    char *copy = duplicate_text(wav_path);
    if (!copy) return 0;
    try {
        std::lock_guard<std::mutex> lock(audio_queue_mutex);
        queued_sounds.push_back((VkQueuedSound){0, 0, copy});
        return 1;
    } catch (const std::bad_alloc &) {
        free(copy);
        return 0;
    }
}

static void play_audio(const SDL_AudioSpec *spec, const void *data, int bytes) {
    Uint64 now = SDL_GetTicks();
    for (size_t i = 0; i < audio_stream_count;) {
        if (now >= audio_deadlines[i]) {
            SDL_DestroyAudioStream(audio_streams[i]);
            audio_streams[i] = audio_streams[--audio_stream_count];
            audio_deadlines[i] = audio_deadlines[audio_stream_count];
        } else i++;
    }
    if (audio_stream_count >= VK_AUDIO_STREAMS) return;
    SDL_AudioStream *stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, spec, NULL, NULL);
    if (!stream) return;
    SDL_PutAudioStreamData(stream, data, bytes);
    SDL_FlushAudioStream(stream);
    SDL_ResumeAudioStreamDevice(stream);
    int bytes_per_sample = SDL_AUDIO_BITSIZE(spec->format) / 8;
    Uint64 duration = bytes_per_sample && spec->channels && spec->freq
        ? (Uint64)bytes * 1000 / ((Uint64)bytes_per_sample * spec->channels * spec->freq) : 0;
    audio_streams[audio_stream_count] = stream;
    audio_deadlines[audio_stream_count++] = now + duration + 250;
}

/* Audio is best effort: a machine with no output device still runs the UI. */
static void flush_queued_sounds(void) {
    std::vector<VkQueuedSound> pending;
    {
        std::lock_guard<std::mutex> lock(audio_queue_mutex);
        pending.swap(queued_sounds);
    }
    if (pending.empty()) return;
    if (!audio_initialized && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        for (VkQueuedSound &sound : pending) free(sound.path);
        return;
    }
    audio_initialized = 1;
    for (VkQueuedSound &pending_sound : pending) {
        VkQueuedSound *sound = &pending_sound;
        if (sound->path) {
            SDL_AudioSpec spec; Uint8 *buffer = NULL; Uint32 length = 0;
            if (SDL_LoadWAV(sound->path, &spec, &buffer, &length)) {
                play_audio(&spec, buffer, (int)length);
                SDL_free(buffer);
            }
            free(sound->path);
            continue;
        }
        const int rate = 44100;
        int frames = (int)(sound->seconds * rate);
        float *samples = frames > 0 ? (float *)malloc((size_t)frames * sizeof(float)) : NULL;
        if (!samples) continue;
        for (int n = 0; n < frames; n++) {
            float t = (float)n / rate, fade = 1.0f - (float)n / frames;
            samples[n] = 0.25f * fade * SDL_sinf(6.2831853f * sound->frequency * t);
        }
        SDL_AudioSpec spec = {SDL_AUDIO_F32, 1, rate};
        play_audio(&spec, samples, frames * (int)sizeof(float));
        free(samples);
    }
}

static void close_audio(void) {
    {
        std::lock_guard<std::mutex> lock(audio_queue_mutex);
        for (VkQueuedSound &sound : queued_sounds) free(sound.path);
        queued_sounds.clear();
    }
    for (size_t i = 0; i < audio_stream_count; i++) SDL_DestroyAudioStream(audio_streams[i]);
    audio_stream_count = 0;
    if (audio_initialized) SDL_QuitSubSystem(SDL_INIT_AUDIO);
    audio_initialized = 0;
}

void vk_emulator_flush_audio(void) {
    if (on_ui_host_thread()) flush_queued_sounds();
}

static VkEmulatorWidget *find_widget(VkEmulator *emulator, const char *id) {
    for (size_t index = 0; index < emulator->widget_count; index++)
        if (emulator->widgets[index].id && !strcmp(emulator->widgets[index].id, id))
            return &emulator->widgets[index];
    return NULL;
}

static VkEmulatorWidget *find_3d_scene(VkEmulator *emulator) {
    for (size_t index = 0; index < emulator->widget_count; index++)
        if (emulator->widgets[index].kind == VK_EMULATOR_SCENE3D)
            return &emulator->widgets[index];
    return NULL;
}

static void remove_3d_at(VkEmulator *emulator, size_t index);

typedef struct {
    float x, y, z;
} VkEmulatorVector3;

typedef struct {
    VkEmulatorVector3 a, b, c;
} VkEmulatorTriangle3D;

typedef struct {
    VkEmulatorVector3 position;
    float intensity;
} VkEmulatorLight3D;

typedef struct {
    char *id;
    char *follow_target;
    VkEmulator3DPrimitive primitive;
    VkEmulatorVector3 position, velocity, half_size;
    VkEmulatorVector3 animation_offset, animation_previous;
    VkEmulatorTriangle3D *triangles;
    size_t triangle_count, triangle_capacity;
    float red, green, blue;
    float mass, restitution, bounding_radius;
    float spin_period, follow_speed, animation_duration;
    uint64_t spin_start_ns, animation_start_ns;
    int physics_enabled, is_voxel;
} VkEmulatorObject3D;

static VkEmulatorObject3D *objects_3d(VkEmulator *emulator) {
    return (VkEmulatorObject3D *)emulator->objects_3d;
}

static VkEmulatorLight3D *lights_3d(VkEmulator *emulator) {
    return (VkEmulatorLight3D *)emulator->lights_3d;
}

static VkEmulatorVector3 vector3(float x, float y, float z) {
    return (VkEmulatorVector3){x, y, z};
}

static VkEmulatorVector3 vector3_add(VkEmulatorVector3 a,
        VkEmulatorVector3 b) {
    return vector3(a.x + b.x, a.y + b.y, a.z + b.z);
}

static VkEmulatorVector3 vector3_subtract(VkEmulatorVector3 a,
        VkEmulatorVector3 b) {
    return vector3(a.x - b.x, a.y - b.y, a.z - b.z);
}

static VkEmulatorVector3 vector3_scale(VkEmulatorVector3 value, float scale) {
    return vector3(value.x * scale, value.y * scale, value.z * scale);
}

static float vector3_dot(VkEmulatorVector3 a, VkEmulatorVector3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

static VkEmulatorVector3 vector3_cross(VkEmulatorVector3 a,
        VkEmulatorVector3 b) {
    return vector3(a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}

static float vector3_length(VkEmulatorVector3 value) {
    return sqrtf(vector3_dot(value, value));
}

static VkEmulatorVector3 vector3_normalize(VkEmulatorVector3 value) {
    float length = vector3_length(value);
    return length > 0.000001f ? vector3_scale(value, 1.0f / length) :
            vector3(0, 0, 0);
}

static VkEmulatorVector3 vector3_rotate_y(VkEmulatorVector3 value,
        float angle) {
    float cosine = cosf(angle), sine = sinf(angle);
    return vector3(value.x * cosine + value.z * sine, value.y,
            -value.x * sine + value.z * cosine);
}

static int append_3d_triangle(VkEmulatorObject3D *object,
        VkEmulatorVector3 a, VkEmulatorVector3 b, VkEmulatorVector3 c) {
    if (object->triangle_count == object->triangle_capacity) {
        size_t capacity = object->triangle_capacity ?
                object->triangle_capacity * 2 : 32;
        if (capacity > SIZE_MAX / sizeof(*object->triangles)) return 0;
        VkEmulatorTriangle3D *grown = realloc(object->triangles,
                capacity * sizeof(*grown));
        if (!grown) return 0;
        object->triangles = grown;
        object->triangle_capacity = capacity;
    }
    object->triangles[object->triangle_count++] =
            (VkEmulatorTriangle3D){a, b, c};
    object->bounding_radius = fmaxf(object->bounding_radius,
            fmaxf(vector3_length(a),
            fmaxf(vector3_length(b), vector3_length(c))));
    return 1;
}

static int append_3d_quad(VkEmulatorObject3D *object,
        VkEmulatorVector3 a, VkEmulatorVector3 b, VkEmulatorVector3 c,
        VkEmulatorVector3 d) {
    return append_3d_triangle(object, a, b, c) &&
            append_3d_triangle(object, a, c, d);
}

static void free_3d_object(VkEmulatorObject3D *object) {
    if (!object) return;
    free(object->id);
    free(object->follow_target);
    free(object->triangles);
    memset(object, 0, sizeof(*object));
}

void vk_emulator_init(VkEmulator *emulator) {
    memset(emulator, 0, sizeof(*emulator));
    emulator->focused_widget = SIZE_MAX;
    emulator->last_widget = SIZE_MAX;
    emulator->last_3d_object = SIZE_MAX;
    emulator->camera_distance = 12.0f;
    emulator->voxel_red = 179;
    emulator->voxel_green = 139;
    emulator->voxel_blue = 98;
}

void vk_emulator_destroy(VkEmulator *emulator) {
    if (!emulator) return;
    if (emulator->renderer || emulator->window) {
        if (on_ui_host_thread()) {
            destroy_sdl_resources(emulator);
        } else {
            char error[512] = {0};
            std::shared_ptr<VkUiRequest> request =
                    create_ui_request(error, sizeof(error));
            if (request) {
                request->kind = VkUiRequestKind::Destroy;
                request->emulator = emulator;
            }
            if (!request || !submit_ui_request(request)) {
                fprintf(stderr, "Could not destroy the SDL window on its host thread: %s\n",
                        error);
                return;
            }
        }
    }
    for (size_t index = 0; index < emulator->widget_count; index++) {
        free(emulator->widgets[index].id);
        free(emulator->widgets[index].text);
        free(emulator->widgets[index].value);
        free(emulator->widgets[index].binding);
        free(emulator->widgets[index].callback);
        free(emulator->widgets[index].message);
    }
    for (size_t index = 0; index < emulator->key_move_count; index++) {
        free(emulator->key_moves[index].id);
        free(emulator->key_moves[index].key);
    }
    for (size_t index = 0; index < emulator->key_action_count; index++) {
        free(emulator->key_actions[index].key);
        free(emulator->key_actions[index].message);
    }
    VkEmulatorObject3D *objects = objects_3d(emulator);
    for (size_t index = 0; index < emulator->object_3d_count; index++)
        free_3d_object(&objects[index]);
    free(objects);
    free(emulator->lights_3d);
    free(emulator->key_moves);
    free(emulator->key_actions);
    free(emulator->previous_contacts);
    free(emulator->previous_contacts_3d);
    free(emulator->widgets);
    free(emulator->title);
    memset(emulator, 0, sizeof(*emulator));
}

int vk_emulator_set_window(VkEmulator *emulator, const char *title, int width, int height) {
    if (!emulator || !title || width < 1 || height < 1) return 0;
    char *copy = duplicate_text(title);
    if (!copy) return 0;
    free(emulator->title);
    emulator->title = copy;
    emulator->width = width;
    emulator->height = height;
    return 1;
}

int vk_emulator_set_last_button_message(VkEmulator *emulator, const char *message) {
    if (!emulator || emulator->last_widget >= emulator->widget_count ||
            emulator->widgets[emulator->last_widget].kind != VK_EMULATOR_BUTTON || !message) return 0;
    char *copy = duplicate_text(message);
    if (!copy) return 0;
    VkEmulatorWidget *button = &emulator->widgets[emulator->last_widget];
    free(button->message);
    button->message = copy;
    return 1;
}

int vk_emulator_set_last_auto_turn(VkEmulator *emulator, float seconds) {
    if (!emulator || emulator->last_widget >= emulator->widget_count ||
            !isfinite(seconds) || seconds < 0.1f || seconds > 3600.0f) return 0;
    VkEmulatorWidget *widget = &emulator->widgets[emulator->last_widget];
    if (widget->kind != VK_EMULATOR_LABEL && widget->kind != VK_EMULATOR_BUTTON &&
            widget->kind != VK_EMULATOR_INPUT) return 0;
    if (!isfinite(widget->width) || !isfinite(widget->height) ||
            widget->width <= 0 || widget->height <= 0 ||
            widget->width >= (float)INT_MAX || widget->height >= (float)INT_MAX) return 0;
    widget->turn_period = seconds;
    widget->turn_started_ns = 0;
    widget->turn_angle = 0;
    emulator->animated_widgets = 1;
    return 1;
}

static char *replace_message_text(const char *text, const char *needle, const char *replacement) {
    size_t needle_length = strlen(needle), replacement_length = strlen(replacement);
    size_t length = strlen(text), matches = 0;
    const char *cursor = text;
    while ((cursor = strstr(cursor, needle))) { matches++; cursor += needle_length; }
    if (replacement_length > needle_length &&
            matches > (SIZE_MAX - length - 1) / (replacement_length - needle_length)) return NULL;
    size_t result_length = replacement_length >= needle_length
        ? length + matches * (replacement_length - needle_length)
        : length - matches * (needle_length - replacement_length);
    char *result = malloc(result_length + 1);
    if (!result) return NULL;
    char *out = result;
    cursor = text;
    const char *found;
    while ((found = strstr(cursor, needle))) {
        size_t prefix = (size_t)(found - cursor);
        memcpy(out, cursor, prefix); out += prefix;
        memcpy(out, replacement, replacement_length); out += replacement_length;
        cursor = found + needle_length;
    }
    strcpy(out, cursor);
    return result;
}

char *vk_emulator_button_message(const VkEmulator *emulator, size_t index) {
    if (!emulator || index >= emulator->widget_count ||
            emulator->widgets[index].kind != VK_EMULATOR_BUTTON) return NULL;
    const char *message = emulator->widgets[index].message;
    char *result = duplicate_text(message && message[0] ? message : "Button clicked");
    if (!result) return NULL;
    int first = 1;
    for (size_t i = 0; i < emulator->widget_count; i++) {
        const VkEmulatorWidget *input = &emulator->widgets[i];
        if (input->kind != VK_EMULATOR_INPUT) continue;
        const char *value = input->value ? input->value : "";
        if (first) {
            char *updated = replace_message_text(result, "{input}", value);
            free(result);
            if (!updated) return NULL;
            result = updated;
            first = 0;
        }
        if (input->text && input->text[0]) {
            size_t length = strlen(input->text);
            if (length > SIZE_MAX - 3) { free(result); return NULL; }
            char *placeholder = malloc(length + 3);
            if (!placeholder) { free(result); return NULL; }
            placeholder[0] = '{';
            memcpy(placeholder + 1, input->text, length);
            placeholder[length + 1] = '}';
            placeholder[length + 2] = '\0';
            char *updated = replace_message_text(result, placeholder, value);
            free(placeholder);
            free(result);
            if (!updated) return NULL;
            result = updated;
        }
    }
    return result;
}

int vk_emulator_show_message(VkEmulator *emulator, const char *message,
        char *error, size_t error_size) {
    if (!emulator || !emulator->window || !message) {
        snprintf(error, error_size, "Invalid UI message request.");
        return 0;
    }
    std::shared_ptr<VkUiRequest> request =
            create_ui_request(error, error_size);
    if (!request) return 0;
    request->kind = VkUiRequestKind::ShowMessage;
    request->emulator = emulator;
    request->message = message;
    request->error = error;
    request->error_size = error_size;
    return submit_ui_request(request);
}

static int set_key_action(VkEmulator *emulator, const char *key, const char *message,
        float frequency, float duration) {
    if (!emulator || !key || !key[0]) return 0;
    char *normalized = duplicate_text(key);
    char *message_copy = message ? duplicate_text(message) : NULL;
    if (!normalized || (message && !message_copy)) { free(normalized); free(message_copy); return 0; }
    for (char *p = normalized; *p; p++)
        if (*p >= 'A' && *p <= 'Z') *p = (char)(*p - 'A' + 'a');
    size_t index = 0;
    while (index < emulator->key_action_count && strcmp(emulator->key_actions[index].key, normalized)) index++;
    if (index == emulator->key_action_count) {
        if (emulator->key_action_count == emulator->key_action_capacity) {
            size_t capacity = emulator->key_action_capacity ? emulator->key_action_capacity * 2 : 16;
            if (capacity < emulator->key_action_capacity || capacity > SIZE_MAX / sizeof(*emulator->key_actions)) {
                free(normalized); free(message_copy); return 0;
            }
            VkEmulatorKeyAction *grown = realloc(emulator->key_actions, capacity * sizeof(*grown));
            if (!grown) { free(normalized); free(message_copy); return 0; }
            emulator->key_actions = grown;
            emulator->key_action_capacity = capacity;
        }
        emulator->key_action_count++;
    } else {
        free(emulator->key_actions[index].key);
        free(emulator->key_actions[index].message);
    }
    emulator->key_actions[index] = (VkEmulatorKeyAction){normalized, message_copy, frequency, duration};
    return 1;
}

int vk_emulator_set_key_shortcut(VkEmulator *emulator, const char *key, const char *message) {
    return message && set_key_action(emulator, key, message, 0, 0);
}

int vk_emulator_set_key_note(VkEmulator *emulator, const char *key, int note, float duration) {
    if (note < 0 || note > 127 || duration < 0.05f || duration > 10) return 0;
    return set_key_action(emulator, key, NULL,
            440.0f * powf(2.0f, (note - 69) / 12.0f), duration);
}

static int parse_color(const char *text, unsigned char *red, unsigned char *green,
        unsigned char *blue) {
    if (!text || text[0] != '#' || strlen(text) != 7) return 0;
    unsigned value = 0;
    for (int index = 1; index < 7; index++) {
        char digit = text[index];
        unsigned nibble;
        if (digit >= '0' && digit <= '9') nibble = (unsigned)(digit - '0');
        else if (digit >= 'a' && digit <= 'f') nibble = (unsigned)(digit - 'a') + 10;
        else if (digit >= 'A' && digit <= 'F') nibble = (unsigned)(digit - 'A') + 10;
        else return 0;
        value = (value << 4) | nibble;
    }
    *red = (unsigned char)(value >> 16);
    *green = (unsigned char)(value >> 8);
    *blue = (unsigned char)value;
    return 1;
}

static int build_3d_mesh(VkEmulatorObject3D *object, float a, float b,
        float c) {
    if (object->primitive == VK_EMULATOR_3D_BOX) {
        float x = a * 0.5f, y = b * 0.5f, z = c * 0.5f;
        VkEmulatorVector3 v[] = {
            {-x,-y,-z}, {x,-y,-z}, {x,y,-z}, {-x,y,-z},
            {-x,-y,z}, {x,-y,z}, {x,y,z}, {-x,y,z}
        };
        const unsigned char faces[][4] = {
            {4,5,6,7}, {1,0,3,2}, {5,1,2,6},
            {0,4,7,3}, {3,7,6,2}, {0,1,5,4}
        };
        for (size_t face = 0; face < 6; face++)
            if (!append_3d_quad(object, v[faces[face][0]],
                    v[faces[face][1]], v[faces[face][2]],
                    v[faces[face][3]]))
                return 0;
    } else if (object->primitive == VK_EMULATOR_3D_SPHERE) {
        const size_t stacks = 16, slices = 24;
        for (size_t stack = 0; stack < stacks; stack++)
            for (size_t slice = 0; slice < slices; slice++) {
                float p0 = -1.570796327f + 3.141592654f * (float)stack /
                        (float)stacks;
                float p1 = -1.570796327f + 3.141592654f *
                        (float)(stack + 1) / (float)stacks;
                float t0 = 6.283185307f * (float)slice / (float)slices;
                float t1 = 6.283185307f * (float)(slice + 1) /
                        (float)slices;
                VkEmulatorVector3 points[] = {
                    {a * cosf(p0) * sinf(t0), a * sinf(p0),
                        a * cosf(p0) * cosf(t0)},
                    {a * cosf(p0) * sinf(t1), a * sinf(p0),
                        a * cosf(p0) * cosf(t1)},
                    {a * cosf(p1) * sinf(t1), a * sinf(p1),
                        a * cosf(p1) * cosf(t1)},
                    {a * cosf(p1) * sinf(t0), a * sinf(p1),
                        a * cosf(p1) * cosf(t0)}
                };
                if (!append_3d_quad(object, points[0], points[1],
                        points[2], points[3]))
                    return 0;
            }
    } else if (object->primitive == VK_EMULATOR_3D_CYLINDER ||
            object->primitive == VK_EMULATOR_3D_CONE) {
        const size_t slices = 24;
        float top_radius = object->primitive == VK_EMULATOR_3D_CYLINDER ?
                a : a;
        float bottom_radius = object->primitive == VK_EMULATOR_3D_CYLINDER ?
                a : b;
        float height = (object->primitive == VK_EMULATOR_3D_CYLINDER ?
                b : c) * 0.5f;
        for (size_t slice = 0; slice < slices; slice++) {
            float t0 = 6.283185307f * (float)slice / (float)slices;
            float t1 = 6.283185307f * (float)(slice + 1) /
                    (float)slices;
            VkEmulatorVector3 lower_a = {
                bottom_radius * cosf(t0), -height, bottom_radius * sinf(t0)};
            VkEmulatorVector3 lower_b = {
                bottom_radius * cosf(t1), -height, bottom_radius * sinf(t1)};
            VkEmulatorVector3 upper_a = {
                top_radius * cosf(t0), height, top_radius * sinf(t0)};
            VkEmulatorVector3 upper_b = {
                top_radius * cosf(t1), height, top_radius * sinf(t1)};
            if (!append_3d_quad(object, lower_a, lower_b, upper_b, upper_a) ||
                    !append_3d_triangle(object, vector3(0, -height, 0),
                            lower_b, lower_a) ||
                    !append_3d_triangle(object, vector3(0, height, 0),
                            upper_a, upper_b))
                return 0;
        }
    } else if (object->primitive == VK_EMULATOR_3D_TORUS) {
        const size_t rings = 24, sides = 12;
        for (size_t ring = 0; ring < rings; ring++)
            for (size_t side = 0; side < sides; side++) {
                float u0 = 6.283185307f * (float)ring / (float)rings;
                float u1 = 6.283185307f * (float)(ring + 1) /
                        (float)rings;
                float v0 = 6.283185307f * (float)side / (float)sides;
                float v1 = 6.283185307f * (float)(side + 1) /
                        (float)sides;
                float us[] = {u0, u1, u1, u0};
                float vs[] = {v0, v0, v1, v1};
                VkEmulatorVector3 points[4];
                for (size_t index = 0; index < 4; index++)
                    points[index] = vector3(
                            (a + b * cosf(vs[index])) * cosf(us[index]),
                            b * sinf(vs[index]),
                            (a + b * cosf(vs[index])) * sinf(us[index]));
                if (!append_3d_quad(object, points[0], points[1],
                        points[2], points[3]))
                    return 0;
            }
    } else if (object->primitive == VK_EMULATOR_3D_PLANE) {
        if (!append_3d_quad(object, vector3(-a * 0.5f, -b * 0.5f, 0),
                vector3(a * 0.5f, -b * 0.5f, 0),
                vector3(a * 0.5f, b * 0.5f, 0),
                vector3(-a * 0.5f, b * 0.5f, 0)))
            return 0;
    }
    return object->triangle_count != 0;
}

static VkEmulatorObject3D *find_3d_object(VkEmulator *emulator,
        const char *id) {
    if (!emulator || !id) return NULL;
    VkEmulatorObject3D *objects = objects_3d(emulator);
    for (size_t index = 0; index < emulator->object_3d_count; index++)
        if (objects[index].id && !strcmp(objects[index].id, id))
            return &objects[index];
    return NULL;
}

int vk_emulator_add_3d_primitive(VkEmulator *emulator, const char *id,
        VkEmulator3DPrimitive primitive, float x, float y, float z,
        float a, float b, float c, const char *color) {
    if (!emulator || primitive < VK_EMULATOR_3D_BOX ||
            primitive > VK_EMULATOR_3D_PLANE || !isfinite(x) ||
            !isfinite(y) || !isfinite(z) || !isfinite(a) || !isfinite(b) ||
            !isfinite(c) || !color)
        return 0;
    unsigned char red, green, blue;
    if (!parse_color(color, &red, &green, &blue)) return 0;
    if (emulator->object_3d_count == emulator->object_3d_capacity) {
        size_t capacity = emulator->object_3d_capacity ?
                emulator->object_3d_capacity * 2 : 16;
        if (capacity > SIZE_MAX / sizeof(VkEmulatorObject3D)) return 0;
        VkEmulatorObject3D *grown = realloc(emulator->objects_3d,
                capacity * sizeof(*grown));
        if (!grown) return 0;
        emulator->objects_3d = grown;
        emulator->object_3d_capacity = capacity;
    }
    VkEmulatorObject3D object = {0};
    object.primitive = primitive;
    object.position = vector3(x, y, z);
    object.red = (float)red / 255.0f;
    object.green = (float)green / 255.0f;
    object.blue = (float)blue / 255.0f;
    object.mass = 1;
    object.restitution = 0.25f;
    object.spin_start_ns = SDL_GetTicksNS();
    if (primitive == VK_EMULATOR_3D_BOX)
        object.half_size = vector3(a * 0.5f, b * 0.5f, c * 0.5f);
    if (!build_3d_mesh(&object, a, b, c)) {
        free_3d_object(&object);
        return 0;
    }
    if (id && *id) {
        object.id = duplicate_text(id);
        if (!object.id) { free_3d_object(&object); return 0; }
    }
    VkEmulatorObject3D *objects = objects_3d(emulator);
    objects[emulator->object_3d_count] = object;
    emulator->last_3d_object = emulator->object_3d_count++;
    emulator->last_created_3d_object = 1;
    return 1;
}

int vk_emulator_add_3d_voxel(VkEmulator *emulator, float x, float y, float z,
        const char *color) {
    if (!emulator || floorf(x) != x || floorf(y) != y || floorf(z) != z)
        return 0;
    VkEmulatorObject3D *objects = objects_3d(emulator);
    for (size_t index = 0; index < emulator->object_3d_count; index++) {
        VkEmulatorObject3D *object = &objects[index];
        if (object->is_voxel && object->position.x == x &&
                object->position.y == y && object->position.z == z)
            return 1;
    }
    if (!vk_emulator_add_3d_primitive(emulator, NULL, VK_EMULATOR_3D_BOX,
            x, y, z, 1, 1, 1, color))
        return 0;
    objects_3d(emulator)[emulator->last_3d_object].is_voxel = 1;
    return 1;
}

int vk_emulator_set_3d_voxel_controls(VkEmulator *emulator, float step,
        const char *color) {
    unsigned char red, green, blue;
    if (!emulator || !isfinite(step) || step < 0 || step > 10 ||
            !parse_color(color, &red, &green, &blue))
        return 0;
    emulator->voxel_step = step;
    emulator->voxel_red = red;
    emulator->voxel_green = green;
    emulator->voxel_blue = blue;
    return 1;
}

static int append_mesh_vertex(VkEmulatorVector3 **vertices, size_t *count,
        size_t *capacity, VkEmulatorVector3 vertex) {
    if (*count >= 1000000) return 0;
    if (*count == *capacity) {
        size_t next = *capacity ? *capacity * 2 : 256;
        if (next > 1000000) next = 1000000;
        VkEmulatorVector3 *grown = realloc(*vertices, next * sizeof(*grown));
        if (!grown) return 0;
        *vertices = grown;
        *capacity = next;
    }
    (*vertices)[(*count)++] = vertex;
    return 1;
}

int vk_emulator_add_3d_mesh(VkEmulator *emulator, const char *path,
        float x, float y, float z, float scale, const char *color,
        char *error, size_t error_size) {
    if (!emulator || !path || !path[0] || !isfinite(x) || !isfinite(y) ||
            !isfinite(z) || !isfinite(scale) || scale <= 0 || !color) {
        snprintf(error, error_size, "Invalid 3D mesh configuration.");
        return 0;
    }
    unsigned char red, green, blue;
    if (!parse_color(color, &red, &green, &blue)) {
        snprintf(error, error_size, "3D mesh color must use #RRGGBB.");
        return 0;
    }
    FILE *file = fopen(path, "r");
    if (!file) {
        snprintf(error, error_size, "Could not open 3D OBJ model %s.", path);
        return 0;
    }
    VkEmulatorVector3 *vertices = NULL;
    size_t vertex_count = 0, vertex_capacity = 0;
    VkEmulatorObject3D object = {0};
    object.primitive = VK_EMULATOR_3D_MESH;
    object.position = vector3(x, y, z);
    object.red = (float)red / 255.0f;
    object.green = (float)green / 255.0f;
    object.blue = (float)blue / 255.0f;
    object.mass = 1;
    object.restitution = 0.25f;
    object.spin_start_ns = SDL_GetTicksNS();
    char line[4096];
    size_t line_number = 0;
    int good = 1;
    while (fgets(line, sizeof(line), file)) {
        line_number++;
        if (!strchr(line, '\n') && !feof(file)) {
            snprintf(error, error_size, "OBJ line %zu exceeds 4095 bytes.",
                    line_number);
            good = 0;
            break;
        }
        char *cursor = line;
        while (*cursor == ' ' || *cursor == '\t') cursor++;
        if (cursor[0] == 'v' && (cursor[1] == ' ' || cursor[1] == '\t')) {
            float coordinates[3];
            cursor++;
            for (size_t component = 0; component < 3; component++) {
                while (*cursor == ' ' || *cursor == '\t') cursor++;
                char *end = NULL;
                coordinates[component] = strtof(cursor, &end);
                if (end == cursor || !isfinite(coordinates[component])) {
                    good = 0;
                    break;
                }
                cursor = end;
            }
            if (!good || !append_mesh_vertex(&vertices, &vertex_count,
                    &vertex_capacity, vector3(coordinates[0], coordinates[1],
                    coordinates[2]))) {
                if (good) snprintf(error, error_size,
                        "OBJ model has too many vertices or is out of memory.");
                else snprintf(error, error_size,
                        "OBJ vertex on line %zu is invalid.", line_number);
                good = 0;
                break;
            }
        } else if (cursor[0] == 'f' &&
                (cursor[1] == ' ' || cursor[1] == '\t')) {
            size_t *face = NULL, face_count = 0, face_capacity = 0;
            char *token = strtok(cursor + 1, " \t\r\n");
            while (token && token[0] != '#') {
                char *end = NULL;
                long raw_index = strtol(token, &end, 10);
                long vertex_index = raw_index > 0 ? raw_index - 1 :
                        (long)vertex_count + raw_index;
                if (end == token || (*end && *end != '/') || raw_index == 0 ||
                        vertex_index < 0 ||
                        (size_t)vertex_index >= vertex_count ||
                        face_count >= 4096) {
                    good = 0;
                    break;
                }
                if (face_count == face_capacity) {
                    size_t next = face_capacity ? face_capacity * 2 : 8;
                    size_t *grown = realloc(face, next * sizeof(*grown));
                    if (!grown) { good = 0; break; }
                    face = grown;
                    face_capacity = next;
                }
                face[face_count++] = (size_t)vertex_index;
                token = strtok(NULL, " \t\r\n");
            }
            if (!good || face_count < 3) {
                free(face);
                snprintf(error, error_size, "OBJ face on line %zu is invalid.",
                        line_number);
                good = 0;
                break;
            }
            for (size_t corner = 1; corner + 1 < face_count; corner++) {
                if (!append_3d_triangle(&object, vertices[face[0]],
                        vertices[face[corner]], vertices[face[corner + 1]])) {
                    good = 0;
                    break;
                }
            }
            free(face);
            if (!good) {
                snprintf(error, error_size,
                        "OBJ model has too many triangles or is out of memory.");
                break;
            }
        }
    }
    if (ferror(file)) {
        snprintf(error, error_size, "Could not read OBJ model %s.", path);
        good = 0;
    }
    fclose(file);
    if (!good || !object.triangle_count) {
        if (good) snprintf(error, error_size,
                "OBJ model contains no supported triangles.");
        free(vertices);
        free_3d_object(&object);
        return 0;
    }
    VkEmulatorVector3 minimum = vector3(FLT_MAX, FLT_MAX, FLT_MAX);
    VkEmulatorVector3 maximum = vector3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
    for (size_t triangle = 0; triangle < object.triangle_count; triangle++) {
        VkEmulatorVector3 points[] = {
            object.triangles[triangle].a, object.triangles[triangle].b,
            object.triangles[triangle].c
        };
        for (size_t corner = 0; corner < 3; corner++) {
            minimum.x = fminf(minimum.x, points[corner].x);
            minimum.y = fminf(minimum.y, points[corner].y);
            minimum.z = fminf(minimum.z, points[corner].z);
            maximum.x = fmaxf(maximum.x, points[corner].x);
            maximum.y = fmaxf(maximum.y, points[corner].y);
            maximum.z = fmaxf(maximum.z, points[corner].z);
        }
    }
    VkEmulatorVector3 center = vector3_scale(vector3_add(minimum, maximum),
            0.5f);
    float extent = fmaxf(maximum.x - minimum.x,
            fmaxf(maximum.y - minimum.y, maximum.z - minimum.z));
    float factor = scale * (extent > 0.000001f ? 2 / extent : 1);
    object.bounding_radius = 0;
    for (size_t triangle = 0; triangle < object.triangle_count; triangle++) {
        object.triangles[triangle].a = vector3_scale(
                vector3_subtract(object.triangles[triangle].a, center), factor);
        object.triangles[triangle].b = vector3_scale(
                vector3_subtract(object.triangles[triangle].b, center), factor);
        object.triangles[triangle].c = vector3_scale(
                vector3_subtract(object.triangles[triangle].c, center), factor);
        VkEmulatorVector3 points[] = {
            object.triangles[triangle].a, object.triangles[triangle].b,
            object.triangles[triangle].c
        };
        for (size_t corner = 0; corner < 3; corner++)
            object.bounding_radius = fmaxf(object.bounding_radius,
                    vector3_length(points[corner]));
    }
    free(vertices);
    if (emulator->object_3d_count == emulator->object_3d_capacity) {
        size_t capacity = emulator->object_3d_capacity ?
                emulator->object_3d_capacity * 2 : 16;
        if (capacity > SIZE_MAX / sizeof(VkEmulatorObject3D)) {
            free_3d_object(&object);
            snprintf(error, error_size, "Too many 3D objects.");
            return 0;
        }
        VkEmulatorObject3D *grown = realloc(emulator->objects_3d,
                capacity * sizeof(*grown));
        if (!grown) {
            free_3d_object(&object);
            snprintf(error, error_size, "Out of memory adding 3D model.");
            return 0;
        }
        emulator->objects_3d = grown;
        emulator->object_3d_capacity = capacity;
    }
    objects_3d(emulator)[emulator->object_3d_count] = object;
    emulator->last_3d_object = emulator->object_3d_count++;
    emulator->last_created_3d_object = 1;
    return 1;
}

int vk_emulator_set_last_3d_id(VkEmulator *emulator, const char *id) {
    if (!emulator || emulator->last_3d_object >= emulator->object_3d_count ||
            !id || !*id)
        return 0;
    VkEmulatorObject3D *object = &objects_3d(emulator)[emulator->last_3d_object];
    char *copy = duplicate_text(id);
    if (!copy) return 0;
    free(object->id);
    object->id = copy;
    emulator->last_created_3d_object = 0;
    return 1;
}

int vk_emulator_set_3d_camera(VkEmulator *emulator, float x, float y, float z) {
    if (!emulator || !isfinite(x) || !isfinite(y) || !isfinite(z))
        return 0;
    float distance = sqrtf(x * x + y * y + z * z);
    if (distance < 0.0001f) return 0;
    emulator->camera_distance = fmaxf(0.5f, distance);
    emulator->camera_yaw = atan2f(x, z);
    emulator->camera_pitch = asinf(fmaxf(-0.999f,
            fminf(0.999f, y / emulator->camera_distance)));
    return 1;
}

int vk_emulator_add_3d_light(VkEmulator *emulator, float x, float y, float z,
        float intensity) {
    if (!emulator || !isfinite(x) || !isfinite(y) || !isfinite(z) ||
            !isfinite(intensity) || intensity < 0)
        return 0;
    if (emulator->light_3d_count == emulator->light_3d_capacity) {
        size_t capacity = emulator->light_3d_capacity ?
                emulator->light_3d_capacity * 2 : 4;
        if (capacity > SIZE_MAX / sizeof(VkEmulatorLight3D)) return 0;
        VkEmulatorLight3D *grown = realloc(emulator->lights_3d,
                capacity * sizeof(*grown));
        if (!grown) return 0;
        emulator->lights_3d = grown;
        emulator->light_3d_capacity = capacity;
    }
    lights_3d(emulator)[emulator->light_3d_count++] =
            (VkEmulatorLight3D){vector3(x, y, z), intensity};
    return 1;
}

static int is_2d_object(const VkEmulatorWidget *widget);

static int add_keymove(VkEmulator *emulator, const char *id, const char *key,
        float x, float y, float z, int is_3d) {
    VkEmulatorWidget *widget = is_3d ? NULL :
            (emulator && id ? find_widget(emulator, id) : NULL);
    VkEmulatorObject3D *object = is_3d ?
            find_3d_object(emulator, id) : NULL;
    if ((!is_3d && !is_2d_object(widget)) || (is_3d && !object) ||
            !key || !key[0] || strlen(key) > 16 || !isfinite(x) ||
            !isfinite(y) || !isfinite(z))
        return 0;
    if (emulator->key_move_count == emulator->key_move_capacity) {
        size_t capacity = emulator->key_move_capacity ?
                emulator->key_move_capacity * 2 : 8;
        if (capacity > SIZE_MAX / sizeof(*emulator->key_moves)) return 0;
        VkEmulatorKeyMove *grown = realloc(emulator->key_moves,
                capacity * sizeof(*grown));
        if (!grown) return 0;
        emulator->key_moves = grown;
        emulator->key_move_capacity = capacity;
    }
    char *id_copy = duplicate_text(id);
    char *key_copy = duplicate_text(key);
    if (!id_copy || !key_copy) {
        free(id_copy);
        free(key_copy);
        return 0;
    }
    emulator->key_moves[emulator->key_move_count++] =
            (VkEmulatorKeyMove){id_copy, key_copy, x, y, z, is_3d};
    return 1;
}

int vk_emulator_add_3d_keymove(VkEmulator *emulator, const char *id,
        const char *key, float x, float y, float z) {
    return add_keymove(emulator, id, key, x, y, z, 1);
}

int vk_emulator_set_3d_spin(VkEmulator *emulator, const char *id,
        float period) {
    VkEmulatorObject3D *object = find_3d_object(emulator, id);
    if (!object || !isfinite(period) || period <= 0) return 0;
    object->spin_period = period;
    object->spin_start_ns = SDL_GetTicksNS();
    vk_emulator_enable_frames(emulator);
    return 1;
}

static int point_in_widget(const VkEmulatorWidget *widget, float x, float y) {
    return x >= widget->x && x <= widget->x + widget->width &&
            y >= widget->y && y <= widget->y + widget->height;
}

static int edit_voxel_at(VkEmulator *emulator, float screen_x, float screen_y,
        int place) {
    VkEmulatorWidget *scene = find_3d_scene(emulator);
    if (!scene || emulator->voxel_step <= 0 ||
            scene->width <= 0 || scene->height <= 0)
        return 0;
    VkEmulatorVector3 offset = vector3(
            emulator->camera_distance * cosf(emulator->camera_pitch) *
                    sinf(emulator->camera_yaw),
            emulator->camera_distance * sinf(emulator->camera_pitch),
            emulator->camera_distance * cosf(emulator->camera_pitch) *
                    cosf(emulator->camera_yaw));
    VkEmulatorVector3 target = vector3(emulator->camera_target_x,
            emulator->camera_target_y, emulator->camera_target_z);
    VkEmulatorVector3 camera = vector3_add(target, offset);
    VkEmulatorVector3 forward = vector3_normalize(
            vector3_subtract(target, camera));
    VkEmulatorVector3 right = vector3_normalize(vector3_cross(forward,
            vector3(0, 1, 0)));
    VkEmulatorVector3 up = vector3_cross(right, forward);
    float focal_length = scene->width * 0.5f / tanf(0.392699082f);
    VkEmulatorVector3 ray = vector3_normalize(vector3_add(forward,
            vector3_add(vector3_scale(right,
                    (screen_x - scene->x - scene->width * 0.5f) /
                            focal_length),
            vector3_scale(up,
                    (scene->y + scene->height * 0.5f - screen_y) /
                            focal_length))));
    VkEmulatorObject3D *objects = objects_3d(emulator);
    size_t hit_index = SIZE_MAX;
    VkEmulatorVector3 hit_normal = vector3(0, 0, 0);
    float closest = 12;
    for (size_t index = 0; index < emulator->object_3d_count; index++) {
        VkEmulatorObject3D *object = &objects[index];
        if (!object->is_voxel) continue;
        float origins[] = {camera.x, camera.y, camera.z};
        float directions[] = {ray.x, ray.y, ray.z};
        float centers[] = {object->position.x, object->position.y,
                object->position.z};
        float near_distance = -FLT_MAX, far_distance = FLT_MAX;
        VkEmulatorVector3 near_normal = vector3(0, 0, 0);
        VkEmulatorVector3 far_normal = vector3(0, 0, 0);
        int intersects = 1;
        for (size_t axis = 0; axis < 3; axis++) {
            float minimum = centers[axis] - 0.5f;
            float maximum = centers[axis] + 0.5f;
            if (fabsf(directions[axis]) < 1e-12f) {
                if (origins[axis] < minimum || origins[axis] > maximum) {
                    intersects = 0;
                    break;
                }
                continue;
            }
            float first = (minimum - origins[axis]) / directions[axis];
            float second = (maximum - origins[axis]) / directions[axis];
            float first_sign = -1, second_sign = 1;
            if (first > second) {
                float swap = first;
                first = second;
                second = swap;
                first_sign = 1;
                second_sign = -1;
            }
            VkEmulatorVector3 first_normal = vector3(
                    axis == 0 ? first_sign : 0,
                    axis == 1 ? first_sign : 0,
                    axis == 2 ? first_sign : 0);
            VkEmulatorVector3 second_normal = vector3(
                    axis == 0 ? second_sign : 0,
                    axis == 1 ? second_sign : 0,
                    axis == 2 ? second_sign : 0);
            if (first > near_distance) {
                near_distance = first;
                near_normal = first_normal;
            }
            if (second < far_distance) {
                far_distance = second;
                far_normal = second_normal;
            }
            if (near_distance > far_distance) {
                intersects = 0;
                break;
            }
        }
        float distance = near_distance >= 0 ? near_distance : far_distance;
        if (intersects && distance >= 0 && distance < closest) {
            closest = distance;
            hit_index = index;
            hit_normal = near_distance >= 0 ? near_normal : far_normal;
        }
    }
    if (hit_index == SIZE_MAX) return 1;
    if (place) {
        VkEmulatorVector3 position = vector3_add(
                objects[hit_index].position, hit_normal);
        char color[8];
        snprintf(color, sizeof(color), "#%02X%02X%02X",
                emulator->voxel_red, emulator->voxel_green,
                emulator->voxel_blue);
        return vk_emulator_add_3d_voxel(emulator, position.x, position.y,
                position.z, color);
    }
    remove_3d_at(emulator, hit_index);
    return 1;
}

int vk_emulator_set_3d_physics(VkEmulator *emulator, const char *id,
        float mass, float restitution) {
    VkEmulatorObject3D *object = find_3d_object(emulator, id);
    if (!object || !isfinite(mass) || mass < 0 || !isfinite(restitution) ||
            restitution < 0 || restitution > 1)
        return 0;
    object->mass = mass;
    object->restitution = restitution;
    object->physics_enabled = 1;
    vk_emulator_enable_frames(emulator);
    return 1;
}

int vk_emulator_set_3d_gravity(VkEmulator *emulator, float x, float y,
        float z) {
    if (!emulator || !isfinite(x) || !isfinite(y) || !isfinite(z)) return 0;
    emulator->gravity_3d_x = x;
    emulator->gravity_3d_y = y;
    emulator->gravity_3d_z = z;
    vk_emulator_enable_frames(emulator);
    return 1;
}

int vk_emulator_set_3d_velocity(VkEmulator *emulator, const char *id,
        float x, float y, float z) {
    VkEmulatorObject3D *object = find_3d_object(emulator, id);
    if (!object || !isfinite(x) || !isfinite(y) || !isfinite(z)) return 0;
    object->velocity = vector3(x, y, z);
    object->physics_enabled = 1;
    vk_emulator_enable_frames(emulator);
    return 1;
}

int vk_emulator_set_3d_follow(VkEmulator *emulator, const char *id,
        const char *target, float speed) {
    VkEmulatorObject3D *object = find_3d_object(emulator, id);
    if (!object || !target || !find_3d_object(emulator, target) ||
            !isfinite(speed) || speed < 0)
        return 0;
    char *copy = duplicate_text(target);
    if (!copy) return 0;
    free(object->follow_target);
    object->follow_target = copy;
    object->follow_speed = speed;
    vk_emulator_enable_frames(emulator);
    return 1;
}

int vk_emulator_set_3d_animation(VkEmulator *emulator, const char *id,
        float x, float y, float z, float duration) {
    VkEmulatorObject3D *object = find_3d_object(emulator, id);
    if (!object || !isfinite(x) || !isfinite(y) || !isfinite(z) ||
            !isfinite(duration) || duration <= 0)
        return 0;
    object->animation_offset = vector3(x, y, z);
    object->animation_previous = vector3(0, 0, 0);
    object->animation_duration = duration;
    object->animation_start_ns = SDL_GetTicksNS();
    vk_emulator_enable_frames(emulator);
    return 1;
}

static void remove_3d_at(VkEmulator *emulator, size_t index) {
    size_t old_count = emulator->object_3d_count;
    size_t new_count = old_count - 1;
    VkEmulatorObject3D *objects = objects_3d(emulator);
    VkEmulatorObject3D *object = &objects[index];
    free_3d_object(object);
    memmove(&objects[index], &objects[index + 1],
            (new_count - index) * sizeof(*object));
    if (emulator->previous_contacts_3d &&
            emulator->previous_3d_count == old_count &&
            emulator->previous_contact_3d_size == old_count * old_count) {
        unsigned char *contacts = emulator->previous_contacts_3d;
        for (size_t row = 0; row < new_count; row++) {
            size_t old_row = row >= index ? row + 1 : row;
            for (size_t column = 0; column < new_count; column++) {
                size_t old_column = column >= index ? column + 1 : column;
                contacts[row * new_count + column] =
                        contacts[old_row * old_count + old_column];
            }
        }
        emulator->previous_contact_3d_size = new_count * new_count;
        emulator->previous_3d_count = new_count;
    } else {
        free(emulator->previous_contacts_3d);
        emulator->previous_contacts_3d = NULL;
        emulator->previous_contact_3d_size = 0;
        emulator->previous_3d_count = 0;
    }
    emulator->object_3d_count = new_count;
}

int vk_emulator_remove_3d(VkEmulator *emulator, const char *id) {
    if (!emulator || !id) return 0;
    VkEmulatorObject3D *object = find_3d_object(emulator, id);
    if (!object) return 1;
    for (size_t index = 0; index < emulator->key_move_count;) {
        VkEmulatorKeyMove *move = &emulator->key_moves[index];
        if (!move->is_3d || strcmp(move->id, id)) {
            index++;
            continue;
        }
        free(move->id);
        free(move->key);
        memmove(move, move + 1,
                (emulator->key_move_count - index - 1) * sizeof(*move));
        emulator->key_move_count--;
    }
    VkEmulatorObject3D *objects = objects_3d(emulator);
    for (size_t index = 0; index < emulator->object_3d_count; index++) {
        if (objects[index].follow_target &&
                !strcmp(objects[index].follow_target, id)) {
            free(objects[index].follow_target);
            objects[index].follow_target = NULL;
            objects[index].follow_speed = 0;
        }
    }
    remove_3d_at(emulator, (size_t)(object - objects_3d(emulator)));
    return 1;
}

int vk_emulator_move_3d(VkEmulator *emulator, const char *id,
        float x, float y, float z) {
    VkEmulatorObject3D *object = find_3d_object(emulator, id);
    if (!object || !isfinite(x) || !isfinite(y) || !isfinite(z)) return 0;
    object->position = vector3_add(object->position, vector3(x, y, z));
    return 1;
}

int vk_emulator_apply_3d_force(VkEmulator *emulator, const char *id,
        float x, float y, float z, double delta_time) {
    VkEmulatorObject3D *object = find_3d_object(emulator, id);
    if (!object || !isfinite(x) || !isfinite(y) || !isfinite(z) ||
            !isfinite(delta_time) || delta_time < 0)
        return 0;
    if (object->mass > 0) {
        object->velocity.x += (float)(x * delta_time / object->mass);
        object->velocity.y += (float)(y * delta_time / object->mass);
        object->velocity.z += (float)(z * delta_time / object->mass);
        object->physics_enabled = 1;
    }
    vk_emulator_enable_frames(emulator);
    return 1;
}

int vk_emulator_add_widget(VkEmulator *emulator, VkEmulatorKind kind, const char *text,
        float x, float y, float width, float height, const char *color) {
    if (!emulator || !text || width < 0 || height < 0) return 0;
    if (emulator->widget_count == emulator->widget_capacity) {
        size_t capacity = emulator->widget_capacity ? emulator->widget_capacity * 2 : 16;
        if (capacity > SIZE_MAX / sizeof(*emulator->widgets)) return 0;
        VkEmulatorWidget *grown = realloc(emulator->widgets, capacity * sizeof(*grown));
        if (!grown) return 0;
        emulator->widgets = grown;
        emulator->widget_capacity = capacity;
    }
    VkEmulatorWidget widget = {};
    widget.kind = kind;
    widget.text = duplicate_text(text);
    widget.value = duplicate_text("");
    widget.x = x;
    widget.y = y;
    widget.width = width;
    widget.height = height;
    if (kind == VK_EMULATOR_RECT || kind == VK_EMULATOR_CIRCLE) {
        widget.mass = 1.0f;
        widget.restitution = 0.25f;
    }
    if (!widget.text || !widget.value) {
        free(widget.text);
        free(widget.value);
        return 0;
    }
    if (kind == VK_EMULATOR_INPUT) {
        widget.red = 255;
        widget.green = 255;
        widget.blue = 255;
    } else {
        widget.red = 210;
        widget.green = 220;
        widget.blue = 232;
    }
    if (color && color[0] && !parse_color(color, &widget.red, &widget.green, &widget.blue)) {
        free(widget.text);
        free(widget.value);
        return 0;
    }
    emulator->widgets[emulator->widget_count] = widget;
    emulator->last_widget = emulator->widget_count++;
    emulator->last_created_3d_object = 0;
    return 1;
}

int vk_emulator_set_last_id(VkEmulator *emulator, const char *id) {
    if (!emulator || emulator->last_widget >= emulator->widget_count || !id || !*id) return 0;
    VkEmulatorWidget *widget = &emulator->widgets[emulator->last_widget];
    char *copy = duplicate_text(id);
    if (!copy) return 0;
    free(widget->id);
    widget->id = copy;
    return 1;
}

int vk_emulator_bind(VkEmulator *emulator, const char *id, const char *variable) {
    VkEmulatorWidget *widget = emulator && id ? find_widget(emulator, id) : NULL;
    if (!widget || !variable || !*variable) return 0;
    char *copy = duplicate_text(variable);
    if (!copy) return 0;
    free(widget->binding);
    widget->binding = copy;
    return 1;
}

int vk_emulator_set_callback(VkEmulator *emulator, const char *id, const char *label) {
    VkEmulatorWidget *widget = emulator && id ? find_widget(emulator, id) : NULL;
    if (!widget || widget->kind != VK_EMULATOR_BUTTON || !label || !*label) return 0;
    char *copy = duplicate_text(label);
    if (!copy) return 0;
    free(widget->callback);
    widget->callback = copy;
    return 1;
}

int vk_emulator_set_value(VkEmulator *emulator, const char *id, const char *value) {
    VkEmulatorWidget *widget = emulator && id ? find_widget(emulator, id) : NULL;
    if (!widget || !value) return 0;
    char *copy = duplicate_text(value);
    if (!copy) return 0;
    free(widget->value);
    widget->value = copy;
    return 1;
}

static int is_2d_object(const VkEmulatorWidget *widget) {
    return widget && (widget->kind == VK_EMULATOR_RECT ||
            widget->kind == VK_EMULATOR_CIRCLE);
}

int vk_emulator_set_2d_physics(VkEmulator *emulator, const char *id,
        float mass, float restitution) {
    VkEmulatorWidget *widget = emulator && id ? find_widget(emulator, id) : NULL;
    if (!is_2d_object(widget) || !isfinite(mass) || mass < 0 ||
            !isfinite(restitution) || restitution < 0 || restitution > 1)
        return 0;
    widget->mass = mass;
    widget->restitution = restitution;
    vk_emulator_enable_frames(emulator);
    return 1;
}

int vk_emulator_set_2d_gravity(VkEmulator *emulator, float x, float y) {
    if (!emulator || !isfinite(x) || !isfinite(y)) return 0;
    emulator->gravity_x = x;
    emulator->gravity_y = y;
    vk_emulator_enable_frames(emulator);
    return 1;
}

int vk_emulator_set_2d_velocity(VkEmulator *emulator, const char *id,
        float x, float y) {
    VkEmulatorWidget *widget = emulator && id ? find_widget(emulator, id) : NULL;
    if (!is_2d_object(widget) || !isfinite(x) || !isfinite(y)) return 0;
    widget->velocity_x = x;
    widget->velocity_y = y;
    vk_emulator_enable_frames(emulator);
    return 1;
}

int vk_emulator_add_2d_keymove(VkEmulator *emulator, const char *id,
        const char *key, float x, float y) {
    VkEmulatorWidget *widget = emulator && id ? find_widget(emulator, id) : NULL;
    if (!is_2d_object(widget) || !key || !key[0] || strlen(key) > 16 ||
            !isfinite(x) || !isfinite(y))
        return 0;
    if (emulator->key_move_count == emulator->key_move_capacity) {
        size_t capacity = emulator->key_move_capacity ?
                emulator->key_move_capacity * 2 : 8;
        if (capacity > SIZE_MAX / sizeof(*emulator->key_moves)) return 0;
        VkEmulatorKeyMove *grown = realloc(emulator->key_moves,
                capacity * sizeof(*grown));
        if (!grown) return 0;
        emulator->key_moves = grown;
        emulator->key_move_capacity = capacity;
    }
    char *id_copy = duplicate_text(id);
    char *key_copy = duplicate_text(key);
    if (!id_copy || !key_copy) {
        free(id_copy);
        free(key_copy);
        return 0;
    }
    emulator->key_moves[emulator->key_move_count++] =
            (VkEmulatorKeyMove){id_copy, key_copy, x, y, 0, 0};
    return 1;
}

static const VkEmulatorWidget *find_2d_scene(const VkEmulator *emulator) {
    for (size_t index = 0; index < emulator->widget_count; index++)
        if (emulator->widgets[index].kind == VK_EMULATOR_SCENE2D)
            return &emulator->widgets[index];
    return NULL;
}

int vk_emulator_move_2d(VkEmulator *emulator, const char *id, float x, float y) {
    VkEmulatorWidget *widget = emulator && id ? find_widget(emulator, id) : NULL;
    if (!is_2d_object(widget) || !isfinite(x) || !isfinite(y)) return 0;
    widget->x += x;
    widget->y += y;
    const VkEmulatorWidget *scene = find_2d_scene(emulator);
    if (scene) {
        widget->x = fmaxf(scene->x, fminf(widget->x,
                scene->x + fmaxf(0, scene->width - widget->width)));
        widget->y = fmaxf(scene->y, fminf(widget->y,
                scene->y + fmaxf(0, scene->height - widget->height)));
    }
    return 1;
}

int vk_emulator_apply_2d_force(VkEmulator *emulator, const char *id,
        float x, float y, double delta_time) {
    VkEmulatorWidget *widget = emulator && id ? find_widget(emulator, id) : NULL;
    if (!is_2d_object(widget) || !isfinite(x) || !isfinite(y) ||
            !isfinite(delta_time) || delta_time < 0)
        return 0;
    if (widget->mass > 0) {
        widget->velocity_x += (float)(x * delta_time / widget->mass);
        widget->velocity_y += (float)(y * delta_time / widget->mass);
    }
    vk_emulator_enable_frames(emulator);
    return 1;
}

static int detect_2d_collision(const VkEmulatorWidget *first,
        const VkEmulatorWidget *second, float *normal_x, float *normal_y,
        float *penetration) {
    float first_x = first->x + first->width * 0.5f;
    float first_y = first->y + first->height * 0.5f;
    float second_x = second->x + second->width * 0.5f;
    float second_y = second->y + second->height * 0.5f;
    if (first->kind == VK_EMULATOR_CIRCLE &&
            second->kind == VK_EMULATOR_CIRCLE) {
        float dx = second_x - first_x, dy = second_y - first_y;
        float distance = hypotf(dx, dy);
        float overlap = (first->width + second->width) * 0.5f - distance;
        if (overlap <= 0) return 0;
        *normal_x = distance > 0.0001f ? dx / distance : 1;
        *normal_y = distance > 0.0001f ? dy / distance : 0;
        *penetration = overlap;
        return 1;
    }
    if (first->kind == VK_EMULATOR_RECT &&
            second->kind == VK_EMULATOR_RECT) {
        float dx = second_x - first_x, dy = second_y - first_y;
        float overlap_x = (first->width + second->width) * 0.5f - fabsf(dx);
        float overlap_y = (first->height + second->height) * 0.5f - fabsf(dy);
        if (overlap_x <= 0 || overlap_y <= 0) return 0;
        if (overlap_x < overlap_y) {
            *normal_x = dx < 0 ? -1 : 1;
            *normal_y = 0;
            *penetration = overlap_x;
        } else {
            *normal_x = 0;
            *normal_y = dy < 0 ? -1 : 1;
            *penetration = overlap_y;
        }
        return 1;
    }

    int reverse = first->kind != VK_EMULATOR_CIRCLE;
    const VkEmulatorWidget *circle = reverse ? second : first;
    const VkEmulatorWidget *box = reverse ? first : second;
    float center_x = circle->x + circle->width * 0.5f;
    float center_y = circle->y + circle->height * 0.5f;
    float nearest_x = fmaxf(box->x, fminf(center_x, box->x + box->width));
    float nearest_y = fmaxf(box->y, fminf(center_y, box->y + box->height));
    float dx = nearest_x - center_x, dy = nearest_y - center_y;
    float distance = hypotf(dx, dy), radius = circle->width * 0.5f;
    if (distance >= radius) return 0;
    if (distance > 0.0001f) {
        *normal_x = dx / distance;
        *normal_y = dy / distance;
        *penetration = radius - distance;
    } else {
        float left = center_x - box->x;
        float right = box->x + box->width - center_x;
        float top = center_y - box->y;
        float bottom = box->y + box->height - center_y;
        float edge = fminf(fminf(left, right), fminf(top, bottom));
        if (edge == left) { *normal_x = 1; *normal_y = 0; }
        else if (edge == right) { *normal_x = -1; *normal_y = 0; }
        else if (edge == top) { *normal_x = 0; *normal_y = 1; }
        else { *normal_x = 0; *normal_y = -1; }
        *penetration = radius + edge;
    }
    if (reverse) { *normal_x = -*normal_x; *normal_y = -*normal_y; }
    return 1;
}

static int is_2d_widget(const VkEmulatorWidget *widget) {
    return widget->kind == VK_EMULATOR_RECT ||
            widget->kind == VK_EMULATOR_CIRCLE;
}

int vk_emulator_step_2d(VkEmulator *emulator, double delta_time,
        VkEmulatorCollision *collision) {
    if (!emulator || !collision || !isfinite(delta_time) || delta_time < 0)
        return 0;
    memset(collision, 0, sizeof(*collision));
    delta_time = fmin(0.05, delta_time);
    size_t widget_count = emulator->widget_count;
    if (widget_count && widget_count > SIZE_MAX / widget_count) return 0;
    size_t contact_size = widget_count * widget_count;
    unsigned char *current_contacts = calloc(contact_size ? contact_size : 1, 1);
    if (!current_contacts) return 0;
    if (!emulator->previous_contacts ||
            emulator->previous_contact_size != contact_size ||
            emulator->previous_widget_count != widget_count) {
        unsigned char *grown = realloc(emulator->previous_contacts,
                contact_size ? contact_size : 1);
        if (!grown) { free(current_contacts); return 0; }
        emulator->previous_contacts = grown;
        memset(emulator->previous_contacts, 0, contact_size ? contact_size : 1);
        emulator->previous_contact_size = contact_size;
        emulator->previous_widget_count = widget_count;
    }

    const VkEmulatorWidget *scene = find_2d_scene(emulator);
    float minimum_size = 8.0f;
    if (scene)
        minimum_size = fmaxf(8.0f, fminf(scene->width, scene->height) / 40.0f);
    float maximum_speed = 0;
    for (size_t index = 0; index < widget_count; index++) {
        const VkEmulatorWidget *widget = &emulator->widgets[index];
        if (is_2d_widget(widget))
            maximum_speed = fmaxf(maximum_speed,
                    hypotf(widget->velocity_x, widget->velocity_y));
    }
    size_t substeps = (size_t)ceilf(maximum_speed * (float)delta_time /
            minimum_size);
    if (substeps < 1) substeps = 1;
    if (substeps > 8) substeps = 8;
    float step = (float)delta_time / (float)substeps;
    for (size_t substep = 0; substep < substeps; substep++) {
        for (size_t index = 0; index < widget_count; index++) {
            VkEmulatorWidget *widget = &emulator->widgets[index];
            if (!is_2d_widget(widget) || widget->mass <= 0) continue;
            widget->velocity_x += emulator->gravity_x * step;
            widget->velocity_y += emulator->gravity_y * step;
            widget->x += widget->velocity_x * step;
            widget->y += widget->velocity_y * step;
            if (scene) {
                if (widget->width >= scene->width) {
                    widget->x = scene->x;
                    widget->velocity_x = 0;
                } else if (widget->x < scene->x) {
                    widget->x = scene->x;
                    widget->velocity_x = fabsf(widget->velocity_x) *
                            widget->restitution;
                } else if (widget->x + widget->width > scene->x + scene->width) {
                    widget->x = scene->x + scene->width - widget->width;
                    widget->velocity_x = -fabsf(widget->velocity_x) *
                            widget->restitution;
                }
                if (widget->height >= scene->height) {
                    widget->y = scene->y;
                    widget->velocity_y = 0;
                } else if (widget->y < scene->y) {
                    widget->y = scene->y;
                    widget->velocity_y = fabsf(widget->velocity_y) *
                            widget->restitution;
                } else if (widget->y + widget->height > scene->y + scene->height) {
                    widget->y = scene->y + scene->height - widget->height;
                    widget->velocity_y = -fabsf(widget->velocity_y) *
                            widget->restitution;
                }
            }
        }
        for (size_t first_index = 0; first_index < widget_count; first_index++) {
            VkEmulatorWidget *first = &emulator->widgets[first_index];
            if (!is_2d_widget(first)) continue;
            for (size_t second_index = first_index + 1;
                    second_index < widget_count; second_index++) {
                VkEmulatorWidget *second = &emulator->widgets[second_index];
                if (!is_2d_widget(second)) continue;
                float normal_x = 0, normal_y = 0, penetration = 0;
                if (!detect_2d_collision(first, second, &normal_x, &normal_y,
                        &penetration))
                    continue;
                current_contacts[first_index * widget_count + second_index] = 1;
                float inverse_first = first->mass > 0 ? 1 / first->mass : 0;
                float inverse_second = second->mass > 0 ? 1 / second->mass : 0;
                float inverse_total = inverse_first + inverse_second;
                if (inverse_total <= 0) continue;
                float correction = fmaxf(0, penetration - 0.01f) * 0.8f /
                        inverse_total;
                first->x -= normal_x * correction * inverse_first;
                first->y -= normal_y * correction * inverse_first;
                second->x += normal_x * correction * inverse_second;
                second->y += normal_y * correction * inverse_second;
                float relative_x = second->velocity_x - first->velocity_x;
                float relative_y = second->velocity_y - first->velocity_y;
                float normal_speed = relative_x * normal_x + relative_y * normal_y;
                if (normal_speed < 0) {
                    float restitution = fminf(first->restitution,
                            second->restitution);
                    float impulse = -(1 + restitution) * normal_speed /
                            inverse_total;
                    first->velocity_x -= impulse * normal_x * inverse_first;
                    first->velocity_y -= impulse * normal_y * inverse_first;
                    second->velocity_x += impulse * normal_x * inverse_second;
                    second->velocity_y += impulse * normal_y * inverse_second;
                }
            }
        }
    }

    for (size_t first = 0; first < widget_count; first++) {
        for (size_t second = first + 1; second < widget_count; second++) {
            size_t pair = first * widget_count + second;
            int current = current_contacts[pair] != 0;
            int previous = emulator->previous_contacts[pair] != 0;
            if (current) {
                collision->collision_count++;
                if (!previous) collision->collision_entered = 1;
                if (!collision->collision_a) {
                    collision->collision_a = emulator->widgets[first].id;
                    collision->collision_b = emulator->widgets[second].id;
                }
            } else if (previous) {
                collision->collision_exited = 1;
                const char *first_id = emulator->widgets[first].id ?
                        emulator->widgets[first].id : "";
                const char *second_id = emulator->widgets[second].id ?
                        emulator->widgets[second].id : "";
                const char *chosen_first = collision->collision_a ?
                        collision->collision_a : NULL;
                const char *chosen_second = collision->collision_b ?
                        collision->collision_b : NULL;
                if (!chosen_first || strcmp(first_id, chosen_first) < 0 ||
                        (!strcmp(first_id, chosen_first) &&
                        strcmp(second_id, chosen_second ? chosen_second : "") < 0)) {
                    collision->collision_a = first_id;
                    collision->collision_b = second_id;
                }
            }
        }
    }
    collision->collision = collision->collision_count != 0;
    memcpy(emulator->previous_contacts, current_contacts,
            contact_size ? contact_size : 1);
    free(current_contacts);
    return 1;
}

static int detect_3d_collision(VkEmulatorObject3D *first,
        VkEmulatorObject3D *second, float angle_first, float angle_second,
        VkEmulatorVector3 *normal, float *penetration) {
    if (first->primitive == VK_EMULATOR_3D_BOX &&
            second->primitive == VK_EMULATOR_3D_BOX) {
        VkEmulatorVector3 axes[] = {
            vector3_rotate_y(vector3(1, 0, 0), angle_first),
            vector3_rotate_y(vector3(0, 0, 1), angle_first),
            vector3_rotate_y(vector3(1, 0, 0), angle_second),
            vector3_rotate_y(vector3(0, 0, 1), angle_second),
            vector3(0, 1, 0)
        };
        VkEmulatorVector3 delta = vector3_subtract(second->position,
                first->position);
        float minimum = FLT_MAX;
        for (size_t index = 0; index < 5; index++) {
            VkEmulatorVector3 axis = axes[index];
            float first_radius =
                    fabsf(vector3_dot(axis, axes[0])) * first->half_size.x +
                    fabsf(vector3_dot(axis, axes[1])) * first->half_size.z +
                    fabsf(axis.y) * first->half_size.y;
            float second_radius =
                    fabsf(vector3_dot(axis, axes[2])) * second->half_size.x +
                    fabsf(vector3_dot(axis, axes[3])) * second->half_size.z +
                    fabsf(axis.y) * second->half_size.y;
            float projected = vector3_dot(delta, axis);
            float overlap = first_radius + second_radius - fabsf(projected);
            if (overlap <= 0) return 0;
            if (overlap < minimum) {
                minimum = overlap;
                *normal = vector3_scale(axis, projected < 0 ? -1 : 1);
            }
        }
        *penetration = minimum;
        return 1;
    }

    int box_first = first->primitive == VK_EMULATOR_3D_BOX &&
            second->primitive == VK_EMULATOR_3D_SPHERE;
    int box_second = first->primitive == VK_EMULATOR_3D_SPHERE &&
            second->primitive == VK_EMULATOR_3D_BOX;
    if (box_first || box_second) {
        VkEmulatorObject3D *box = box_first ? first : second;
        VkEmulatorObject3D *sphere = box_first ? second : first;
        float angle = box_first ? angle_first : angle_second;
        VkEmulatorVector3 relative = vector3_rotate_y(
                vector3_subtract(sphere->position, box->position), -angle);
        VkEmulatorVector3 half = box->half_size;
        VkEmulatorVector3 nearest = vector3(
                fmaxf(-half.x, fminf(half.x, relative.x)),
                fmaxf(-half.y, fminf(half.y, relative.y)),
                fmaxf(-half.z, fminf(half.z, relative.z)));
        VkEmulatorVector3 delta = vector3_subtract(nearest, relative);
        float distance = vector3_length(delta);
        if (distance >= sphere->bounding_radius) return 0;
        VkEmulatorVector3 sphere_to_box;
        if (distance > 0.000001f) {
            sphere_to_box = vector3_scale(delta, 1 / distance);
            *penetration = sphere->bounding_radius - distance;
        } else {
            float edge_x = half.x - fabsf(relative.x);
            float edge_y = half.y - fabsf(relative.y);
            float edge_z = half.z - fabsf(relative.z);
            if (edge_x <= edge_y && edge_x <= edge_z) {
                sphere_to_box = vector3(relative.x < 0 ? 1 : -1, 0, 0);
                *penetration = sphere->bounding_radius + edge_x;
            } else if (edge_y <= edge_z) {
                sphere_to_box = vector3(0, relative.y < 0 ? 1 : -1, 0);
                *penetration = sphere->bounding_radius + edge_y;
            } else {
                sphere_to_box = vector3(0, 0, relative.z < 0 ? 1 : -1);
                *penetration = sphere->bounding_radius + edge_z;
            }
        }
        sphere_to_box = vector3_rotate_y(sphere_to_box, angle);
        *normal = box_first ? vector3_scale(sphere_to_box, -1) :
                sphere_to_box;
        return 1;
    }

    VkEmulatorVector3 delta = vector3_subtract(second->position,
            first->position);
    float distance = vector3_length(delta);
    *penetration = first->bounding_radius + second->bounding_radius -
            distance;
    if (*penetration <= 0) return 0;
    *normal = distance > 0.0001f ? vector3_scale(delta, 1 / distance) :
            vector3(1, 0, 0);
    return 1;
}

int vk_emulator_step_3d(VkEmulator *emulator, double delta_time,
        VkEmulatorCollision *collision) {
    if (!emulator || !collision || !isfinite(delta_time) || delta_time < 0)
        return 0;
    memset(collision, 0, sizeof(*collision));
    delta_time = fmin(0.05, delta_time);
    size_t object_count = emulator->object_3d_count;
    if (object_count && object_count > SIZE_MAX / object_count) return 0;
    size_t contact_size = object_count * object_count;
    unsigned char *current_contacts = calloc(contact_size ? contact_size : 1, 1);
    if (!current_contacts) return 0;
    if (!emulator->previous_contacts_3d ||
            emulator->previous_contact_3d_size != contact_size ||
            emulator->previous_3d_count != object_count) {
        unsigned char *grown = realloc(emulator->previous_contacts_3d,
                contact_size ? contact_size : 1);
        if (!grown) { free(current_contacts); return 0; }
        emulator->previous_contacts_3d = grown;
        memset(emulator->previous_contacts_3d, 0,
                contact_size ? contact_size : 1);
        emulator->previous_contact_3d_size = contact_size;
        emulator->previous_3d_count = object_count;
    }
    VkEmulatorObject3D *objects = objects_3d(emulator);
    uint64_t now = SDL_GetTicksNS();
    float maximum_speed = 0, minimum_radius = 10000;
    for (size_t index = 0; index < object_count; index++) {
        VkEmulatorObject3D *object = &objects[index];
        if (object->animation_duration > 0) {
            double elapsed = (double)(now - object->animation_start_ns) /
                    1000000000.0;
            float phase = fmodf((float)fmax(0, elapsed),
                    object->animation_duration) / object->animation_duration;
            VkEmulatorVector3 offset = vector3_scale(object->animation_offset,
                    1 - fabsf(2 * phase - 1));
            object->position = vector3_add(object->position,
                    vector3_subtract(offset, object->animation_previous));
            object->animation_previous = offset;
        }
        VkEmulatorObject3D *target = find_3d_object(emulator,
                object->follow_target ? object->follow_target : "");
        if (target && object->follow_speed > 0) {
            VkEmulatorVector3 delta = vector3_subtract(target->position,
                    object->position);
            float distance = vector3_length(delta);
            if (distance > 0.000001f)
                object->position = vector3_add(object->position,
                        vector3_scale(delta,
                        fminf(distance, object->follow_speed *
                                (float)delta_time) / distance));
        }
        if (object->physics_enabled) {
            maximum_speed = fmaxf(maximum_speed,
                    vector3_length(object->velocity));
            if (object->bounding_radius > 0)
                minimum_radius = fminf(minimum_radius,
                        object->bounding_radius);
        }
    }
    float feature_size = fmaxf(0.1f, fminf(1, minimum_radius));
    size_t substeps = (size_t)ceilf(maximum_speed * (float)delta_time /
            feature_size);
    if (substeps < 1) substeps = 1;
    if (substeps > 8) substeps = 8;
    float step = (float)delta_time / (float)substeps;
    for (size_t substep = 0; substep < substeps; substep++) {
        for (size_t index = 0; index < object_count; index++) {
            VkEmulatorObject3D *object = &objects[index];
            if (!object->physics_enabled || object->mass <= 0) continue;
            object->velocity.x += emulator->gravity_3d_x * step;
            object->velocity.y += emulator->gravity_3d_y * step;
            object->velocity.z += emulator->gravity_3d_z * step;
            object->position = vector3_add(object->position,
                    vector3_scale(object->velocity, step));
        }
        for (size_t first_index = 0; first_index < object_count;
                first_index++) {
            VkEmulatorObject3D *first = &objects[first_index];
            if (!first->physics_enabled) continue;
            float first_angle = first->spin_period > 0 ?
                    (float)((double)(now - first->spin_start_ns) /
                    1000000000.0 * 6.283185307 / first->spin_period) : 0;
            for (size_t second_index = first_index + 1;
                    second_index < object_count; second_index++) {
                VkEmulatorObject3D *second = &objects[second_index];
                if (!second->physics_enabled) continue;
                float second_angle = second->spin_period > 0 ?
                        (float)((double)(now - second->spin_start_ns) /
                        1000000000.0 * 6.283185307 /
                                second->spin_period) : 0;
                VkEmulatorVector3 normal = {0, 0, 0};
                float penetration = 0;
                if (!detect_3d_collision(first, second, first_angle,
                        second_angle, &normal, &penetration))
                    continue;
                current_contacts[first_index * object_count +
                        second_index] = 1;
                float inverse_first = first->mass > 0 ?
                        1 / first->mass : 0;
                float inverse_second = second->mass > 0 ?
                        1 / second->mass : 0;
                float inverse_total = inverse_first + inverse_second;
                if (inverse_total <= 0) continue;
                float correction = fmaxf(0, penetration - 0.001f) * 0.8f /
                        inverse_total;
                first->position = vector3_subtract(first->position,
                        vector3_scale(normal, correction * inverse_first));
                second->position = vector3_add(second->position,
                        vector3_scale(normal, correction * inverse_second));
                float normal_speed = vector3_dot(
                        vector3_subtract(second->velocity, first->velocity),
                        normal);
                if (normal_speed < 0) {
                    float impulse = -(1 + fminf(first->restitution,
                            second->restitution)) * normal_speed / inverse_total;
                    first->velocity = vector3_subtract(first->velocity,
                            vector3_scale(normal, impulse * inverse_first));
                    second->velocity = vector3_add(second->velocity,
                            vector3_scale(normal, impulse * inverse_second));
                }
            }
        }
    }
    for (size_t first = 0; first < object_count; first++) {
        for (size_t second = first + 1; second < object_count; second++) {
            size_t pair = first * object_count + second;
            int current = current_contacts[pair] != 0;
            int previous = emulator->previous_contacts_3d[pair] != 0;
            if (current) {
                collision->collision_count++;
                if (!previous) collision->collision_entered = 1;
                if (!collision->collision_a) {
                    collision->collision_a = objects[first].id;
                    collision->collision_b = objects[second].id;
                }
            } else if (previous) {
                collision->collision_exited = 1;
                const char *first_id = objects[first].id ?
                        objects[first].id : "";
                const char *second_id = objects[second].id ?
                        objects[second].id : "";
                const char *chosen_first = collision->collision_a ?
                        collision->collision_a : NULL;
                const char *chosen_second = collision->collision_b ?
                        collision->collision_b : NULL;
                if (!chosen_first || strcmp(first_id, chosen_first) < 0 ||
                        (!strcmp(first_id, chosen_first) &&
                        strcmp(second_id, chosen_second ? chosen_second : "") < 0)) {
                    collision->collision_a = first_id;
                    collision->collision_b = second_id;
                }
            }
        }
    }
    collision->collision = collision->collision_count != 0;
    memcpy(emulator->previous_contacts_3d, current_contacts,
            contact_size ? contact_size : 1);
    free(current_contacts);
    return 1;
}

void vk_emulator_enable_frames(VkEmulator *emulator) {
    if (emulator) emulator->frames_enabled = 1;
}

static void draw_widget(SDL_Renderer *renderer, const VkEmulatorWidget *widget) {
    SDL_FRect bounds = {widget->x, widget->y, widget->width, widget->height};
    SDL_SetRenderDrawColor(renderer, widget->red, widget->green, widget->blue, 255);
    if (widget->kind == VK_EMULATOR_CIRCLE) {
        float radius = widget->width / 2.0f;
        float center_x = widget->x + radius, center_y = widget->y + radius;
        for (int y = -(int)radius; y <= (int)radius; y++) {
            float half_width = SDL_sqrtf(radius * radius - (float)(y * y));
            SDL_RenderLine(renderer, center_x - half_width, center_y + y,
                           center_x + half_width, center_y + y);
        }
    } else if (widget->kind == VK_EMULATOR_SCENE2D) {
        SDL_SetRenderDrawColor(renderer, 228, 234, 240, 255);
        SDL_RenderFillRect(renderer, &bounds);
        SDL_SetRenderDrawColor(renderer, 196, 207, 220, 255);
        for (float x = widget->x + 24; x < widget->x + widget->width; x += 24)
            SDL_RenderLine(renderer, x, widget->y, x, widget->y + widget->height);
        for (float y = widget->y + 24; y < widget->y + widget->height; y += 24)
            SDL_RenderLine(renderer, widget->x, y, widget->x + widget->width, y);
    } else if (widget->kind != VK_EMULATOR_SCENE3D) {
        SDL_RenderFillRect(renderer, &bounds);
    }
    SDL_SetRenderDrawColor(renderer, 35, 44, 54, 255);
    SDL_RenderRect(renderer, &bounds);
    if (widget->kind == VK_EMULATOR_LABEL) {
        const char *value = widget->value && widget->value[0] ? widget->value : widget->text;
        SDL_RenderDebugText(renderer, widget->x + 6, widget->y + 6, value);
    } else if (widget->kind == VK_EMULATOR_BUTTON) {
        SDL_RenderDebugText(renderer, widget->x + 6, widget->y + 6, widget->text);
    } else if (widget->kind == VK_EMULATOR_INPUT) {
        const char *value = widget->value && widget->value[0] ? widget->value : widget->text;
        SDL_RenderDebugText(renderer, widget->x + 6, widget->y + 6, value);
    }
}

typedef struct {
    SDL_Vertex vertices[3];
    float depth;
} VkEmulatorDrawTriangle;

static int compare_draw_triangles(const void *first, const void *second) {
    const VkEmulatorDrawTriangle *a = (const VkEmulatorDrawTriangle *)first, *b = (const VkEmulatorDrawTriangle *)second;
    return (a->depth < b->depth) - (a->depth > b->depth);
}

static size_t clip_triangle_near(const VkEmulatorVector3 input[3],
        VkEmulatorVector3 output[4], float near_plane) {
    size_t count = 0;
    VkEmulatorVector3 previous = input[2];
    int previous_inside = previous.z >= near_plane;
    for (size_t index = 0; index < 3; index++) {
        VkEmulatorVector3 current = input[index];
        int current_inside = current.z >= near_plane;
        if (current_inside != previous_inside) {
            float fraction = (near_plane - previous.z) /
                    (current.z - previous.z);
            output[count++] = vector3_add(previous,
                    vector3_scale(vector3_subtract(current, previous),
                    fraction));
        }
        if (current_inside) output[count++] = current;
        previous = current;
        previous_inside = current_inside;
    }
    return count;
}

static int append_draw_triangle(VkEmulatorDrawTriangle **triangles,
        size_t *count, size_t *capacity, const SDL_FPoint points[3],
        const float depths[3], float red, float green, float blue) {
    if (*count == *capacity) {
        size_t next = *capacity ? *capacity * 2 : 128;
        if (next > (size_t)INT_MAX / 3 ||
                next > SIZE_MAX / sizeof(**triangles))
            return 0;
        VkEmulatorDrawTriangle *grown = realloc(*triangles,
                next * sizeof(*grown));
        if (!grown) return 0;
        *triangles = grown;
        *capacity = next;
    }
    VkEmulatorDrawTriangle *triangle = &(*triangles)[(*count)++];
    triangle->depth = (depths[0] + depths[1] + depths[2]) / 3.0f;
    for (size_t index = 0; index < 3; index++) {
        triangle->vertices[index] = (SDL_Vertex){
            .position = points[index],
            .color = {red, green, blue, 1},
            .tex_coord = {0, 0}
        };
    }
    return 1;
}

static int render_3d_scene(SDL_Renderer *renderer, VkEmulator *emulator,
        const VkEmulatorWidget *scene) {
    SDL_FRect bounds = {scene->x, scene->y, scene->width, scene->height};
    SDL_SetRenderDrawColor(renderer, 9, 14, 19, 255);
    if (!SDL_RenderFillRect(renderer, &bounds)) return 0;
    SDL_Rect clip = {(int)scene->x, (int)scene->y, (int)scene->width,
            (int)scene->height};
    if (!SDL_SetRenderClipRect(renderer, &clip)) return 0;

    float camera_offset_x = emulator->camera_distance *
            cosf(emulator->camera_pitch) * sinf(emulator->camera_yaw);
    float camera_offset_y = emulator->camera_distance *
            sinf(emulator->camera_pitch);
    float camera_offset_z = emulator->camera_distance *
            cosf(emulator->camera_pitch) * cosf(emulator->camera_yaw);
    VkEmulatorVector3 camera = vector3(
            emulator->camera_target_x + camera_offset_x,
            emulator->camera_target_y + camera_offset_y,
            emulator->camera_target_z + camera_offset_z);
    VkEmulatorVector3 target = vector3(emulator->camera_target_x,
            emulator->camera_target_y, emulator->camera_target_z);
    VkEmulatorVector3 forward = vector3_normalize(
            vector3_subtract(target, camera));
    VkEmulatorVector3 right = vector3_normalize(vector3_cross(forward,
            vector3(0, 1, 0)));
    VkEmulatorVector3 up = vector3_cross(right, forward);
    float focal_length = scene->width * 0.5f / tanf(0.392699082f);
    VkEmulatorObject3D *objects = objects_3d(emulator);
    VkEmulatorLight3D *lights = lights_3d(emulator);
    VkEmulatorDrawTriangle *draw_triangles = NULL;
    size_t draw_count = 0, draw_capacity = 0;
    int good = 1;
    for (size_t object_index = 0;
            object_index < emulator->object_3d_count && good; object_index++) {
        VkEmulatorObject3D *object = &objects[object_index];
        float spin = object->spin_period > 0 ?
                (float)((double)(SDL_GetTicksNS() - object->spin_start_ns) /
                1000000000.0 * 6.283185307 / object->spin_period) : 0;
        for (size_t triangle_index = 0;
                triangle_index < object->triangle_count && good;
                triangle_index++) {
            VkEmulatorTriangle3D *triangle =
                    &object->triangles[triangle_index];
            VkEmulatorVector3 local[] = {
                triangle->a, triangle->b, triangle->c
            };
            VkEmulatorVector3 world[3], view[3];
            for (size_t corner = 0; corner < 3; corner++) {
                world[corner] = vector3_add(
                        vector3_rotate_y(local[corner], spin),
                        object->position);
                VkEmulatorVector3 relative = vector3_subtract(world[corner],
                        camera);
                view[corner] = vector3(vector3_dot(relative, right),
                        vector3_dot(relative, up),
                        vector3_dot(relative, forward));
            }
            VkEmulatorVector3 clipped[4];
            size_t clipped_count = clip_triangle_near(view, clipped, 0.1f);
            if (clipped_count < 3) continue;
            VkEmulatorVector3 normal = vector3_normalize(vector3_cross(
                    vector3_subtract(world[1], world[0]),
                    vector3_subtract(world[2], world[0])));
            VkEmulatorVector3 center = vector3_scale(vector3_add(
                    vector3_add(world[0], world[1]), world[2]), 1.0f / 3.0f);
            float illumination = 0.22f, specular = 0;
            VkEmulatorVector3 view_direction = vector3_normalize(
                    vector3_subtract(camera, center));
            size_t light_count = emulator->light_3d_count;
            for (size_t light_index = 0; light_index < light_count;
                    light_index++) {
                VkEmulatorVector3 light_position =
                        lights[light_index].position;
                VkEmulatorVector3 to_light = vector3_subtract(light_position,
                        center);
                float distance = vector3_length(to_light);
                VkEmulatorVector3 direction = distance > 0.000001f ?
                        vector3_scale(to_light, 1.0f / distance) :
                        vector3(0, 1, 0);
                float energy = fminf(1.5f,
                        lights[light_index].intensity / 1000.0f) /
                        (1 + distance * distance * 0.0025f);
                illumination += fmaxf(0, vector3_dot(normal, direction)) *
                        energy;
                VkEmulatorVector3 halfway = vector3_normalize(
                        vector3_add(direction, view_direction));
                float diffuse = fmaxf(0, vector3_dot(normal, halfway));
                specular += powf(diffuse, 24) * energy * 0.24f;
            }
            if (!light_count) {
                VkEmulatorVector3 to_light =
                        vector3_subtract(vector3(4, 7, 9), center);
                float distance = vector3_length(to_light);
                VkEmulatorVector3 direction = vector3_normalize(to_light);
                illumination += fmaxf(0,
                        vector3_dot(normal, direction)) * 0.9f /
                        (1 + distance * distance * 0.0025f);
            }
            illumination = fminf(1, illumination);
            specular = fminf(0.4f, specular);
            for (size_t fan = 1; fan + 1 < clipped_count; fan++) {
                VkEmulatorVector3 projected[] = {
                    clipped[0], clipped[fan], clipped[fan + 1]
                };
                SDL_FPoint points[3];
                float depths[3];
                for (size_t corner = 0; corner < 3; corner++) {
                    points[corner] = (SDL_FPoint){
                        scene->x + scene->width * 0.5f +
                                projected[corner].x * focal_length /
                                        projected[corner].z,
                        scene->y + scene->height * 0.5f -
                                projected[corner].y * focal_length /
                                        projected[corner].z
                    };
                    depths[corner] = projected[corner].z;
                }
                float red = fminf(1, object->red * illumination + specular);
                float green = fminf(1,
                        object->green * illumination + specular);
                float blue = fminf(1, object->blue * illumination + specular);
                if (!append_draw_triangle(&draw_triangles, &draw_count,
                        &draw_capacity, points, depths, red, green, blue))
                    good = 0;
            }
        }
    }
    if (good && draw_count) {
        qsort(draw_triangles, draw_count, sizeof(*draw_triangles),
                compare_draw_triangles);
        SDL_Vertex *vertices = malloc(draw_count * 3 * sizeof(*vertices));
        if (!vertices) {
            good = 0;
        } else {
            for (size_t index = 0; index < draw_count; index++)
                memcpy(&vertices[index * 3], draw_triangles[index].vertices,
                        sizeof(draw_triangles[index].vertices));
            good = SDL_RenderGeometry(renderer, NULL, vertices,
                    (int)(draw_count * 3), NULL, 0);
            free(vertices);
        }
    }
    free(draw_triangles);
    SDL_SetRenderClipRect(renderer, NULL);
    SDL_SetRenderDrawColor(renderer, 35, 44, 54, 255);
    SDL_RenderRect(renderer, &bounds);
    SDL_SetRenderDrawColor(renderer, 235, 240, 245, 255);
    SDL_RenderDebugText(renderer, scene->x + 8, scene->y + 8,
            "Drag to rotate, scroll to zoom");
    return good;
}

static const char *key_name(SDL_Keycode key) {
    static char name[17];
    if ((key >= SDLK_A && key <= SDLK_Z) || (key >= SDLK_0 && key <= SDLK_9)) {
        name[0] = (char)key;
        name[1] = '\0';
        for (size_t index = 0; name[index]; index++)
            if (name[index] >= 'A' && name[index] <= 'Z')
                name[index] = (char)(name[index] - 'A' + 'a');
        return name;
    }
    switch (key) {
        case SDLK_SPACE: return "space";
        case SDLK_SEMICOLON: return ";";
        case SDLK_LEFT: return "left";
        case SDLK_RIGHT: return "right";
        case SDLK_UP: return "up";
        case SDLK_DOWN: return "down";
        case SDLK_HOME: return "home";
        case SDLK_END: return "end";
        case SDLK_PAGEUP: return "pageup";
        case SDLK_PAGEDOWN: return "pagedown";
        case SDLK_INSERT: return "insert";
        case SDLK_DELETE: return "delete";
        case SDLK_BACKSPACE: return "backspace";
        case SDLK_RETURN: return "enter";
        case SDLK_ESCAPE: return "escape";
        case SDLK_TAB: return "tab";
        default:
            if (key >= SDLK_F1 && key <= SDLK_F12) {
                snprintf(name, sizeof(name), "f%d",
                        (int)(key - SDLK_F1 + 1));
                return name;
            }
            return NULL;
    }
}

static double frame_delta(VkEmulator *emulator) {
    uint64_t now = SDL_GetTicksNS();
    if (!emulator->last_frame_ns) {
        emulator->last_frame_ns = now;
        return 0;
    }
    double delta = (double)(now - emulator->last_frame_ns) / 1000000000.0;
    emulator->last_frame_ns = now;
    if (delta < 0) return 0;
    return fmin(0.05, delta);
}

static int redraw(VkEmulator *emulator, char *error, size_t error_size) {
    SDL_Renderer *renderer = (SDL_Renderer *)emulator->renderer;
    SDL_SetRenderDrawColor(renderer, 245, 247, 250, 255);
    SDL_RenderClear(renderer);
    for (size_t index = 0; index < emulator->widget_count; index++) {
        VkEmulatorWidget *widget = &emulator->widgets[index];
        if (widget->kind == VK_EMULATOR_SCENE3D)
            render_3d_scene(renderer, emulator, widget);
        else if (widget->turn_period > 0) {
            if (!widget->turn_texture) {
                widget->turn_texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA8888,
                        SDL_TEXTUREACCESS_TARGET, (int)ceilf(widget->width), (int)ceilf(widget->height));
                if (!widget->turn_texture ||
                        !SDL_SetTextureBlendMode((SDL_Texture *)widget->turn_texture, SDL_BLENDMODE_BLEND)) {
                    snprintf(error, error_size, "Could not create rotating control: %s", SDL_GetError());
                    return 0;
                }
            }
            if (!SDL_SetRenderTarget(renderer, (SDL_Texture *)widget->turn_texture)) {
                snprintf(error, error_size, "Could not render rotating control: %s", SDL_GetError());
                return 0;
            }
            if (!SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0) || !SDL_RenderClear(renderer)) {
                snprintf(error, error_size, "Could not clear rotating control: %s", SDL_GetError());
                return 0;
            }
            VkEmulatorWidget local = *widget;
            local.x = local.y = 0;
            draw_widget(renderer, &local);
            if (!SDL_SetRenderTarget(renderer, NULL)) {
                snprintf(error, error_size, "Could not restore UI renderer: %s", SDL_GetError());
                return 0;
            }
            uint64_t now = SDL_GetTicksNS();
            if (!widget->turn_started_ns) widget->turn_started_ns = now;
            double elapsed = (double)(now - widget->turn_started_ns) / 1000000000.0;
            widget->turn_angle = (float)(fmod(elapsed, widget->turn_period) * 360.0 / widget->turn_period);
            SDL_FRect bounds = {widget->x, widget->y, widget->width, widget->height};
            if (!SDL_RenderTextureRotated(renderer, (SDL_Texture *)widget->turn_texture,
                    NULL, &bounds, widget->turn_angle, NULL, SDL_FLIP_NONE)) {
                snprintf(error, error_size, "Could not draw rotating control: %s", SDL_GetError());
                return 0;
            }
        }
        else
            draw_widget(renderer, widget);
    }
    SDL_RenderPresent(renderer);
    return 1;
}

static void destroy_sdl_resources(VkEmulator *emulator) {
    if (!emulator) return;
    if (emulator->window) SDL_StopTextInput((SDL_Window *)emulator->window);
    for (size_t index = 0; index < emulator->widget_count; index++) {
        if (emulator->widgets[index].turn_texture) {
            SDL_DestroyTexture((SDL_Texture *)emulator->widgets[index].turn_texture);
            emulator->widgets[index].turn_texture = NULL;
        }
    }
    if (emulator->renderer) SDL_DestroyRenderer((SDL_Renderer *)emulator->renderer);
    if (emulator->window) SDL_DestroyWindow((SDL_Window *)emulator->window);
    emulator->renderer = NULL;
    emulator->window = NULL;
}

static int create_sdl_window(VkEmulator *emulator, char *error,
        size_t error_size) {
    if (!video_initialized) {
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
            snprintf(error, error_size, "Could not initialize SDL3: %s",
                    SDL_GetError());
            return 0;
        }
        video_initialized = 1;
    }
    SDL_Window *window = SDL_CreateWindow(emulator->title, emulator->width,
            emulator->height, 0);
    if (!window) {
        snprintf(error, error_size, "Could not create the Vektkove window: %s",
                SDL_GetError());
        return 0;
    }
    SDL_Renderer *renderer = SDL_CreateRenderer(window, NULL);
    if (!renderer) {
        snprintf(error, error_size,
                "Could not create the Vektkove renderer: %s", SDL_GetError());
        SDL_DestroyWindow(window);
        return 0;
    }
    emulator->window = window;
    emulator->renderer = renderer;
    SDL_StartTextInput(window);
    if (!redraw(emulator, error, error_size)) {
        destroy_sdl_resources(emulator);
        return 0;
    }
    return 1;
}

static void remove_active_wait(size_t index, int success, const char *error) {
    std::shared_ptr<VkUiRequest> request = active_ui_waits[index];
    active_ui_waits.erase(active_ui_waits.begin() + (ptrdiff_t)index);
    complete_ui_request(request, success, error);
}

static void process_ui_requests(void) {
    for (;;) {
        std::shared_ptr<VkUiRequest> request;
        {
            std::lock_guard<std::mutex> lock(ui_request_mutex);
            if (pending_ui_requests.empty()) break;
            request = pending_ui_requests.front();
            pending_ui_requests.pop_front();
        }
        if (request->kind == VkUiRequestKind::Wait) {
            char error[512] = {0};
            if (!request->emulator->window &&
                    !create_sdl_window(request->emulator, error, sizeof(error))) {
                complete_ui_request(request, 0, error);
                continue;
            }
            if (!redraw(request->emulator, error, sizeof(error))) {
                complete_ui_request(request, 0, error);
                continue;
            }
            try {
                active_ui_waits.push_back(request);
            } catch (const std::bad_alloc &) {
                complete_ui_request(request, 0,
                        "Could not register the UI event waiter.");
            }
        } else if (request->kind == VkUiRequestKind::ShowMessage) {
            if (!request->emulator->window || !request->message ||
                    !SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION,
                            "Vektkove", request->message,
                            (SDL_Window *)request->emulator->window)) {
                char error[512];
                snprintf(error, sizeof(error), "Could not show UI message: %s",
                        SDL_GetError());
                complete_ui_request(request, 0, error);
            } else {
                complete_ui_request(request, 1, NULL);
            }
        } else {
            destroy_sdl_resources(request->emulator);
            complete_ui_request(request, 1, NULL);
        }
    }
}

static SDL_WindowID event_window_id(const SDL_Event *event) {
    switch (event->type) {
        case SDL_EVENT_WINDOW_EXPOSED:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            return event->window.windowID;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            return event->button.windowID;
        case SDL_EVENT_MOUSE_MOTION:
            return event->motion.windowID;
        case SDL_EVENT_MOUSE_WHEEL:
            return event->wheel.windowID;
        case SDL_EVENT_KEY_DOWN:
            return event->key.windowID;
        case SDL_EVENT_TEXT_INPUT:
            return event->text.windowID;
        default:
            return 0;
    }
}

static size_t active_wait_for_event(const SDL_Event *event) {
    SDL_WindowID window_id = event_window_id(event);
    if (!window_id)
        return active_ui_waits.size() == 1 ? 0 : SIZE_MAX;
    for (size_t index = 0; index < active_ui_waits.size(); index++) {
        SDL_Window *window = (SDL_Window *)active_ui_waits[index]->emulator->window;
        if (window && SDL_GetWindowID(window) == window_id) return index;
    }
    return SIZE_MAX;
}

static void handle_ui_event(const SDL_Event *event) {
    if (event->type == SDL_EVENT_QUIT) {
        while (!active_ui_waits.empty()) {
            *active_ui_waits.back()->event = {};
            active_ui_waits.back()->event->closed = 1;
            remove_active_wait(active_ui_waits.size() - 1, 1, NULL);
        }
        return;
    }
    size_t active_index = active_wait_for_event(event);
    if (active_index == SIZE_MAX) return;
    std::shared_ptr<VkUiRequest> request = active_ui_waits[active_index];
    VkEmulator *emulator = request->emulator;
    VkEmulatorEvent *result = request->event;
    char error[512] = {0};
    int changed = 0;
    if (event->type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
        result->closed = 1;
        remove_active_wait(active_index, 1, NULL);
        return;
    }
    if (event->type == SDL_EVENT_WINDOW_EXPOSED) {
        changed = 1;
    } else if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN &&
            event->button.button == SDL_BUTTON_LEFT) {
        for (size_t index = 0; index < emulator->widget_count; index++) {
            VkEmulatorWidget *widget = &emulator->widgets[index];
            if (widget->kind != VK_EMULATOR_SCENE3D ||
                    !point_in_widget(widget, event->button.x,
                            event->button.y))
                continue;
            emulator->camera_dragging = 1;
            emulator->camera_drag_x = event->button.x;
            emulator->camera_drag_y = event->button.y;
            emulator->camera_drag_yaw = emulator->camera_yaw;
            emulator->camera_drag_pitch = emulator->camera_pitch;
            emulator->camera_drag_moved = 0;
            changed = 1;
            break;
        }
        if (!emulator->camera_dragging) {
            emulator->focused_widget = SIZE_MAX;
            for (size_t index = emulator->widget_count; index > 0; index--) {
                VkEmulatorWidget *widget = &emulator->widgets[index - 1];
                float x = event->button.x, y = event->button.y;
                if (widget->turn_period > 0) {
                    float cx = widget->x + widget->width / 2;
                    float cy = widget->y + widget->height / 2;
                    float radians = -widget->turn_angle *
                            (float)(3.14159265358979323846 / 180.0);
                    float dx = x - cx, dy = y - cy;
                    x = cx + dx * cosf(radians) - dy * sinf(radians);
                    y = cy + dx * sinf(radians) + dy * cosf(radians);
                }
                if (!point_in_widget(widget, x, y)) continue;
                if (widget->kind == VK_EMULATOR_INPUT) {
                    emulator->focused_widget = index - 1;
                    changed = 1;
                } else if (widget->kind == VK_EMULATOR_BUTTON) {
                    result->button_id = widget->id;
                    result->button_index_plus_one = index;
                    remove_active_wait(active_index, 1, NULL);
                    return;
                }
                break;
            }
        }
    } else if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN &&
            event->button.button == SDL_BUTTON_RIGHT &&
            emulator->voxel_step > 0) {
        for (size_t index = 0; index < emulator->widget_count; index++) {
            VkEmulatorWidget *widget = &emulator->widgets[index];
            if (widget->kind == VK_EMULATOR_SCENE3D &&
                    point_in_widget(widget, event->button.x,
                            event->button.y)) {
                if (!edit_voxel_at(emulator, event->button.x,
                        event->button.y, 1)) {
                    snprintf(error, sizeof(error), "Could not place a voxel.");
                    remove_active_wait(active_index, 0, error);
                    return;
                }
                changed = 1;
                break;
            }
        }
    } else if (event->type == SDL_EVENT_MOUSE_BUTTON_UP) {
        if (event->button.button == SDL_BUTTON_LEFT &&
                emulator->camera_dragging && emulator->voxel_step > 0 &&
                !emulator->camera_drag_moved &&
                !edit_voxel_at(emulator, event->button.x,
                        event->button.y, 0)) {
            snprintf(error, sizeof(error), "Could not remove a voxel.");
            remove_active_wait(active_index, 0, error);
            return;
        }
        emulator->camera_dragging = 0;
    } else if (event->type == SDL_EVENT_MOUSE_MOTION &&
            emulator->camera_dragging) {
        float dx = event->motion.x - emulator->camera_drag_x;
        float dy = event->motion.y - emulator->camera_drag_y;
        if (hypotf(dx, dy) > 3) emulator->camera_drag_moved = 1;
        emulator->camera_yaw = emulator->camera_drag_yaw - dx * 0.008f;
        emulator->camera_pitch = fmaxf(-1.45f,
                fminf(1.45f, emulator->camera_drag_pitch + dy * 0.008f));
        changed = 1;
    } else if (event->type == SDL_EVENT_MOUSE_WHEEL) {
        emulator->camera_distance = fmaxf(0.5f, fminf(5000,
                emulator->camera_distance * expf(event->wheel.y * 0.01f)));
        changed = 1;
    } else if (event->type == SDL_EVENT_KEY_DOWN) {
        const char *name = key_name(event->key.key);
        if (name && !event->key.repeat) {
            if (emulator->voxel_step > 0) {
                VkEmulatorVector3 forward = vector3(
                        -sinf(emulator->camera_yaw), 0,
                        -cosf(emulator->camera_yaw));
                VkEmulatorVector3 right = vector3(cosf(emulator->camera_yaw),
                        0, -sinf(emulator->camera_yaw));
                VkEmulatorVector3 movement = vector3(0, 0, 0);
                int camera_move = 1;
                if (!strcmp(name, "w")) movement = forward;
                else if (!strcmp(name, "s")) movement = vector3_scale(forward, -1);
                else if (!strcmp(name, "d")) movement = right;
                else if (!strcmp(name, "a")) movement = vector3_scale(right, -1);
                else if (!strcmp(name, "e") || !strcmp(name, "space"))
                    movement = vector3(0, 1, 0);
                else if (!strcmp(name, "q")) movement = vector3(0, -1, 0);
                else camera_move = 0;
                if (camera_move) {
                    emulator->camera_target_x += movement.x * emulator->voxel_step;
                    emulator->camera_target_y += movement.y * emulator->voxel_step;
                    emulator->camera_target_z += movement.z * emulator->voxel_step;
                    changed = 1;
                }
            }
            for (size_t index = 0; index < emulator->key_move_count; index++) {
                VkEmulatorKeyMove *move = &emulator->key_moves[index];
                if (strcmp(move->key, name)) continue;
                int moved = move->is_3d ?
                        vk_emulator_move_3d(emulator, move->id, move->x,
                                move->y, move->z) :
                        vk_emulator_move_2d(emulator, move->id, move->x,
                                move->y);
                if (!moved) {
                    snprintf(error, sizeof(error),
                            "Could not apply key movement to %s.", move->id);
                    remove_active_wait(active_index, 0, error);
                    return;
                }
                snprintf(result->key, sizeof(result->key), "%s", name);
                changed = 1;
            }
            for (size_t index = 0; index < emulator->key_action_count; index++) {
                VkEmulatorKeyAction *action = &emulator->key_actions[index];
                if (strcmp(action->key, name)) continue;
                if (action->message) result->shortcut_message = action->message;
                else vk_emulator_queue_tone(action->frequency, action->duration);
                snprintf(result->key, sizeof(result->key), "%s", name);
                break;
            }
            if (result->key[0]) {
                remove_active_wait(active_index, 1, NULL);
                return;
            }
        }
        if (emulator->focused_widget < emulator->widget_count &&
                event->key.key == SDLK_BACKSPACE) {
            VkEmulatorWidget *widget =
                    &emulator->widgets[emulator->focused_widget];
            size_t length = strlen(widget->value ? widget->value : "");
            while (length &&
                    ((unsigned char)widget->value[length - 1] & 0xc0) == 0x80)
                length--;
            if (length) {
                widget->value[--length] = '\0';
                changed = 1;
            }
        }
    } else if (event->type == SDL_EVENT_TEXT_INPUT && event->text.text &&
            emulator->focused_widget < emulator->widget_count) {
        VkEmulatorWidget *widget =
                &emulator->widgets[emulator->focused_widget];
        size_t old_length = strlen(widget->value ? widget->value : "");
        size_t added_length = strlen(event->text.text);
        if (old_length > 4096 || added_length > 4096 - old_length) {
            snprintf(error, sizeof(error),
                    "UI input exceeds the 4096-byte limit.");
            remove_active_wait(active_index, 0, error);
            return;
        }
        char *grown = realloc(widget->value, old_length + added_length + 1);
        if (!grown) {
            snprintf(error, sizeof(error),
                    "Out of memory while editing a UI input.");
            remove_active_wait(active_index, 0, error);
            return;
        }
        memcpy(grown + old_length, event->text.text, added_length + 1);
        widget->value = grown;
        changed = 1;
    }
    if (changed && !redraw(emulator, error, sizeof(error)))
        remove_active_wait(active_index, 0, error);
}

void vk_emulator_host_start(void) {
    std::lock_guard<std::mutex> lock(ui_host_state_mutex);
    ui_host_thread = std::this_thread::get_id();
    ui_host_active = 1;
}

void vk_emulator_host_pump(int timeout_ms) {
    if (!on_ui_host_thread()) return;
    process_ui_requests();
    int saw_event = 0;
    if (video_initialized && !active_ui_waits.empty()) {
        SDL_Event event;
        if (SDL_PollEvent(&event)) saw_event = 1;
        else if (timeout_ms > 0)
            saw_event = SDL_WaitEventTimeout(&event, timeout_ms);
        if (saw_event) {
            handle_ui_event(&event);
            while (!active_ui_waits.empty() && SDL_PollEvent(&event))
                handle_ui_event(&event);
        }
    } else if (timeout_ms > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms));
    }
    if (!saw_event) {
        for (size_t index = 0; index < active_ui_waits.size();) {
            std::shared_ptr<VkUiRequest> request = active_ui_waits[index];
            VkEmulator *emulator = request->emulator;
            if (emulator->frames_enabled) {
                request->event->frame_tick = 1;
                request->event->delta_time = frame_delta(emulator);
                remove_active_wait(index, 1, NULL);
            } else {
                char error[512] = {0};
                if (emulator->animated_widgets &&
                        !redraw(emulator, error, sizeof(error))) {
                    remove_active_wait(index, 0, error);
                } else {
                    index++;
                }
            }
        }
    }
    process_ui_requests();
    flush_queued_sounds();
}

void vk_emulator_host_stop(void) {
    if (!on_ui_host_thread()) return;
    vk_emulator_host_pump(0);
    while (!active_ui_waits.empty()) {
        VkEmulator *emulator = active_ui_waits.back()->emulator;
        destroy_sdl_resources(emulator);
        remove_active_wait(active_ui_waits.size() - 1, 0,
                "The SDL UI host stopped before the window was closed.");
    }
    close_audio();
    if (video_initialized) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        video_initialized = 0;
    }
    std::lock_guard<std::mutex> lock(ui_host_state_mutex);
    ui_host_active = 0;
    ui_host_thread = std::thread::id();
}

int vk_emulator_wait(VkEmulator *emulator, VkEmulatorEvent *result,
        char *error, size_t error_size) {
    if (!emulator || !result || !emulator->title || !error || !error_size) {
        if (error && error_size)
            snprintf(error, error_size, "Invalid UI emulator state.");
        return 0;
    }
    memset(result, 0, sizeof(*result));
    std::shared_ptr<VkUiRequest> request =
            create_ui_request(error, error_size);
    if (!request) return 0;
    request->kind = VkUiRequestKind::Wait;
    request->emulator = emulator;
    request->event = result;
    request->error = error;
    request->error_size = error_size;
    return submit_ui_request(request);
}

#else

int vk_emulator_queue_tone(float frequency, float seconds) { (void)frequency; (void)seconds; return 1; }
int vk_emulator_queue_sound(const char *wav_path) { (void)wav_path; return 1; }
void vk_emulator_flush_audio(void) {}
int vk_emulator_set_last_button_message(VkEmulator *emulator, const char *message) { (void)emulator; (void)message; return 0; }
int vk_emulator_set_last_auto_turn(VkEmulator *emulator, float seconds) { (void)emulator; (void)seconds; return 0; }
char *vk_emulator_button_message(const VkEmulator *emulator, size_t index) { (void)emulator; (void)index; return NULL; }
int vk_emulator_show_message(VkEmulator *emulator, const char *message, char *error, size_t error_size) { (void)emulator; (void)message; snprintf(error, error_size, "This build does not include the SDL3 UI emulator."); return 0; }
int vk_emulator_set_key_shortcut(VkEmulator *emulator, const char *key, const char *message) { (void)emulator; (void)key; (void)message; return 0; }
int vk_emulator_set_key_note(VkEmulator *emulator, const char *key, int note, float duration) { (void)emulator; (void)key; (void)note; (void)duration; return 0; }
int vk_emulator_available(void) { return 0; }
void vk_emulator_host_start(void) {}
void vk_emulator_host_pump(int timeout_ms) { (void)timeout_ms; }
void vk_emulator_host_stop(void) {}
void vk_emulator_init(VkEmulator *emulator) {
    if (emulator) memset(emulator, 0, sizeof(*emulator));
}
void vk_emulator_destroy(VkEmulator *emulator) { (void)emulator; }
int vk_emulator_set_window(VkEmulator *emulator, const char *title, int width, int height) {
    (void)emulator; (void)title; (void)width; (void)height; return 0;
}
int vk_emulator_add_widget(VkEmulator *emulator, VkEmulatorKind kind, const char *text,
        float x, float y, float width, float height, const char *color) {
    (void)emulator; (void)kind; (void)text; (void)x; (void)y; (void)width; (void)height; (void)color;
    return 0;
}
int vk_emulator_set_last_id(VkEmulator *emulator, const char *id) { (void)emulator; (void)id; return 0; }
int vk_emulator_bind(VkEmulator *emulator, const char *id, const char *variable) { (void)emulator; (void)id; (void)variable; return 0; }
int vk_emulator_set_callback(VkEmulator *emulator, const char *id, const char *label) { (void)emulator; (void)id; (void)label; return 0; }
int vk_emulator_set_value(VkEmulator *emulator, const char *id, const char *value) { (void)emulator; (void)id; (void)value; return 0; }
int vk_emulator_set_2d_physics(VkEmulator *emulator, const char *id, float mass, float restitution) { (void)emulator; (void)id; (void)mass; (void)restitution; return 0; }
int vk_emulator_set_2d_gravity(VkEmulator *emulator, float x, float y) { (void)emulator; (void)x; (void)y; return 0; }
int vk_emulator_set_2d_velocity(VkEmulator *emulator, const char *id, float x, float y) { (void)emulator; (void)id; (void)x; (void)y; return 0; }
int vk_emulator_add_2d_keymove(VkEmulator *emulator, const char *id, const char *key, float x, float y) { (void)emulator; (void)id; (void)key; (void)x; (void)y; return 0; }
int vk_emulator_add_3d_primitive(VkEmulator *emulator, const char *id, VkEmulator3DPrimitive primitive, float x, float y, float z, float a, float b, float c, const char *color) { (void)emulator; (void)id; (void)primitive; (void)x; (void)y; (void)z; (void)a; (void)b; (void)c; (void)color; return 0; }
int vk_emulator_add_3d_voxel(VkEmulator *emulator, float x, float y, float z, const char *color) { (void)emulator; (void)x; (void)y; (void)z; (void)color; return 0; }
int vk_emulator_set_3d_voxel_controls(VkEmulator *emulator, float step, const char *color) { (void)emulator; (void)step; (void)color; return 0; }
int vk_emulator_add_3d_mesh(VkEmulator *emulator, const char *path, float x, float y, float z, float scale, const char *color, char *error, size_t error_size) { (void)emulator; (void)path; (void)x; (void)y; (void)z; (void)scale; (void)color; (void)error; (void)error_size; return 0; }
int vk_emulator_set_last_3d_id(VkEmulator *emulator, const char *id) { (void)emulator; (void)id; return 0; }
int vk_emulator_set_3d_camera(VkEmulator *emulator, float x, float y, float z) { (void)emulator; (void)x; (void)y; (void)z; return 0; }
int vk_emulator_add_3d_light(VkEmulator *emulator, float x, float y, float z, float intensity) { (void)emulator; (void)x; (void)y; (void)z; (void)intensity; return 0; }
int vk_emulator_add_3d_keymove(VkEmulator *emulator, const char *id, const char *key, float x, float y, float z) { (void)emulator; (void)id; (void)key; (void)x; (void)y; (void)z; return 0; }
int vk_emulator_set_3d_spin(VkEmulator *emulator, const char *id, float period) { (void)emulator; (void)id; (void)period; return 0; }
int vk_emulator_set_3d_physics(VkEmulator *emulator, const char *id, float mass, float restitution) { (void)emulator; (void)id; (void)mass; (void)restitution; return 0; }
int vk_emulator_set_3d_gravity(VkEmulator *emulator, float x, float y, float z) { (void)emulator; (void)x; (void)y; (void)z; return 0; }
int vk_emulator_set_3d_velocity(VkEmulator *emulator, const char *id, float x, float y, float z) { (void)emulator; (void)id; (void)x; (void)y; (void)z; return 0; }
int vk_emulator_set_3d_follow(VkEmulator *emulator, const char *id, const char *target, float speed) { (void)emulator; (void)id; (void)target; (void)speed; return 0; }
int vk_emulator_set_3d_animation(VkEmulator *emulator, const char *id, float x, float y, float z, float duration) { (void)emulator; (void)id; (void)x; (void)y; (void)z; (void)duration; return 0; }
int vk_emulator_remove_3d(VkEmulator *emulator, const char *id) { (void)emulator; (void)id; return 0; }
int vk_emulator_step_3d(VkEmulator *emulator, double delta_time, VkEmulatorCollision *collision) { (void)emulator; (void)delta_time; (void)collision; return 0; }
int vk_emulator_move_3d(VkEmulator *emulator, const char *id, float x, float y, float z) { (void)emulator; (void)id; (void)x; (void)y; (void)z; return 0; }
int vk_emulator_apply_3d_force(VkEmulator *emulator, const char *id, float x, float y, float z, double delta_time) { (void)emulator; (void)id; (void)x; (void)y; (void)z; (void)delta_time; return 0; }
int vk_emulator_move_2d(VkEmulator *emulator, const char *id, float x, float y) { (void)emulator; (void)id; (void)x; (void)y; return 0; }
int vk_emulator_apply_2d_force(VkEmulator *emulator, const char *id, float x, float y, double delta_time) { (void)emulator; (void)id; (void)x; (void)y; (void)delta_time; return 0; }
int vk_emulator_step_2d(VkEmulator *emulator, double delta_time, VkEmulatorCollision *collision) { (void)emulator; (void)delta_time; (void)collision; return 0; }
void vk_emulator_enable_frames(VkEmulator *emulator) { (void)emulator; }
int vk_emulator_wait(VkEmulator *emulator, VkEmulatorEvent *event, char *error, size_t error_size) {
    (void)emulator; (void)event;
    snprintf(error, error_size, "This build does not include the SDL3 UI emulator.");
    return 0;
}

#endif
