// def device/_createwindow(R []char/utf32 #title, R int64 #width, R int64 #height) -> (W /device/)
#include "kvlang_runtime.h"
#include "events.h"

static int rwkernel_device_createwindow(HostCall *call) {
    int64_t width, height;
    HostWindow *window = call->window;
    if (window->handle) return -EALREADY;
    if (!valid_c_strings(call, 1) || !slot_integer(call->inputs[1].value, &width) ||
        !slot_integer(call->inputs[2].value, &height)) return -EINVAL;
    if (width < 1 || height < 1 || width > INT_MAX || height > INT_MAX) return -ERANGE;
    KVLangSlice path = call->outputs[0].binding.path;
    kvspace_anchor_t root;
    int status = kvspaceAnchorOf(call->space, path.data, path.length, NULL, KVSPACE_KEY_BINARY, &root);
    if (!status) status = device_directory(call, &root, "keyboard", &window->keyboard);
    if (!status) status = device_directory(call, &root, "mouse", &window->mouse);
    if (!status) status = device_directory(call, &root, "window", &window->display);
    if (status) return status;
    SDL_SetMainReady();
    if (SDL_InitSubSystem(SDL_INIT_VIDEO)) goto unavailable;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#ifdef __APPLE__
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#else
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
#endif
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 1);
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, 4);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    window->handle = SDL_CreateWindow(call->inputs[0].text, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                      width, height, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
    if (!window->handle) goto unavailable;
    SDL_StopTextInput();
    window->context = SDL_GL_CreateContext(window->handle);
    if (!window->context) goto unavailable;
    SDL_GL_SetSwapInterval(1);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    if (!renderer) return -EIO;
    status = store_text(call->space, string_member(&window->display, "renderer"), renderer, strlen(renderer));
    if (status) return status;
    return window_events(call, true);
unavailable:
    fprintf(stderr, "device/_createwindow: %s\n", SDL_GetError());
    if (!window->handle) SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return -ENODEV;
}
