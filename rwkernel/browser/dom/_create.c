// def browser/dom/_create(R []char/utf32 #parent, R []char/utf32 #tag, R []char/utf32 #identifier) -> (RW /lib/browser/document/) on wasm32
#include <document.h>

DOCUMENT_EXPORT(_create)
void document_create(DocumentReference parent, DocumentReference tag, DocumentReference identifier) {
    DocumentReference child = createElement(tag);
    setIdentifier(child, identifier);
    appendChild(getElementById(parent), child);
}
