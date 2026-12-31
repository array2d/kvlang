// def _sqrt(R float64 #value) -> (W float64 #result)
#include <math.h>

double rwkernel_sqrt(double value) {
    return sqrt(value);
}
