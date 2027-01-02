// def browser/dom/_number(R []char/utf32 #element, R int64 #value) -> (RW /lib/browser/document/) on wasm32
#include <document.h>

DOCUMENT_EXPORT(_number)
void document_number(DocumentReference element, int64_t value) {
    setIntegerText(getElementById(element), value);
}
