#pragma once

#define SDL_MAIN_HANDLED
#include <SDL.h>

enum { ACTIVE_WINDOW = -4101, MOUSE_BUTTON_COUNT = 5 };

enum { DOWN, PRESSED, RELEASED, BUTTON_STATES };
static const char *const button_fields[BUTTON_STATES] = {"down", "pressed", "released"};

typedef struct {
    GLuint program;
    GLint transform, model, parameters, light;
} WindowMaterial;

typedef struct {
    GLuint array, texture;
    WindowMaterial color, depth;
    GLsizei vertices, frames;
} WindowMesh;

typedef struct HostWindow {
    uint64_t identifier;
    SDL_Window *handle;
    SDL_GLContext context;
    kvspace_anchor_t keyboard, mouse, display;
    uint64_t previous;
    WindowMesh *meshes;
    size_t mesh_count;
    int width, height;
    GLuint framebuffer, color_samples, depth_samples;
    GLuint depth_texture, depth_framebuffer;
    enum { BEGIN_FRAME, DRAW_DEPTH, DRAW_COLOR, DRAW_SHADED } pass;
    float light[16];
} HostWindow;

static void window_target(HostWindow *window) {
    glDisable(GL_POLYGON_OFFSET_FILL);
    glBindFramebuffer(GL_FRAMEBUFFER, window->framebuffer);
    glViewport(0, 0, window->width, window->height);
}

static int window_resize(HostWindow *window) {
    int width, height;
    SDL_GL_GetDrawableSize(window->handle, &width, &height);
    if (width == window->width && height == window->height) return 0;
    window->width = width;
    window->height = height;
    if (!window->framebuffer) {
        glGenFramebuffers(1, &window->framebuffer);
        glGenRenderbuffers(1, &window->color_samples);
        glGenRenderbuffers(1, &window->depth_samples);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, window->framebuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, window->color_samples);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, width, height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, window->color_samples);
    glBindRenderbuffer(GL_RENDERBUFFER, window->depth_samples);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_DEPTH_COMPONENT24, width, height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, window->depth_samples);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE ? 0 : -EIO;
}

static int device_directory(HostCall *call, const kvspace_anchor_t *root, const char *name, kvspace_anchor_t *anchor) {
    char path[80];
    int length = snprintf(path, sizeof path, "%s/@uint64:%" PRIu64 "/", name, call->window->identifier);
    int status = kvspaceMakeIndex(call->space, path, length, root, KVSPACE_TEXT_STRICT);
    if (status) return status;
    return kvspaceAnchorOf(call->space, path, length, root, KVSPACE_TEXT_STRICT, anchor);
}

static int device_store(void *space, const kvspace_anchor_t *anchor, const char *name,
                        const void *data, size_t length, const char *type) {
    return store_member(space, string_member(anchor, name), data, length, type);
}

static int device_load(HostCall *call, const kvspace_anchor_t *anchor, const char *name,
                       void *data, size_t length, const char *type) {
    KVLangSlot value;
    int status = read_group_member(call->space, string_member(anchor, name), &value);
    if (status) return status;
    if (!slot_is(value.type, type) || value.body.length != length) return -EBADMSG;
    memcpy(data, value.body.data, length);
    return 0;
}

static int device_button(HostCall *call, const kvspace_anchor_t *anchor, unsigned index, unsigned count) {
    if (!call->window->handle) return -ENODEV;
    if (index >= count) return -EINVAL;
    for (unsigned i = 0; i < BUTTON_STATES; ++i) {
        if (!call->outputs[i].binding.path.length) continue;
        KVLangSlot value;
        int status = read_group_member(call->space, string_member(anchor, button_fields[i]), &value);
        if (status) return status;
        if (value.body.length != count) return -EBADMSG;
        status = put_result(call, i, "bool", value.body.data + index, 1);
        if (status) return status;
    }
    return 0;
}
