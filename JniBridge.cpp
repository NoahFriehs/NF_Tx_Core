// The JNI shim of the Android and the desktop app: the two Java_* exports of JniCoreNative
// over the plain-C entry in nfcore.h. Text crosses as UTF-8 byte arrays (the
// JNI string calls use Modified UTF-8, which splits a 4-byte character into
// two surrogates). Built into the apps' libraries only.

#include <jni.h>

#include <cstring>
#include <locale.h>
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

#if defined(__ANDROID__)
// Android's C code always runs in the "C" locale.
struct PlainNumbers {};
#elif defined(_WIN32)
// The desktop JVM's locale (see below), and a second trap: Windows starts
// threads with the x87 unit at 53 bits, which cuts the core's long double to a
// plain double. Both are set for this thread and this call, then put back.
class PlainNumbers {
public:
    PlainNumbers() : perThread_(_configthreadlocale(_ENABLE_PER_THREAD_LOCALE)) {
        if (const char *now = setlocale(LC_ALL, nullptr)) before_ = now;
        setlocale(LC_ALL, "C");
        __asm__ __volatile__("fnstcw %0" : "=m"(control_));
        const unsigned short full = control_ | 0x0300;
        __asm__ __volatile__("fldcw %0" : : "m"(full));
    }
    ~PlainNumbers() {
        __asm__ __volatile__("fldcw %0" : : "m"(control_));
        setlocale(LC_ALL, before_.c_str());
        _configthreadlocale(perThread_);
    }
    PlainNumbers(const PlainNumbers &) = delete;
    PlainNumbers &operator=(const PlainNumbers &) = delete;

private:
    int perThread_;
    std::string before_ = "C";
    unsigned short control_ = 0;
};
#else
// A desktop JVM sets the user's locale for C code too: in German the core
// would write "0,5" and read "498.09" as 498. For this thread and this call
// numbers are plain.
class PlainNumbers {
public:
    PlainNumbers() : before_(uselocale(plain())) {}
    ~PlainNumbers() { uselocale(before_); }
    PlainNumbers(const PlainNumbers &) = delete;
    PlainNumbers &operator=(const PlainNumbers &) = delete;

private:
    static locale_t plain() {
        static const locale_t c = newlocale(LC_ALL_MASK, "C", static_cast<locale_t>(nullptr));
        return c;
    }
    locale_t before_;
};
#endif

} // namespace

extern "C"
JNIEXPORT jbyteArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_JniCoreNative_nativeCall(JNIEnv *env, jobject,
                                                                     jbyteArray verb,
                                                                     jbyteArray payload) {
    [[maybe_unused]] const PlainNumbers numbers;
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
    [[maybe_unused]] const PlainNumbers numbers;
    return nfc_static_price(utf8(env, symbol).c_str());
}
