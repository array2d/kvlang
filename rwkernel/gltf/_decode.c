// def gltf/_decode(R []uint8 #binary, R []char/utf32 #animation, R int64 #samples) -> (W [+]float32 #vertices, W []uint8 #texture, W float64 #duration)
#include "kvlang_runtime.h"
#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#undef CGLTF_IMPLEMENTATION
#include "geometry.h"

static int model_content(HostCall *call, cgltf_data *data, int64_t samples) {
    if (data->buffers_count != 1 || data->buffers[0].uri || !data->bin || data->buffers[0].size > data->bin_size)
        return -EINVAL;
    data->buffers[0].data = (void *)data->bin;
    if (cgltf_validate(data) != cgltf_result_success || !data->scenes_count) return -EINVAL;
    const cgltf_scene *scene = data->scene ? data->scene : &data->scenes[0];
    const cgltf_image *image = NULL;
    uint64_t count = 0;
    for (size_t i = 0; i < data->nodes_count; ++i) {
        const cgltf_node *node = &data->nodes[i];
        if (!model_visible(scene, node)) continue;
        for (size_t j = 0; j < node->mesh->primitives_count; ++j) {
            const cgltf_primitive *primitive = &node->mesh->primitives[j];
            const cgltf_accessor *position = cgltf_find_accessor(primitive, cgltf_attribute_type_position, 0);
            if (!position || position->type != cgltf_type_vec3 || primitive->type != cgltf_primitive_type_triangles ||
                primitive->targets_count || primitive->has_draco_mesh_compression ||
                (primitive->indices && primitive->indices->is_sparse)) return -ENOTSUP;
            uint64_t vertices = primitive->indices ? primitive->indices->count : position->count;
            if (!vertices || vertices % 3 || vertices > UINT32_MAX - count) return -EINVAL;
            count += vertices;
            if (!primitive->material) continue;
            cgltf_texture_view base = primitive->material->pbr_metallic_roughness.base_color_texture;
            if (!base.texture) continue;
            if (!base.texture->image || base.has_transform || (image && image != base.texture->image)) return -ENOTSUP;
            image = base.texture->image;
        }
    }
    if (!count || (uint64_t)samples > UINT32_MAX / sizeof(ModelVertex) / count) return -EOVERFLOW;
    KVLangSlice texture = {0};
    if (image) {
        if (image->uri || !image->buffer_view || !image->mime_type || strcmp(image->mime_type, "image/png"))
            return -ENOTSUP;
        texture = (KVLangSlice){cgltf_buffer_view_data(image->buffer_view), image->buffer_view->size};
    }
    double duration = 0;
    cgltf_animation *clip = NULL;
    if (call->inputs[1].length) {
        int status = animation_select(data, call->inputs[1].text, &clip, &duration);
        if (status) return status;
    } else if (samples != 1) return -EINVAL;

    char type[80];
    int length = snprintf(type, sizeof type, "[%" PRId64 ",%" PRIu64 ",12]float32", samples, count);
    HostOperand *output = &call->outputs[0];
    if (output->value.type.length && !slot_type_matches(output->value.type, (KVLangSlice){(const uint8_t *)type, length}))
        return -EINVAL;
    KVLangSlice key = output->binding.path;
    uint8_t *bytes;
    int status = slot_destination(call->space, key.data, key.length, NULL, KVSPACE_KEY_BINARY, type,
                                  samples * count * sizeof(ModelVertex), &bytes);
    for (int64_t frame = 0; !status && frame < samples; ++frame) {
        if (clip) {
            for (size_t i = 0; !status && i < clip->channels_count; ++i)
                status = animation_sample(&clip->channels[i], duration * frame / samples);
        }
        if (!status) status = model_frame(data, scene, (ModelVertex *)bytes + frame * count);
    }
    if (!status) status = put_result(call, 1, "[]uint8", texture.data, texture.length);
    if (!status) status = put_result(call, 2, "float64", &duration, sizeof duration);
    return status;
}

static int rwkernel_gltf_decode(HostCall *call) {
    int64_t samples;
    if (!slot_integer(call->inputs[2].value, &samples) || samples <= 0 ||
        memchr(call->inputs[1].text, 0, call->inputs[1].length)) return -EINVAL;
    KVLangSlice source = call->inputs[0].value.body;
    cgltf_options options = {.type = cgltf_file_type_glb};
    cgltf_data *data;
    if (cgltf_parse(&options, source.data, source.length, &data) != cgltf_result_success) return -EINVAL;
    int status = model_content(call, data, samples);
    cgltf_free(data);
    return status;
}
