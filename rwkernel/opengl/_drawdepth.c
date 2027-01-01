// def opengl/_drawdepth(R /device/, R int64 #mesh, R int64 #frame, R [4,4]float32|[4,4]float64 #transform, optional R [4,4]float64 #model, optional R [4]float64 #parameters) -> ()
#include "kvlang_runtime.h"
#include "mesh.h"

static int rwkernel_opengl_drawdepth(HostCall *call) {
    return graphics_draw_mesh(call, DRAW_DEPTH);
}
