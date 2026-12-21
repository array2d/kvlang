// def rwkernel _pow(float64 #left, float64 #right) -> (float64 #result)
#include <math.h>

double rwkernel_pow(double left, double right) {
    return pow(left, right);
}
