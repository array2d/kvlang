#pragma once

#include <math.h>

static void animation_interpolate(float *target, const float *a, const float *b, int count, float fraction) {
    float left = 1 - fraction, right = fraction;
    if (count == 4) {
        float dot = 0;
        for (int i = 0; i < 4; ++i) dot += a[i] * b[i];
        if (fabsf(dot) < 0.9995f) {
            float angle = acosf(fabsf(dot));
            left = sinf(left * angle) / sinf(angle);
            right = sinf(right * angle) / sinf(angle);
        }
        if (dot < 0) right = -right;
    }
    for (int i = 0; i < count; ++i) target[i] = left * a[i] + right * b[i];
    if (count == 4) {
        float length = 0;
        for (int i = 0; i < 4; ++i) length += target[i] * target[i];
        length = sqrtf(length);
        for (int i = 0; i < 4; ++i) target[i] /= length;
    }
}

static int animation_sample(const cgltf_animation_channel *channel, float time) {
    const cgltf_animation_sampler *sampler = channel->sampler;
    const cgltf_accessor *input = sampler->input;
    cgltf_node *node = channel->target_node;
    float *target;
    int count = 3;
    if (!node || node->has_matrix) return -ENOTSUP;
    switch (channel->target_path) {
    case cgltf_animation_path_type_translation: target = node->translation; break;
    case cgltf_animation_path_type_rotation: target = node->rotation; count = 4; break;
    case cgltf_animation_path_type_scale: target = node->scale; break;
    default: return -ENOTSUP;
    }
    if (sampler->interpolation != cgltf_interpolation_type_linear &&
        sampler->interpolation != cgltf_interpolation_type_step) return -ENOTSUP;
    size_t first = 0, end = input->count;
    while (first < end) {
        size_t middle = first + (end - first) / 2;
        float stamp;
        if (!cgltf_accessor_read_float(input, middle, &stamp, 1)) return -EINVAL;
        if (stamp <= time) first = middle + 1;
        else end = middle;
    }
    size_t index = first ? first - 1 : 0;
    float a[4], b[4], before, after;
    if (!cgltf_accessor_read_float(sampler->output, index, a, count)) return -EINVAL;
    if (!first || first == input->count || sampler->interpolation == cgltf_interpolation_type_step) {
        memcpy(target, a, sizeof(float) * count);
        return 0;
    }
    if (!cgltf_accessor_read_float(input, index, &before, 1) ||
        !cgltf_accessor_read_float(input, first, &after, 1) || after <= before ||
        !cgltf_accessor_read_float(sampler->output, first, b, count)) return -EINVAL;
    animation_interpolate(target, a, b, count, (time - before) / (after - before));
    return 0;
}

static int animation_select(cgltf_data *data, const char *name, cgltf_animation **clip, double *duration) {
    for (size_t i = 0; i < data->animations_count; ++i) {
        cgltf_animation *candidate = &data->animations[i];
        if (!candidate->name || strcmp(name, candidate->name)) continue;
        *clip = candidate;
        for (size_t j = 0; j < candidate->samplers_count; ++j) {
            const cgltf_animation_sampler *sampler = &candidate->samplers[j];
            const cgltf_accessor *input = sampler->input;
            float last;
            if (input->type != cgltf_type_scalar || !input->count || input->count != sampler->output->count ||
                !cgltf_accessor_read_float(input, input->count - 1, &last, 1) || !isfinite(last)) return -EINVAL;
            if (last > *duration) *duration = last;
        }
        return *duration > 0 ? 0 : -EINVAL;
    }
    fprintf(stderr, "gltf/_decode: missing animation %s\n", name);
    return -ENOENT;
}

typedef struct { float elements[16]; } JointMatrix;

static int animation_joints(const cgltf_skin *skin, JointMatrix *matrices) {
    for (size_t i = 0; i < skin->joints_count; ++i) {
        float world[16];
        cgltf_node_transform_world(skin->joints[i], world);
        if (!skin->inverse_bind_matrices) {
            memcpy(matrices[i].elements, world, sizeof world);
            continue;
        }
        float inverse[16];
        if (!cgltf_accessor_read_float(skin->inverse_bind_matrices, i, inverse, 16)) return -EINVAL;
        for (int column = 0; column < 4; ++column)
            for (int row = 0; row < 4; ++row) {
                float product = 0;
                for (int k = 0; k < 4; ++k) product += world[4 * k + row] * inverse[4 * column + k];
                matrices[i].elements[4 * column + row] = product;
            }
    }
    return 0;
}
