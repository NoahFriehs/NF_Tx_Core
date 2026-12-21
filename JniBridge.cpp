// The JNI shim of the Android app: the two Java_* exports of JniCoreNative
// over the plain-C entry in nfcore.h. Text crosses as UTF-8 byte arrays (the
// JNI string calls use Modified UTF-8, which splits a 4-byte character into
// two surrogates). Built into the app's library only.

#include <jni.h>

#include <cstring>
#include <memory>
#include <string>

#include "nfcore.h"

namespace {

std::string utf8(JNIEnv *env, jbyteArray bytes) {
    if (bytes == nullptr) return {};
    const jsize length = env->GetArrayLength(bytes);
    std::string out(static_cast<size_t>(length), '\0');
    if (length > 0) env->GetByteArrayRegion(bytes, 0, length, reinterpret_cast<jbyte *>(out.data()));
    return out;
}

struct NfcFree {
    void operator()(char *ptr) const { nfc_free(ptr); }
};

} // namespace

extern "C"
JNIEXPORT jbyteArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_JniCoreNative_nativeCall(JNIEnv *env, jobject,
                                                                     jbyteArray verb,
                                                                     jbyteArray payload) {
    const std::string verbText = utf8(env, verb);
    const std::string payloadText = utf8(env, payload);
    const std::unique_ptr<char, NfcFree> result(nfc_call(verbText.c_str(), payloadText.c_str()));
    if (!result) return nullptr;
    const auto length = static_cast<jsize>(std::strlen(result.get()));
    jbyteArray out = env->NewByteArray(length);
    if (out == nullptr) return nullptr;
    env->SetByteArrayRegion(out, 0, length, reinterpret_cast<const jbyte *>(result.get()));
    return out;
}

// Called off the cpp-core thread (stateless table read), so it must not log:
// the log file is not synchronized.
extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_JniCoreNative_nativeStaticPrice(JNIEnv *env, jobject,
                                                                            jbyteArray symbol) {
    if (symbol == nullptr) return 0.0;
    return nfc_static_price(utf8(env, symbol).c_str());
}
