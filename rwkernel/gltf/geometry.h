#pragma once

#include "animation.h"

typedef struct {
    float position[3], normal[3], color[3], texture[3];
} ModelVertex;

static void model_cross(const float *a, const float *b, float *out) {
    for (unsigned i = 0; i < 3; ++i)
        out[i] = a[(i + 1) % 3] * b[(i + 2) % 3] - a[(i + 2) % 3] * b[(i + 1) % 3];
}

static int model_normalize(float *normal) {
    float length = sqrtf(normal[0]*normal[0] + normal[1]*normal[1] + normal[2]*normal[2]);
    if (!isfinite(length) || length == 0) return -EDOM;
    for (unsigned i = 0; i < 3; ++i) normal[i] /= length;
    return 0;
}

static void model_transform(const float *matrix, const float *point, const float *normal, ModelVertex *value) {
    float cofactor[9];
    for (int i = 0; i < 3; ++i)
        model_cross(matrix + 4 * ((i + 1) % 3), matrix + 4 * ((i + 2) % 3), cofactor + 3 * i);
    float determinant = matrix[0]*cofactor[0] + matrix[1]*cofactor[1] + matrix[2]*cofactor[2];
    for (int i = 0; i < 3; ++i) {
        value->position[i] = matrix[12 + i];
        for (int j = 0; j < 3; ++j) {
            value->position[i] += matrix[4 * j + i] * point[j];
            value->normal[i] += cofactor[3 * j + i] * normal[j];
        }
        if (determinant < 0) value->normal[i] = -value->normal[i];
    }
}

static int model_primitive(const cgltf_primitive *primitive, const cgltf_node *node, const JointMatrix *joints,
                           ModelVertex **result) {
    const cgltf_accessor *position = cgltf_find_accessor(primitive, cgltf_attribute_type_position, 0);
    const cgltf_accessor *normal = cgltf_find_accessor(primitive, cgltf_attribute_type_normal, 0);
    const cgltf_accessor *color = cgltf_find_accessor(primitive, cgltf_attribute_type_color, 0);
    const cgltf_accessor *coordinates = cgltf_find_accessor(primitive, cgltf_attribute_type_texcoord, 0);
    const cgltf_accessor *indices = cgltf_find_accessor(primitive, cgltf_attribute_type_joints, 0);
    const cgltf_accessor *weights = cgltf_find_accessor(primitive, cgltf_attribute_type_weights, 0);
    if (node->skin && (!indices || !weights)) return -EINVAL;
    float world[16];
    cgltf_node_transform_world(node, world);
    const cgltf_pbr_metallic_roughness *surface = primitive->material && primitive->material->has_pbr_metallic_roughness
        ? &primitive->material->pbr_metallic_roughness : NULL;
    size_t count = primitive->indices ? primitive->indices->count : position->count;
    for (size_t i = 0; i < count; ++i) {
        size_t index = primitive->indices ? cgltf_accessor_read_index(primitive->indices, i) : i;
        float point[3], direction[3] = {0}, tint[4] = {1, 1, 1, 1};
        if (index >= position->count || !cgltf_accessor_read_float(position, index, point, 3) ||
            (normal && !cgltf_accessor_read_float(normal, index, direction, 3)) ||
            (color && !cgltf_accessor_read_float(color, index, tint, 4))) return -EINVAL;
        ModelVertex value = {0};
        if (node->skin) {
            unsigned bones[4];
            float influence[4], transform[16] = {0};
            if (!cgltf_accessor_read_uint(indices, index, bones, 4) ||
                !cgltf_accessor_read_float(weights, index, influence, 4)) return -EINVAL;
            for (int part = 0; part < 4; ++part) {
                if (bones[part] >= node->skin->joints_count) return -EINVAL;
                for (int j = 0; j < 16; ++j)
                    transform[j] += influence[part] * joints[bones[part]].elements[j];
            }
            model_transform(transform, point, direction, &value);
        } else model_transform(world, point, direction, &value);
        for (int j = 0; j < 3; ++j) value.color[j] = tint[j] * (surface ? surface->base_color_factor[j] : 1);
        if (surface && surface->base_color_texture.texture) {
            if (!coordinates || surface->base_color_texture.texcoord ||
                !cgltf_accessor_read_float(coordinates, index, value.texture, 2)) return -EINVAL;
            value.texture[2] = 1;
        }
        if (normal && model_normalize(value.normal)) return -EDOM;
        *(*result)++ = value;
        if (!normal && i % 3 == 2) {
            ModelVertex *face = *result - 3;
            float a[3], b[3];
            for (int j = 0; j < 3; ++j) {
                a[j] = face[1].position[j] - face[0].position[j];
                b[j] = face[2].position[j] - face[0].position[j];
            }
            model_cross(a, b, face->normal);
            if (model_normalize(face->normal)) return -EDOM;
            for (int j = 1; j < 3; ++j) memcpy(face[j].normal, face->normal, sizeof face->normal);
        }
    }
    return 0;
}

static bool model_visible(const cgltf_scene *scene, const cgltf_node *node) {
    if (!node->mesh) return false;
    while (node->parent) node = node->parent;
    for (size_t i = 0; i < scene->nodes_count; ++i)
        if (node == scene->nodes[i]) return true;
    return false;
}

static int model_frame(const cgltf_data *data, const cgltf_scene *scene, ModelVertex *vertices) {
    for (size_t i = 0; i < data->nodes_count; ++i) {
        const cgltf_node *node = &data->nodes[i];
        if (!model_visible(scene, node)) continue;
        JointMatrix *palette = NULL;
        int status = 0;
        if (node->skin) {
            palette = calloc(node->skin->joints_count, sizeof *palette);
            if (!palette) return -ENOMEM;
            status = animation_joints(node->skin, palette);
        }
        for (size_t j = 0; !status && j < node->mesh->primitives_count; ++j)
            status = model_primitive(&node->mesh->primitives[j], node, palette, &vertices);
        free(palette);
        if (status) return status;
    }
    return 0;
}
