// The one plain-C entry into the core for the apps: a verb plus a UTF-8
// payload in, a UTF-8 result out. Android reaches it through a two-function
// JNI shim, iOS through cinterop; the marshalling lives once on the Kotlin
// side. library.h stays the CLI tester's dlsym surface.
//
// Framing (RS = the record separator 0x1E):
// - multi-field payloads join their fields with RS; a list payload is
//   "<count>" followed by RS + element per element; doubles go in
//   as their IEEE-754 bits, 16 hex digits each without a separator, and
//   come out as "%.17g", "NaN" or
//   "[-]Infinity";
// - results: "OK" (void), "1"/"0" (bool), a decimal number, "L" RS <count>
//   (RS element)* (list), "S" RS <text> or "NULL" (nullable text);
// - "ERR;UNKNOWN_VERB", "ERR;BAD_PAYLOAD" or "ERR;EXCEPTION;<what>" on
//   failure (no exception ever crosses this header).
// A list element never carries RS and no result carries NUL: both are
// written as a space.
#ifndef NF_TX_CORE_NFCORE_H
#define NF_TX_CORE_NFCORE_H

#ifdef __cplusplus
extern "C" {
#endif

//! Runs [verb] with [payload] (both NUL-terminated UTF-8). NOT thread-safe:
//! the caller serializes every call on one thread. Returns a malloc'd
//! result to release with nfc_free; NULL only when memory ran out.
char *nfc_call(const char *verb, const char *payload);

//! Releases a result of nfc_call; NULL is a no-op.
void nfc_free(char *ptr);

//! The static baseline EUR price of [symbol] (0.0 when unknown). Stateless
//! and silent (no log): safe from any thread, beside a running nfc_call.
double nfc_static_price(const char *symbol);

#ifdef __cplusplus
}
#endif

#endif //NF_TX_CORE_NFCORE_H
