// def cuda/_h2d([+]bool|[+]int8|[+]int16|[+]int32|[+]int64|[+]uint8|[+]uint16|[+]uint32|[+]uint64|[+]float32|[+]float64 #host) -> ([+]bool|[+]int8|[+]int16|[+]int32|[+]int64|[+]uint8|[+]uint16|[+]uint32|[+]uint64|[+]float32|[+]float64 #device) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_cuda_h2d(const RWKernelCall *call) {
    return rwkernel_cuda_transfer(call, KVSPACE_STORAGE_INLINE);
}
