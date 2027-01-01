// def image/_encodepng(R [+]uint8 #pixels) -> (W []uint8 #data)
#include "kvlang_runtime.h"
#include <png.h>

static int rwkernel_image_encodepng(HostCall *call) {
    KVLangSlot pixels = call->inputs[0].value;
    NdarrayShape shape;
    int64_t axes[KVLANG_XVALUE_COMPACT_MAX_AXES];
    int status = ndarray_inspect(pixels, axes, &shape);
    if (status) return status;
    if (shape.rank != 3 || !axes[0] || !axes[1] || (axes[2] != 3 && axes[2] != 4)) return -EINVAL;
    png_image image = {.version = PNG_IMAGE_VERSION, .width = axes[1], .height = axes[0],
                       .format = axes[2] == 4 ? PNG_FORMAT_RGBA : PNG_FORMAT_RGB};
    png_alloc_size_t size = PNG_IMAGE_PNG_SIZE_MAX(image);
    uint8_t *data = malloc(size);
    if (!data) return -ENOMEM;
    status = png_image_write_to_memory(&image, data, &size, 0, pixels.body.data, 0, NULL)
        ? put_result(call, 0, "[]uint8", data, size) : -EIO;
    png_image_free(&image);
    free(data);
    return status;
}
