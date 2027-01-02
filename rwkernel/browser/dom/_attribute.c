// def browser/dom/_attribute(R []char/utf32 #element, R []char/utf32 #name, R []char/utf32 #value) -> (RW /lib/browser/document/) on wasm32
#include <document.h>

DOCUMENT_EXPORT(_attribute)
void document_attribute(DocumentReference element, DocumentReference name, DocumentReference value) {
    setAttribute(getElementById(element), name, value);
}
