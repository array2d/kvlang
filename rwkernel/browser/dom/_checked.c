// def browser/dom/_checked(R /lib/browser/document/, R []char/utf32 #element) -> (W bool #checked) on wasm32
#include <document.h>

DOCUMENT_EXPORT(_checked)
int document_checked(DocumentReference element) {
    return checked(getElementById(element));
}
