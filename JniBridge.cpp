// The JNI bridge of the Android app: the Java_* exports of CoreService,
// each a thin wrapper that converts the arguments and calls the plain C++
// surface in library.h. Built into the app's library only.

#include <jni.h>

#include <exception>
#include <string>
#include <vector>

#include "library.h"
#include "DataHolder.h"
#include "FileLog.h"
#include "TransactionManager.h"
#include "Util/Utf16.h"

namespace {

// A jstring read as standard UTF-8 (via UTF-16: the JNI "UTF" calls use
// Modified UTF-8, which splits a 4-byte character into two surrogates).
struct ScopedUtfChars {
    bool present;
    std::string text;

    ScopedUtfChars(JNIEnv *env, jstring string) : present(false) {
        if (env == nullptr || string == nullptr) return;
        const jsize length = env->GetStringLength(string);
        const jchar *chars = env->GetStringChars(string, nullptr);
        if (chars == nullptr) return;
        text = utf16ToUtf8(reinterpret_cast<const char16_t *>(chars), static_cast<size_t>(length));
        env->ReleaseStringChars(string, chars);
        present = true;
    }

    explicit operator bool() const { return present; }

    std::string value() const { return text; }
};

// A java.lang.String from standard UTF-8 (the counterpart of ScopedUtfChars).
jstring newJString(JNIEnv *env, const std::string &utf8) {
    const std::u16string utf16 = utf8ToUtf16(utf8);
    return env->NewString(reinterpret_cast<const jchar *>(utf16.data()), static_cast<jsize>(utf16.size()));
}

// Build a java.lang.String[] from std::string values, releasing every
// temporary local reference (including the per-element jstrings) as we go.
jobjectArray stringsToJArray(JNIEnv *env, const std::vector<std::string> &values) {
    jclass stringClass = env->FindClass("java/lang/String");
    if (stringClass == nullptr) return nullptr;
    auto result = env->NewObjectArray(static_cast<jsize>(values.size()), stringClass, nullptr);
    env->DeleteLocalRef(stringClass);
    if (result == nullptr) return nullptr;
    for (size_t i = 0; i < values.size(); i++) {
        jstring value = newJString(env, values[i]);
        if (value == nullptr) break;
        env->SetObjectArrayElement(result, static_cast<jsize>(i), value);
        env->DeleteLocalRef(value);
    }
    return result;
}

// Read a java.lang.String[] into std::vector<std::string>.
// The chars are read and released (in the inner scope) while the element's
// local reference is still valid - deleting it first makes the release
// touch a popped reference and the runtime aborts.
bool jArrayToStrings(JNIEnv *env, jobjectArray array, std::vector<std::string> &out) {
    if (array == nullptr) return false;
    jsize len = env->GetArrayLength(array);
    out.reserve(static_cast<size_t>(len));
    for (jsize i = 0; i < len; i++) {
        auto element = env->GetObjectArrayElement(array, i);
        if (element == nullptr) continue;
        {
            ScopedUtfChars utf(env, (jstring) element);
            if (utf) out.emplace_back(utf.value());
        }
        env->DeleteLocalRef(element);
    }
    return true;
}

// Read a boxed Double[] (java.lang.Double elements) into std::vector<double>.
bool jArrayToDoubles(JNIEnv *env, jobjectArray array, std::vector<double> &out) {
    if (array == nullptr) return false;
    jsize len = env->GetArrayLength(array);
    out.reserve(static_cast<size_t>(len));
    for (jsize i = 0; i < len; i++) {
        auto element = env->GetObjectArrayElement(array, i);
        if (element == nullptr) continue;
        jclass clazz = env->GetObjectClass(element);
        jmethodID doubleValue =
                clazz != nullptr ? env->GetMethodID(clazz, "doubleValue", "()D") : nullptr;
        if (doubleValue != nullptr) {
            out.push_back(env->CallDoubleMethod(element, doubleValue));
            if (env->ExceptionCheck()) env->ExceptionClear();
        }
        if (clazz != nullptr) env->DeleteLocalRef(clazz);
        env->DeleteLocalRef(element);
    }
    return true;
}

} // namespace

extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_init(JNIEnv *env, jobject,
                                                            jstring path,
                                                            jstring loadDirPath) {
    try {
        ScopedUtfChars pathChars(env, path);
        ScopedUtfChars loadDirChars(env, loadDirPath);
        if (!pathChars || !loadDirChars) return JNI_FALSE;
        return init(pathChars.value(), loadDirChars.value()) ? JNI_TRUE : JNI_FALSE;
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI init failed: " + std::string(e.what()));
        return JNI_FALSE;
    } catch (...) {
        FileLog::e("library", "JNI init failed: unknown error");
        return JNI_FALSE;
    }
}

extern "C"
JNIEXPORT jint JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_detectMode(JNIEnv *env, jobject,
                                                                  jobjectArray lines) {
    try {
        std::vector<std::string> head;
        if (!jArrayToStrings(env, lines, head)) return -1;
        return detectMode(head);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI detectMode failed: " + std::string(e.what()));
        return -1;
    } catch (...) {
        FileLog::e("library", "JNI detectMode failed: unknown error");
        return -1;
    }
}

extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_initWithData(JNIEnv *env, jobject,
                                                                    jobjectArray data,
                                                                    jint, jint mode,
                                                                    jstring path,
                                                                    jlong parseBudgetMs) {
    try {
        std::vector<std::string> lines;
        if (!jArrayToStrings(env, data, lines)) return JNI_FALSE;
        ScopedUtfChars pathChars(env, path);
        if (!pathChars) return JNI_FALSE;
        return initWithData(lines, mode, pathChars.value(), parseBudgetMs) ? JNI_TRUE : JNI_FALSE;
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI initWithData failed: " + std::string(e.what()));
        return JNI_FALSE;
    } catch (...) {
        FileLog::e("library", "JNI initWithData failed: unknown error");
        return JNI_FALSE;
    }
}

extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_appendWithData(JNIEnv *env, jobject,
                                                                      jobjectArray data,
                                                                      jint, jint mode,
                                                                      jstring path,
                                                                      jlong parseBudgetMs) {
    try {
        std::vector<std::string> lines;
        if (!jArrayToStrings(env, data, lines)) return JNI_FALSE;
        ScopedUtfChars pathChars(env, path);
        if (!pathChars) return JNI_FALSE;
        return appendWithData(lines, mode, pathChars.value(), parseBudgetMs)
                ? JNI_TRUE : JNI_FALSE;
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI appendWithData failed: " + std::string(e.what()));
        return JNI_FALSE;
    } catch (...) {
        FileLog::e("library", "JNI appendWithData failed: unknown error");
        return JNI_FALSE;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getCurrencies(JNIEnv *env, jobject) {
    try {
        return stringsToJArray(env, getCurrencies());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getCurrencies failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_setPrice(JNIEnv *env, jobject,
                                                                jobjectArray prices) {
    try {
        std::vector<double> values;
        if (!jArrayToDoubles(env, prices, values)) return;
        setPrice(values);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI setPrice failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getTotalMoneySpent(JNIEnv *, jobject) {
    try {
        return getTotalMoneySpent();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getTotalMoneySpent failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_getDailySeries(
        JNIEnv *env, jclass) {
    try {
        return stringsToJArray(env, getDailySeries());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getDailySeries failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_getDailyWalletSeries(
        JNIEnv *env, jclass) {
    try {
        return stringsToJArray(env, getDailyWalletSeries());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getDailyWalletSeries failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_getUncostedLegs(
        JNIEnv *env, jclass) {
    try {
        return stringsToJArray(env, getUncostedLegs());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getUncostedLegs failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_getSubDailySpentSeries(
        JNIEnv *env, jclass, jint windowSeconds, jlong fromEpoch) {
    try {
        return stringsToJArray(env, getSubDailySpentSeries(windowSeconds, fromEpoch));
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getSubDailySpentSeries failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_getSubDailyWalletSeries(
        JNIEnv *env, jclass, jint windowSeconds, jlong fromEpoch) {
    try {
        return stringsToJArray(env, getSubDailyWalletSeries(windowSeconds, fromEpoch));
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getSubDailyWalletSeries failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getTotalMoneySpentCard(JNIEnv *,
                                                                              jobject) {
    try {
        return getTotalMoneySpentCard();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getTotalMoneySpentCard failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getValueOfAssets(JNIEnv *, jobject) {
    try {
        return getTotalValueOfAssets();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getValueOfAssets failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getTotalBonus(JNIEnv *, jobject) {
    try {
        return getTotalBonus();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getTotalBonus failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jlong JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getDuplicateSkips(JNIEnv *, jobject) {
    try {
        return static_cast<jlong>(
                DataHolder::GetInstance().GetTransactionManager()->getDuplicateSkips());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getDuplicateSkips failed: " + std::string(e.what()));
        return 0;
    } catch (...) {
        FileLog::e("library", "JNI getDuplicateSkips failed: unknown error");
        return 0;
    }
}

extern "C"
JNIEXPORT jint JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getFailedLines(JNIEnv *, jobject) {
    try {
        return static_cast<jint>(
                DataHolder::GetInstance().GetTransactionManager()->getFailedLines());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getFailedLines failed: " + std::string(e.what()));
        return -1;
    } catch (...) {
        FileLog::e("library", "JNI getFailedLines failed: unknown error");
        return -1;
    }
}

// The last-parse cut state: static per-thread state, cannot throw (the JNI
// functions delegate to the plain-C accessors above, one implementation).
extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_wasLastParseBudgetCut(JNIEnv *, jobject) {
    return lastParseBudgetCut() ? JNI_TRUE : JNI_FALSE;
}

extern "C"
JNIEXPORT jint JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getLastParseUnprocessedRows(
        JNIEnv *, jobject) {
    return lastParseUnprocessedRows();
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getTransactionsAsString(JNIEnv *env,
                                                                               jobject) {
    try {
        return stringsToJArray(env, getTransactionsAsStrings());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getTransactionsAsString failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getCardTransactionsAsStrings(JNIEnv *env,
                                                                                    jobject) {
    try {
        return stringsToJArray(env, getCardTransactionsAsStrings());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getCardTransactionsAsStrings failed: " +
                               std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getWalletsAsString(JNIEnv *env,
                                                                          jobject) {
    try {
        return stringsToJArray(env, getWalletsAsStrings());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getWalletsAsString failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getCardWalletsAsStrings(JNIEnv *env,
                                                                               jobject) {
    try {
        return stringsToJArray(env, getCardWalletsAsStrings());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getCardWalletsAsStrings failed: " +
                               std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getValueOfAssetsByWID(JNIEnv *, jobject,
                                                                             jint wallet_id) {
    try {
        return getValueOfAssets(wallet_id);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getValueOfAssetsByWID failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getTotalBonusByWID(JNIEnv *, jobject,
                                                                          jint wallet_id) {
    try {
        return getBonus(wallet_id);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getTotalBonusByWID failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getMoneySpentByWID(JNIEnv *, jobject,
                                                                          jint wallet_id) {
    try {
        return getMoneySpent(wallet_id);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getMoneySpentByWID failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_save(JNIEnv *env, jobject, jstring path) {
    try {
        ScopedUtfChars pathChars(env, path);
        if (!pathChars) return JNI_FALSE;
        return save(pathChars.value()) ? JNI_TRUE : JNI_FALSE;
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI save failed: " + std::string(e.what()));
        return JNI_FALSE;
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_load(JNIEnv *env, jobject, jstring path) {
    try {
        ScopedUtfChars pathChars(env, path);
        if (!pathChars) return;
        loadData(pathChars.value());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI load failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT jint JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getModes(JNIEnv *, jobject) {
    try {
        return getActiveModes();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getModes failed: " + std::string(e.what()));
        return 0;
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_setTransactionData(JNIEnv *env, jobject,
                                                                          jobjectArray data) {
    try {
        std::vector<std::string> lines;
        if (!jArrayToStrings(env, data, lines)) return;
        setTransactionData(lines);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI setTransactionData failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_setWalletData(JNIEnv *env, jobject,
                                                                     jobjectArray data) {
    try {
        std::vector<std::string> lines;
        if (!jArrayToStrings(env, data, lines)) return;
        setWalletData(lines);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI setWalletData failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_setCardTransactionData(JNIEnv *env,
                                                                              jobject,
                                                                              jobjectArray data) {
    try {
        std::vector<std::string> lines;
        if (!jArrayToStrings(env, data, lines)) return;
        setCardTransactionData(lines);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI setCardTransactionData failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_setCardWalletData(JNIEnv *env,
                                                                         jobject,
                                                                         jobjectArray data) {
    try {
        std::vector<std::string> lines;
        if (!jArrayToStrings(env, data, lines)) return;
        setCardWalletData(lines);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI setCardWalletData failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_calculateWalletBalances(JNIEnv *,
                                                                               jobject) {
    try {
        calculateBalances();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI calculateWalletBalances failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_clearAll(JNIEnv *, jobject) {
    try {
        clearAll();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI clearAll failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_getStaticPrice(
        JNIEnv *env, jclass, jstring symbol) {
    // Called off the cpp-core thread (stateless table read), so it must
    // not log: the log file is not synchronized.
    try {
        if (symbol == nullptr) return 0.0;
        ScopedUtfChars symbolChars(env, symbol);
        return getStaticPrice(symbolChars.value().c_str());
    } catch (...) {
        return 0.0;
    }
}

// Companion-level like the other stateless accessors: the sheet lives in
// the process-lifetime DataHolder, no service instance needed.
extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_sheetSet(
        JNIEnv *env, jclass, jstring line) {
    try {
        ScopedUtfChars lineChars(env, line);
        if (!lineChars) return JNI_FALSE;
        return sheetSet(lineChars.value()) ? JNI_TRUE : JNI_FALSE;
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI sheetSet failed: " + std::string(e.what()));
        return JNI_FALSE;
    }
}

extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_sheetDelete(
        JNIEnv *env, jclass, jstring kindId) {
    try {
        ScopedUtfChars kindIdChars(env, kindId);
        if (!kindIdChars) return JNI_FALSE;
        return sheetDelete(kindIdChars.value()) ? JNI_TRUE : JNI_FALSE;
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI sheetDelete failed: " + std::string(e.what()));
        return JNI_FALSE;
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_sheetClear(JNIEnv *, jclass) {
    try {
        sheetClear();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI sheetClear failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_sheetList(
        JNIEnv *env, jclass, jstring kind) {
    try {
        ScopedUtfChars kindChars(env, kind);
        if (!kindChars) return nullptr;
        return stringsToJArray(env, sheetList(kindChars.value()));
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI sheetList failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_sheetSnapshot(
        JNIEnv *env, jclass) {
    try {
        return stringsToJArray(env, sheetSnapshot());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI sheetSnapshot failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jstring JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_exportCsv(
        JNIEnv *env, jclass) {
    try {
        // The WHOLE file as one string (the app is byte-transport only:
        // zero format knowledge, no line join of its own). nullptr = the
        // core's not-ready convention (no live core) or a build failure.
        const std::string file = exportCsv();
        if (file.empty()) return nullptr;
        return newJString(env, file);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI exportCsv failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_alertCheck(
        JNIEnv *env, jclass) {
    try {
        return stringsToJArray(env, alertCheck());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI alertCheck failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_coreQuery(
        JNIEnv *env, jclass, jstring query) {
    try {
        ScopedUtfChars queryChars(env, query);
        if (!queryChars) return nullptr;
        return stringsToJArray(env, coreQuery(queryChars.value()));
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI coreQuery failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jstring JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_computeReturns(
        JNIEnv *env, jclass, jstring series) {
    try {
        ScopedUtfChars seriesChars(env, series);
        if (!seriesChars) return nullptr;
        const std::string result = computeReturns(seriesChars.value());
        return newJString(env, result);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI computeReturns failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_previewMapped(
        JNIEnv *env, jclass, jobjectArray lines, jstring profile) {
    try {
        std::vector<std::string> head;
        if (!jArrayToStrings(env, lines, head)) return nullptr;
        ScopedUtfChars profileChars(env, profile);
        if (!profileChars) return nullptr;
        return stringsToJArray(env, previewMapped(head, profileChars.value()));
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI previewMapped failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_mappedBuiltins(
        JNIEnv *env, jclass) {
    try {
        return stringsToJArray(env, mappedBuiltins());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI mappedBuiltins failed: " + std::string(e.what()));
        return nullptr;
    }
}
