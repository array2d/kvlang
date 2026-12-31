// def _pow(R float64 #left, R float64 #right) -> (W float64 #result)
#include <math.h>

double rwkernel_pow(double left, double right) {
    return pow(left, right);
}
