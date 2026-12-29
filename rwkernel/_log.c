// def _log(float64 #value) -> (float64 #result) on cpu
#include <math.h>

double rwkernel_log(double value) {
    return log(value);
}
