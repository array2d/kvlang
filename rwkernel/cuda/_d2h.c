// def cuda/_d2h([+]bool|[+]int8|[+]int16|[+]int32|[+]int64|[+]uint8|[+]uint16|[+]uint32|[+]uint64|[+]float32|[+]float64 #device) -> ([+]bool|[+]int8|[+]int16|[+]int32|[+]int64|[+]uint8|[+]uint16|[+]uint32|[+]uint64|[+]float32|[+]float64 #host) on cpu
#include "../rwkernel_slot.h"

static int rwkernel_cuda_d2h(const RWKernelCall *call) {
    return rwkernel_cuda_transfer(call, KVSPACE_STORAGE_DEVICE_MEMORY);
}
