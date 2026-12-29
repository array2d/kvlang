// def _exp(float64 #value) -> (float64 #result) on cpu
#include <math.h>

double rwkernel_exp(double value) {
    return exp(value);
}
