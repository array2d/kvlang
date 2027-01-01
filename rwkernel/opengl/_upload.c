// def opengl/_upload(R /device/, R [+]float32 #vertices, R []uint8 #vertex, R []uint8 #fragment, optional R []uint8 #texture) -> (W int64 #mesh)
#include "kvlang_runtime.h"
#include "program.h"
#include <png.h>

static int graphics_texture(KVLangSlice bytes, GLuint *texture) {
    png_image image = {.version = PNG_IMAGE_VERSION};
    if (!png_image_begin_read_from_memory(&image, bytes.data, bytes.length)) return -EINVAL;
    GLint maximum;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maximum);
    if (image.width > (unsigned)maximum || image.height > (unsigned)maximum) {
        png_image_free(&image);
        return -ERANGE;
    }
    image.format = PNG_FORMAT_RGBA;
    void *rgba = malloc(PNG_IMAGE_SIZE(image));
    int status = -ENOMEM;
    if (rgba) {
        status = -EINVAL;
        if (png_image_finish_read(&image, NULL, rgba, 0, NULL)) {
            glGenTextures(1, texture);
            glBindTexture(GL_TEXTURE_2D, *texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, image.width, image.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            glGenerateMipmap(GL_TEXTURE_2D);
            status = glGetError() ? -EIO : 0;
        }
    }
    free(rgba);
    png_image_free(&image);
    return status;
}

static int graphics_material(KVLangSlice vertex, KVLangSlice fragment, int attributes, WindowMaterial *material) {
    int status = graphics_link(vertex, fragment, attributes, &material->program);
    if (status) return status;
    material->transform = glGetUniformLocation(material->program, "transform");
    material->model = glGetUniformLocation(material->program, "model");
    material->parameters = glGetUniformLocation(material->program, "parameters");
    material->light = glGetUniformLocation(material->program, "light");
    return 0;
}

static int rwkernel_opengl_upload(HostCall *call) {
    HostWindow *window = call->window;
    if (!window->handle) return -ENODEV;
    NdarrayShape shape;
    int64_t axes[KVLANG_XVALUE_COMPACT_MAX_AXES];
    int status = ndarray_inspect(call->inputs[1].value, axes, &shape);
    if (status) return status;
    if (!shape.elements || (shape.rank != 2 && shape.rank != 3)) return -EINVAL;
    int64_t vertices = axes[shape.rank - 2], width = axes[shape.rank - 1];
    if (vertices % 3 || width % 3) return -EINVAL;
    GLint maximum;
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &maximum);
    if (width / 3 > maximum) return -ERANGE;
    WindowMesh mesh = {.vertices = vertices, .frames = shape.rank == 2 ? 1 : axes[0]};
    KVLangSlice vertex = call->inputs[2].value.body;
    static const uint8_t depth[] = "#version 330 core\nvoid main() {}";
    status = graphics_material(vertex, (KVLangSlice){depth, sizeof depth - 1}, width / 3, &mesh.depth);
    if (!status) status = graphics_material(vertex, call->inputs[3].value.body, width / 3, &mesh.color);
    if (status) return status;
    mesh.array = graphics_geometry(call->inputs[1].value.body, width / 3);
    GLint shadow = glGetUniformLocation(mesh.color.program, "shadow");
    if (shadow >= 0) glUniform1i(shadow, 1);
    GLint texture = glGetUniformLocation(mesh.color.program, "atlas");
    if (texture >= 0) {
        if (!call->inputs[4].value.body.length) return -EINVAL;
        status = graphics_texture(call->inputs[4].value.body, &mesh.texture);
        if (status) return status;
        glUniform1i(texture, 0);
    }
    if (glGetError()) return -EIO;
    WindowMesh *meshes = realloc(window->meshes, (window->mesh_count + 1) * sizeof *meshes);
    if (!meshes) return -ENOMEM;
    window->meshes = meshes;
    window->meshes[window->mesh_count++] = mesh;
    return put_integer(call, window->mesh_count);
}
