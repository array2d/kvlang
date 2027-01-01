#pragma once

#ifdef __APPLE__
#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>

typedef CGLContextObj GraphicsContext;

static int graphics_open(GraphicsContext *context) {
    CGLPixelFormatAttribute attributes[] = {
        kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_GL4_Core, kCGLPFAAllowOfflineRenderers, 0
    };
    CGLPixelFormatObj format;
    GLint count;
    if (CGLChoosePixelFormat(attributes, &format, &count) || !format) return -ENODEV;
    CGLError error = CGLCreateContext(format, NULL, context);
    CGLReleasePixelFormat(format);
    if (error) return -ENODEV;
    if (!CGLSetCurrentContext(*context)) return 0;
    CGLReleaseContext(*context);
    return -EIO;
}

static void graphics_close(GraphicsContext context) {
    CGLSetCurrentContext(NULL);
    CGLReleaseContext(context);
}
#else
#define GL_GLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/glcorearb.h>

typedef struct {
    EGLDisplay display;
    EGLContext context;
} GraphicsContext;

static void graphics_close(GraphicsContext graphics) {
    eglMakeCurrent(graphics.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (graphics.context) eglDestroyContext(graphics.display, graphics.context);
    eglTerminate(graphics.display);
}

static EGLDisplay graphics_display(void) {
    if (getenv("EGL_PLATFORM")) return eglGetDisplay(EGL_DEFAULT_DISPLAY);
    PFNEGLQUERYDEVICESEXTPROC query = (PFNEGLQUERYDEVICESEXTPROC)eglGetProcAddress("eglQueryDevicesEXT");
    EGLDeviceEXT device;
    EGLint count;
    if (!query || !query(1, &device, &count) || !count) return EGL_NO_DISPLAY;
    return eglGetPlatformDisplay(EGL_PLATFORM_DEVICE_EXT, device, NULL);
}

static int graphics_open(GraphicsContext *graphics) {
    EGLDisplay display = graphics_display();
    if (!display || !eglInitialize(display, NULL, NULL)) return -ENODEV;
    const EGLint format[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE};
    const EGLint profile[] = {
        EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3,
        EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE
    };
    EGLConfig config;
    EGLint count;
    *graphics = (GraphicsContext){.display = display};
    if (eglBindAPI(EGL_OPENGL_API) && eglChooseConfig(display, format, &config, 1, &count) && count) {
        graphics->context = eglCreateContext(display, config, EGL_NO_CONTEXT, profile);
        if (graphics->context && eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, graphics->context)) return 0;
    }
    graphics_close(*graphics);
    return -ENODEV;
}
#endif
