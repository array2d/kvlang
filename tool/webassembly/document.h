#pragma once
#include <stdint.h>

typedef __externref_t DocumentReference;
#define DOCUMENT_IMPORT(name, result, ...) __attribute__((import_module("browser"), import_name(#name))) extern result name(__VA_ARGS__)
#define DOCUMENT_EXPORT(name) __attribute__((export_name("browser/dom/" #name)))

DOCUMENT_IMPORT(getElementById, DocumentReference, DocumentReference);
DOCUMENT_IMPORT(createElement, DocumentReference, DocumentReference);
DOCUMENT_IMPORT(setIdentifier, void, DocumentReference, DocumentReference);
DOCUMENT_IMPORT(appendChild, void, DocumentReference, DocumentReference);
DOCUMENT_IMPORT(setAttribute, void, DocumentReference, DocumentReference, DocumentReference);
DOCUMENT_IMPORT(setTextContent, void, DocumentReference, DocumentReference);
DOCUMENT_IMPORT(setIntegerText, void, DocumentReference, int64_t);
DOCUMENT_IMPORT(addEventListener, void, DocumentReference, DocumentReference, DocumentReference, int64_t);
DOCUMENT_IMPORT(checked, int, DocumentReference);
