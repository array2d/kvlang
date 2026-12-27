#include <kvlangxvalue/key.h>
#include <assert.h>

int main(void) {
    int32_t column;
    int32_t values[2] = {0, -1};
    kvspace_segment_t coordinate = kvlangCoordinate(values);
    assert(coordinate.type == kvspaceArrayType(KVSPACE_INT32, 2));
    assert(kvlangParameterColumn(coordinate, &column) && column == -1);
    values[1] = 1;
    assert(kvlangParameterColumn(coordinate, &column) && column == 1);
    values[1] = 0;
    assert(!kvlangParameterColumn(coordinate, &column));
    values[1] = 1;
    values[0] = 1;
    assert(!kvlangParameterColumn(coordinate, &column));
    values[0] = 0;
    coordinate.directory = 1;
    assert(!kvlangParameterColumn(coordinate, &column));
    coordinate.directory = 0;
    coordinate.type = kvspaceArrayType(KVSPACE_UINT32, 2);
    assert(!kvlangParameterColumn(coordinate, &column));
    coordinate = (kvspace_segment_t){"[0,1]", 5, KVSPACE_STRING, 0};
    assert(!kvlangParameterColumn(coordinate, &column));
}
