#pragma once

#include "device.h"

enum { X, Y, MOVEMENT_X, MOVEMENT_Y, WHEEL_X, WHEEL_Y, MOUSE_AXES };
static const char *const mouse_fields[] = {"x", "y", "movementx", "movementy", "wheelx", "wheely"};

typedef struct {
    uint8_t keys[BUTTON_STATES * SDL_NUM_SCANCODES];
    uint8_t buttons[BUTTON_STATES * MOUSE_BUTTON_COUNT];
    double axes[MOUSE_AXES];
    uint8_t open, focused;
    int64_t width, height;
    double seconds;
} InputFrame;

static void device_transition(uint8_t *states, unsigned count, unsigned index, uint8_t down) {
    if (states[index] == down) return;
    states[index] = down;
    states[(down ? PRESSED : RELEASED) * count + index] = 1;
}

static void window_event(InputFrame *frame, const SDL_Event *event) {
    if (event->type == SDL_QUIT) frame->open = 0;
    if (event->type == SDL_WINDOWEVENT) {
        switch (event->window.event) {
        case SDL_WINDOWEVENT_CLOSE: frame->open = 0; break;
        case SDL_WINDOWEVENT_FOCUS_GAINED: frame->focused = 1; break;
        case SDL_WINDOWEVENT_FOCUS_LOST:
            frame->focused = 0;
            for (unsigned i = 0; i < SDL_NUM_SCANCODES; ++i)
                device_transition(frame->keys, SDL_NUM_SCANCODES, i, 0);
            for (unsigned i = 0; i < MOUSE_BUTTON_COUNT; ++i)
                device_transition(frame->buttons, MOUSE_BUTTON_COUNT, i, 0);
            break;
        }
    }
    if (!frame->focused) return;
    switch (event->type) {
    case SDL_KEYDOWN:
    case SDL_KEYUP:
        if (!event->key.repeat && event->key.keysym.scancode > SDL_SCANCODE_UNKNOWN &&
            event->key.keysym.scancode < SDL_NUM_SCANCODES)
            device_transition(frame->keys, SDL_NUM_SCANCODES, event->key.keysym.scancode, event->type == SDL_KEYDOWN);
        break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        if (event->button.button >= 1 && event->button.button <= MOUSE_BUTTON_COUNT)
            device_transition(frame->buttons, MOUSE_BUTTON_COUNT, event->button.button - 1,
                              event->type == SDL_MOUSEBUTTONDOWN);
        frame->axes[X] = event->button.x;
        frame->axes[Y] = event->button.y;
        break;
    case SDL_MOUSEMOTION:
        frame->axes[X] = event->motion.x;
        frame->axes[Y] = event->motion.y;
        frame->axes[MOVEMENT_X] += event->motion.xrel;
        frame->axes[MOVEMENT_Y] += event->motion.yrel;
        break;
    case SDL_MOUSEWHEEL: {
        int direction = event->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1;
        frame->axes[WHEEL_X] += direction * event->wheel.preciseX;
        frame->axes[WHEEL_Y] += direction * event->wheel.preciseY;
        break;
    }
    }
}

static int window_publish(void *space, const HostWindow *window, const InputFrame *frame, HostCall *poll) {
    int status;
    for (unsigned i = 0; i < BUTTON_STATES; ++i) {
        status = device_store(space, &window->keyboard, button_fields[i], frame->keys + i * SDL_NUM_SCANCODES, SDL_NUM_SCANCODES, "[512]bool");
        if (!status) status = device_store(space, &window->mouse, button_fields[i], frame->buttons + i * MOUSE_BUTTON_COUNT, MOUSE_BUTTON_COUNT, "[5]bool");
        if (status) return status;
    }
    for (unsigned i = 0; i < MOUSE_AXES; ++i) {
        status = device_store(space, &window->mouse, mouse_fields[i], &frame->axes[i], sizeof(double), "float64");
        if (status) return status;
    }
    const char *fields[] = {"open", "focused", "width", "height", "seconds"};
    const char *types[] = {"bool", "bool", "int64", "int64", "float64"};
    const void *values[] = {&frame->open, &frame->focused, &frame->width, &frame->height, &frame->seconds};
    for (unsigned i = 0; i < 5; ++i) {
        size_t length = i < 2 ? 1 : 8;
        status = device_store(space, &window->display, fields[i], values[i], length, types[i]);
        if (!status && poll) status = put_result(poll, i + 1, types[i], values[i], length);
        if (status) return status;
    }
    return 0;
}

static int window_finish(HostWindow *window, void *space) {
    if (!window->handle) return 0;
    int status = window_publish(space, window, &(InputFrame){0}, NULL);
    free(window->meshes);
    if (window->context) SDL_GL_DeleteContext(window->context);
    SDL_DestroyWindow(window->handle);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    *window = (HostWindow){.identifier = window->identifier};
    return status;
}

static int window_events(HostCall *call, bool initial) {
    HostWindow *window = call->window;
    if (!window->handle) return -ENODEV;
    InputFrame frame = {.open = 1, .focused = !!(SDL_GetWindowFlags(window->handle) & SDL_WINDOW_INPUT_FOCUS)};
    int status;
    if (!initial) {
        status = device_load(call, &window->keyboard, "down", frame.keys, SDL_NUM_SCANCODES, "[512]bool");
        if (!status) status = device_load(call, &window->mouse, "down", frame.buttons, MOUSE_BUTTON_COUNT, "[5]bool");
        if (!status) status = device_load(call, &window->mouse, "x", &frame.axes[X], sizeof(double), "float64");
        if (!status) status = device_load(call, &window->mouse, "y", &frame.axes[Y], sizeof(double), "float64");
        if (status) return status;
        SDL_Event event;
        while (SDL_PollEvent(&event)) window_event(&frame, &event);
    }
    int width, height;
    SDL_GetWindowSize(window->handle, &width, &height);
    frame.width = width;
    frame.height = height;
    SDL_GL_GetDrawableSize(window->handle, &width, &height);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    window->pass = BEGIN_FRAME;
    glViewport(0, 0, width, height);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    uint64_t now = SDL_GetPerformanceCounter();
    frame.seconds = window->previous ? (double)(now - window->previous) / SDL_GetPerformanceFrequency() : 0.0;
    window->previous = now;
    return window_publish(call->space, window, &frame, initial ? NULL : call);
}
