// def opengl/_drawtriangles(R int64 #width, R int64 #height, R [+]float32 #vertices, R [4,4]float32 #transform, R []uint8 #vertexshader, R []uint8 #fragmentshader) -> (W [+]uint8 #color, optional W [+]float32 #depth, optional W []char/utf32 #renderer)
#include "kvlang_runtime.h"
#include "context.h"

static int graphics_shader(GLuint program, GLenum stage, KVLangSlice source) {
    if (!source.length || source.length > INT_MAX || memchr(source.data, 0, source.length)) return -EINVAL;
    GLuint shader = glCreateShader(stage);
    if (!shader) return -EIO;
    const GLchar *text = (const GLchar *)source.data;
    GLint size = source.length;
    glShaderSource(shader, 1, &text, &size);
    glCompileShader(shader);
    GLint compiled;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        GLchar log[2048];
        glGetShaderInfoLog(shader, sizeof log, NULL, log);
        fprintf(stderr, "opengl/_drawtriangles [%s shader] %s\n", stage == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
        return -EINVAL;
    }
    glAttachShader(program, shader);
    glDeleteShader(shader);
    return 0;
}

static int graphics_attributes(GLuint program, int attributes) {
    GLint active, length;
    glGetProgramiv(program, GL_ACTIVE_ATTRIBUTES, &active);
    glGetProgramiv(program, GL_ACTIVE_ATTRIBUTE_MAX_LENGTH, &length);
    if (!active) return 0;
    GLchar *name = malloc(length);
    if (!name) return -ENOMEM;
    int status = 0;
    for (GLint index = 0; index < active; ++index) {
        GLenum type;
        GLint count;
        glGetActiveAttrib(program, index, length, NULL, &count, &type, name);
        GLint location = glGetAttribLocation(program, name);
        if (type != GL_FLOAT_VEC3 || location < 0 || location + count > attributes) {
            fprintf(stderr, "opengl/_drawtriangles [vertex input] %s at location %d cannot bind to %d vec3 attributes\n",
                    name, location, attributes);
            status = -EINVAL;
            break;
        }
    }
    free(name);
    return status;
}

static int graphics_program(HostCall *call, int attributes) {
    GLuint program = glCreateProgram();
    if (!program) return -EIO;
    int status = graphics_shader(program, GL_VERTEX_SHADER, call->inputs[4].value.body);
    if (!status) status = graphics_shader(program, GL_FRAGMENT_SHADER, call->inputs[5].value.body);
    if (status) return status;
    glLinkProgram(program);
    GLint linked;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        GLchar log[2048];
        glGetProgramInfoLog(program, sizeof log, NULL, log);
        fprintf(stderr, "opengl/_drawtriangles [link] %s\n", log);
        return -EINVAL;
    }
    status = graphics_attributes(program, attributes);
    if (status) return status;
    GLint uniforms, elements = 0;
    GLenum type = GL_NONE;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &uniforms);
    if (uniforms == 1) glGetActiveUniform(program, 0, 0, NULL, &elements, &type, NULL);
    GLint location = glGetUniformLocation(program, "transform");
    if (type != GL_FLOAT_MAT4 || elements != 1 || location == -1) {
        fputs("opengl/_drawtriangles accepts only uniform mat4 transform\n", stderr);
        return -EINVAL;
    }
    glUseProgram(program);
    glUniformMatrix4fv(location, 1, GL_TRUE, (const GLfloat *)call->inputs[3].value.body.data);
    return glGetError() == GL_NO_ERROR ? 0 : -EINVAL;
}

static void graphics_attachment(GLenum attachment, GLenum format, GLsizei width, GLsizei height) {
    GLuint buffer;
    glGenRenderbuffers(1, &buffer);
    glBindRenderbuffer(GL_RENDERBUFFER, buffer);
    glRenderbufferStorage(GL_RENDERBUFFER, format, width, height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, attachment, GL_RENDERBUFFER, buffer);
}

static int graphics_readback(HostCall *call, unsigned index, int width, int height) {
    HostOperand *target = &call->outputs[index];
    if (!target->binding.path.length) return 0;
    char type[64];
    int length = snprintf(type, sizeof type, index ? "[%d,%d]float32" : "[%d,%d,4]uint8", height, width);
    if (target->value.type.length && !slot_type_matches(target->value.type, (KVLangSlice){(const uint8_t *)type, length}))
        return -EINVAL;
    KVLangSlice path = target->binding.path;
    uint8_t *data;
    size_t stride = (size_t)width * 4;
    int status = slot_destination(call->space, path.data, path.length, NULL, KVSPACE_KEY_BINARY, type, stride * height, &data);
    if (status) return status;
    glReadPixels(0, 0, width, height, index ? GL_DEPTH_COMPONENT : GL_RGBA, index ? GL_FLOAT : GL_UNSIGNED_BYTE, data);
    if (glGetError() != GL_NO_ERROR) return -EIO;
    uint8_t *row = malloc(stride);
    if (!row) return -ENOMEM;
    for (int y = 0; y < height / 2; ++y) {
        uint8_t *top = data + y * stride;
        uint8_t *bottom = data + (height - 1 - y) * stride;
        memcpy(row, top, stride);
        memcpy(top, bottom, stride);
        memcpy(bottom, row, stride);
    }
    free(row);
    return 0;
}

static int graphics_draw(HostCall *call, int width, int height, int count, int attributes) {
    GLint maximum, locations;
    glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &maximum);
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &locations);
    if (width > maximum || height > maximum || attributes > locations) return -ERANGE;
    int status = graphics_program(call, attributes);
    if (status) return status;
    GLuint framebuffer, array, buffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    graphics_attachment(GL_COLOR_ATTACHMENT0, GL_RGBA8, width, height);
    graphics_attachment(GL_DEPTH_ATTACHMENT, GL_DEPTH_COMPONENT32F, width, height);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return -EIO;
    glGenVertexArrays(1, &array);
    glBindVertexArray(array);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    KVLangSlice vertices = call->inputs[2].value.body;
    glBufferData(GL_ARRAY_BUFFER, vertices.length, vertices.data, GL_STATIC_DRAW);
    for (int attribute = 0; attribute < attributes; ++attribute) {
        glEnableVertexAttribArray(attribute);
        glVertexAttribPointer(attribute, 3, GL_FLOAT, GL_FALSE, attributes * 3 * sizeof(float),
                              (const void *)(attribute * 3 * sizeof(float)));
    }
    glViewport(0, 0, width, height);
    glDisable(GL_DITHER);
    glEnable(GL_DEPTH_TEST);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, count);
    if (glGetError() != GL_NO_ERROR) return -EIO;
    status = graphics_readback(call, 0, width, height);
    if (!status) status = graphics_readback(call, 1, width, height);
    if (!status && call->outputs[2].binding.path.length) {
        const char *renderer = (const char *)glGetString(GL_RENDERER);
        status = put_text_at(call, 2, renderer, strlen(renderer));
    }
    return status;
}

static int rwkernel_opengl_drawtriangles(HostCall *call) {
    int64_t width, height, axes[KVLANG_XVALUE_COMPACT_MAX_AXES];
    if (!slot_integer(call->inputs[0].value, &width) || !slot_integer(call->inputs[1].value, &height)) return -EINVAL;
    if (width < 1 || height < 1 || width > UINT32_MAX / 4 / height) return -ERANGE;
    NdarrayShape shape;
    int status = ndarray_inspect(call->inputs[2].value, axes, &shape);
    if (status) return status;
    if (shape.rank != 2 || !shape.elements || axes[0] % 3 || axes[1] % 3) {
        fputs("opengl/_drawtriangles requires [3N,3K]float32 vertices, N and K positive\n", stderr);
        return -EINVAL;
    }
    if (call->inputs[3].value.body.length != 16 * sizeof(float)) return -EINVAL;
    GraphicsContext graphics;
    status = graphics_open(&graphics);
    if (status) return status;
    status = graphics_draw(call, width, height, axes[0], axes[1] / 3);
    graphics_close(graphics);
    return status;
}
