#pragma once

#include "program.h"

enum { SHADOW_WIDTH = 2048 };

static int graphics_depth(HostWindow *window, const float *transform) {
    if (window->pass >= DRAW_COLOR) return -EINVAL;
    if (window->pass == DRAW_DEPTH)
        return memcmp(window->light, transform, sizeof window->light) ? -EINVAL : 0;
    if (!window->depth_texture) {
        glGenTextures(1, &window->depth_texture);
        glBindTexture(GL_TEXTURE_2D, window->depth_texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, SHADOW_WIDTH, SHADOW_WIDTH, 0, GL_DEPTH_COMPONENT,
                     GL_UNSIGNED_INT, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
        glGenFramebuffers(1, &window->depth_framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, window->depth_framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, window->depth_texture, 0);
        glDrawBuffer(GL_NONE);
        glReadBuffer(GL_NONE);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return -EIO;
    }
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindFramebuffer(GL_FRAMEBUFFER, window->depth_framebuffer);
    glViewport(0, 0, SHADOW_WIDTH, SHADOW_WIDTH);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(1.8f, 3.0f);
    glClear(GL_DEPTH_BUFFER_BIT);
    memcpy(window->light, transform, sizeof window->light);
    return 0;
}

static void graphics_color(HostWindow *window) {
    int width, height;
    SDL_GL_GetDrawableSize(window->handle, &width, &height);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, width, height);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, window->depth_texture);
    glActiveTexture(GL_TEXTURE0);
}

static void graphics_values(KVLangSlice body, float *values, unsigned count) {
    if (body.length == count * sizeof(float)) {
        memcpy(values, body.data, body.length);
        return;
    }
    for (unsigned i = 0; i < count; ++i) {
        double value;
        memcpy(&value, body.data + i * sizeof value, sizeof value);
        values[i] = (float)value;
    }
}

static int graphics_draw_mesh(HostCall *call, unsigned pass) {
    HostWindow *window = call->window;
    if (!window->handle) return -ENODEV;
    int64_t handle, frame;
    if (!slot_integer(call->inputs[1].value, &handle) || !slot_integer(call->inputs[2].value, &frame)) return -EINVAL;
    if (handle <= 0 || (uint64_t)handle > window->mesh_count) return -EBADF;
    WindowMesh *mesh = &window->meshes[handle - 1];
    if (frame < 0 || frame >= mesh->frames) return -ERANGE;
    WindowMaterial *material = pass == DRAW_DEPTH ? &mesh->depth : &mesh->color;
    float transform[16], model[16], parameters[4];
    KVLangSlice matrix = call->inputs[3].value.body;
    if (matrix.length != sizeof transform && matrix.length != 16 * sizeof(double)) return -EINVAL;
    graphics_values(matrix, transform, 16);
    if (pass == DRAW_DEPTH) {
        int status = graphics_depth(window, transform);
        if (status) return status;
    } else {
        if (window->pass == DRAW_DEPTH) graphics_color(window);
        if (window->pass == DRAW_DEPTH || window->pass == DRAW_SHADED) pass = DRAW_SHADED;
        if (material->light >= 0 && pass != DRAW_SHADED) return -EINVAL;
    }
    window->pass = pass;
    glUseProgram(material->program);
    glBindVertexArray(mesh->array);
    glBindTexture(GL_TEXTURE_2D, mesh->texture);
    glUniformMatrix4fv(material->transform, 1, GL_TRUE, transform);
    if (material->model >= 0) {
        if (call->inputs[4].value.body.length != 16 * sizeof(double)) return -EINVAL;
        graphics_values(call->inputs[4].value.body, model, 16);
        glUniformMatrix4fv(material->model, 1, GL_TRUE, model);
    }
    if (material->parameters >= 0) {
        if (call->inputs[5].value.body.length != 4 * sizeof(double)) return -EINVAL;
        graphics_values(call->inputs[5].value.body, parameters, 4);
        glUniform4fv(material->parameters, 1, parameters);
    }
    glUniformMatrix4fv(material->light, 1, GL_TRUE, window->light);
    glDrawArrays(GL_TRIANGLES, frame * mesh->vertices, mesh->vertices);
    return glGetError() == GL_NO_ERROR ? 0 : -EIO;
}
