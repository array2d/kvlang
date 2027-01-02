// def browser/dom/_listen(R []char/utf32 #element, R []char/utf32 #event, R []char/utf32 #handler, R int64 #step) -> (RW /lib/browser/document/) on wasm32
#include <document.h>

DOCUMENT_EXPORT(_listen)
void document_listen(DocumentReference element, DocumentReference event, DocumentReference handler, int64_t step) {
    addEventListener(getElementById(element), event, handler, step);
}
