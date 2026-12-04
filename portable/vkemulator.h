#ifndef VKEMULATOR_H
#define VKEMULATOR_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>

typedef enum {
    VK_EMULATOR_LABEL,
    VK_EMULATOR_BUTTON,
    VK_EMULATOR_INPUT,
    VK_EMULATOR_RECT,
    VK_EMULATOR_CIRCLE,
    VK_EMULATOR_SCENE2D,
    VK_EMULATOR_SCENE3D
} VkEmulatorKind;

typedef enum {
    VK_EMULATOR_3D_BOX,
    VK_EMULATOR_3D_SPHERE,
    VK_EMULATOR_3D_CYLINDER,
    VK_EMULATOR_3D_CONE,
    VK_EMULATOR_3D_TORUS,
    VK_EMULATOR_3D_PLANE,
    VK_EMULATOR_3D_MESH
} VkEmulator3DPrimitive;

typedef struct {
    VkEmulatorKind kind;
    char *id;
    char *text;
    char *value;
    char *binding;
    char *callback;
    char *message;
    float x, y, width, height;
    float velocity_x, velocity_y;
    float mass, restitution;
    float turn_period, turn_angle;
    uint64_t turn_started_ns;
    void *turn_texture;
    unsigned char red, green, blue;
} VkEmulatorWidget;

typedef struct {
    char *id;
    char *key;
    float x, y, z;
    int is_3d;
} VkEmulatorKeyMove;

typedef struct {
    char *key;
    char *message;
    float frequency, duration;
} VkEmulatorKeyAction;

typedef struct {
    char *title;
    int width, height;
    VkEmulatorWidget *widgets;
    size_t widget_count, widget_capacity, last_widget;
    size_t focused_widget;
    float gravity_x, gravity_y;
    int frames_enabled;
    int animated_widgets;
    uint64_t last_frame_ns;
    unsigned char *previous_contacts;
    size_t previous_contact_size, previous_widget_count;
    VkEmulatorKeyMove *key_moves;
    size_t key_move_count, key_move_capacity;
    VkEmulatorKeyAction *key_actions;
    size_t key_action_count, key_action_capacity;
    void *objects_3d;
    size_t object_3d_count, object_3d_capacity, last_3d_object;
    void *lights_3d;
    size_t light_3d_count, light_3d_capacity;
    unsigned char *previous_contacts_3d;
    size_t previous_contact_3d_size, previous_3d_count;
    float gravity_3d_x, gravity_3d_y, gravity_3d_z;
    float camera_yaw, camera_pitch, camera_distance;
    float camera_target_x, camera_target_y, camera_target_z;
    float camera_drag_x, camera_drag_y, camera_drag_yaw, camera_drag_pitch;
    int camera_dragging, camera_drag_moved;
    float voxel_step;
    unsigned char voxel_red, voxel_green, voxel_blue;
    int last_created_3d_object;
    void *window, *renderer;
} VkEmulator;

typedef struct {
    const char *button_id;
    size_t button_index_plus_one;
    const char *shortcut_message;
    int closed;
    int frame_tick;
    double delta_time;
    char key[17];
} VkEmulatorEvent;

typedef struct {
    int collision;
    size_t collision_count;
    const char *collision_a;
    const char *collision_b;
    int collision_entered;
    int collision_exited;
} VkEmulatorCollision;

void vk_emulator_init(VkEmulator *emulator);
void vk_emulator_host_start(void);
void vk_emulator_host_pump(int timeout_ms);
void vk_emulator_host_stop(void);
/* Queue audio for playback once the emulator window opens. */
int vk_emulator_queue_tone(float frequency, float seconds);
int vk_emulator_queue_sound(const char *wav_path);
void vk_emulator_flush_audio(void);
int vk_emulator_available(void);
void vk_emulator_destroy(VkEmulator *emulator);
int vk_emulator_set_window(VkEmulator *emulator, const char *title, int width, int height);
int vk_emulator_add_widget(VkEmulator *emulator, VkEmulatorKind kind, const char *text,
        float x, float y, float width, float height, const char *color);
int vk_emulator_set_last_id(VkEmulator *emulator, const char *id);
int vk_emulator_bind(VkEmulator *emulator, const char *id, const char *variable);
int vk_emulator_set_callback(VkEmulator *emulator, const char *id, const char *label);
int vk_emulator_set_last_button_message(VkEmulator *emulator, const char *message);
int vk_emulator_set_last_auto_turn(VkEmulator *emulator, float seconds);
char *vk_emulator_button_message(const VkEmulator *emulator, size_t index);
int vk_emulator_show_message(VkEmulator *emulator, const char *message,
        char *error, size_t error_size);
int vk_emulator_set_key_shortcut(VkEmulator *emulator, const char *key, const char *message);
int vk_emulator_set_key_note(VkEmulator *emulator, const char *key, int note, float duration);
int vk_emulator_set_value(VkEmulator *emulator, const char *id, const char *value);
int vk_emulator_set_2d_physics(VkEmulator *emulator, const char *id,
        float mass, float restitution);
int vk_emulator_set_2d_gravity(VkEmulator *emulator, float x, float y);
int vk_emulator_set_2d_velocity(VkEmulator *emulator, const char *id,
        float x, float y);
int vk_emulator_add_2d_keymove(VkEmulator *emulator, const char *id,
        const char *key, float x, float y);
int vk_emulator_add_3d_primitive(VkEmulator *emulator, const char *id,
        VkEmulator3DPrimitive primitive, float x, float y, float z,
        float a, float b, float c, const char *color);
int vk_emulator_add_3d_voxel(VkEmulator *emulator, float x, float y, float z,
        const char *color);
int vk_emulator_set_3d_voxel_controls(VkEmulator *emulator, float step,
        const char *color);
int vk_emulator_add_3d_mesh(VkEmulator *emulator, const char *path,
        float x, float y, float z, float scale, const char *color,
        char *error, size_t error_size);
int vk_emulator_set_last_3d_id(VkEmulator *emulator, const char *id);
int vk_emulator_set_3d_camera(VkEmulator *emulator, float x, float y, float z);
int vk_emulator_add_3d_light(VkEmulator *emulator,
        float x, float y, float z, float intensity);
int vk_emulator_add_3d_keymove(VkEmulator *emulator, const char *id,
        const char *key, float x, float y, float z);
int vk_emulator_set_3d_spin(VkEmulator *emulator, const char *id,
        float period);
int vk_emulator_set_3d_physics(VkEmulator *emulator, const char *id,
        float mass, float restitution);
int vk_emulator_set_3d_gravity(VkEmulator *emulator,
        float x, float y, float z);
int vk_emulator_set_3d_velocity(VkEmulator *emulator, const char *id,
        float x, float y, float z);
int vk_emulator_set_3d_follow(VkEmulator *emulator, const char *id,
        const char *target, float speed);
int vk_emulator_set_3d_animation(VkEmulator *emulator, const char *id,
        float x, float y, float z, float duration);
int vk_emulator_remove_3d(VkEmulator *emulator, const char *id);
int vk_emulator_step_3d(VkEmulator *emulator, double delta_time,
        VkEmulatorCollision *collision);
int vk_emulator_move_3d(VkEmulator *emulator, const char *id,
        float x, float y, float z);
int vk_emulator_apply_3d_force(VkEmulator *emulator, const char *id,
        float x, float y, float z, double delta_time);
int vk_emulator_move_2d(VkEmulator *emulator, const char *id, float x, float y);
int vk_emulator_apply_2d_force(VkEmulator *emulator, const char *id,
        float x, float y, double delta_time);
int vk_emulator_step_2d(VkEmulator *emulator, double delta_time,
        VkEmulatorCollision *collision);
void vk_emulator_enable_frames(VkEmulator *emulator);
int vk_emulator_wait(VkEmulator *emulator, VkEmulatorEvent *event,
        char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
