// def _exp(R float64 #value) -> (W float64 #result)
#include <math.h>

double rwkernel_exp(double value) {
    return exp(value);
}
