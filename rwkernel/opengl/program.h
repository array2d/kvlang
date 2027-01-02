#pragma once

#include "context.h"

static int graphics_values(KVLangSlice body, float *values, unsigned count) {
    if (body.length == count * sizeof(float)) {
        memcpy(values, body.data, body.length);
        return 0;
    }
    if (body.length != count * sizeof(double)) return -EINVAL;
    for (unsigned i = 0; i < count; ++i) {
        double value;
        memcpy(&value, body.data + i * sizeof value, sizeof value);
        values[i] = (float)value;
    }
    return 0;
}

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
        fprintf(stderr, "opengl [%s shader] %s\n", stage == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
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
            fprintf(stderr, "opengl [vertex input] %s at location %d cannot bind to %d vec3 attributes\n",
                    name, location, attributes);
            status = -EINVAL;
            break;
        }
    }
    free(name);
    return status;
}

static int graphics_link(KVLangSlice vertex, KVLangSlice fragment, int attributes, GLuint *linked_program) {
    GLuint program = glCreateProgram();
    if (!program) return -EIO;
    int status = graphics_shader(program, GL_VERTEX_SHADER, vertex);
    if (!status) status = graphics_shader(program, GL_FRAGMENT_SHADER, fragment);
    if (status) return status;
    glLinkProgram(program);
    GLint linked;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        GLchar log[2048];
        glGetProgramInfoLog(program, sizeof log, NULL, log);
        fprintf(stderr, "opengl [link] %s\n", log);
        return -EINVAL;
    }
    status = graphics_attributes(program, attributes);
    if (status) return status;
    *linked_program = program;
    glUseProgram(program);
    return 0;
}

static GLuint graphics_geometry(KVLangSlice vertices, int attributes) {
    GLuint array, buffer;
    glGenVertexArrays(1, &array);
    glBindVertexArray(array);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, vertices.length, vertices.data, GL_STATIC_DRAW);
    for (int attribute = 0; attribute < attributes; ++attribute) {
        glEnableVertexAttribArray(attribute);
        glVertexAttribPointer(attribute, 3, GL_FLOAT, GL_FALSE, attributes * 3 * sizeof(float),
                              (const void *)(attribute * 3 * sizeof(float)));
    }
    return array;
}
