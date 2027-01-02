// def browser/dom/_text(R []char/utf32 #element, R []char/utf32 #value) -> (RW /lib/browser/document/) on wasm32
#include <document.h>

DOCUMENT_EXPORT(_text)
void document_text(DocumentReference element, DocumentReference value) {
    setTextContent(getElementById(element), value);
}
