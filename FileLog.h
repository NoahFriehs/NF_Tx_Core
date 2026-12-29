
#ifndef NF_TX_CORE_FILELOG_H
#define NF_TX_CORE_FILELOG_H


#include <iostream>
#include <fstream>
#include <chrono>
#include <iomanip>
#include <iterator>
#include <vector>
#include <string>
#include <sstream>

#include "Util/Files.h"

class FileLog {
private:
    static bool logIsEnabled;
    static bool isInitialized;
    static std::string LOG_FILENAME;
    static int maxLogLevel;
    static bool toFile;
    static bool toConsole;

    static std::string dateTimeFormatter() {
        auto now = std::chrono::system_clock::now();
        std::time_t time = std::chrono::system_clock::to_time_t(now);
        std::tm tm = *std::localtime(&time);
        auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
                now.time_since_epoch()).count() % 1000;

        char buffer[80];
        std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &tm);

        std::stringstream ss;
        ss << buffer << "." << std::setfill('0') << std::setw(3) << milliseconds;

        return ss.str();
    }


    static void createLogFileIfNeeded() {
        std::ifstream logFile(FileUtil::pathOf(LOG_FILENAME));
        if (!logFile) {
            // File does not exist, create it.
            std::ofstream createFile(FileUtil::pathOf(LOG_FILENAME));
            createFile.close();
        } else {
            std::vector<std::string> lines;
            std::string line;
            while (std::getline(logFile, line)) {
                lines.push_back(line);
            }
            logFile.close();

            if (lines.size() > 1000) {
                // Truncate the file by keeping the most recent 500 lines.
                std::ofstream logFileOut(FileUtil::pathOf(LOG_FILENAME), std::ios::trunc);
                if (logFileOut) {
                    for (std::size_t i = lines.size() - 500; i < lines.size(); ++i) {
                        logFileOut << lines[i] << std::endl;
                    }
                    logFileOut.close();
                }
            }
        }
    }

    //! A session that runs for days never comes back to createLogFileIfNeeded().
    static constexpr std::streamoff kMaxRunningBytes = 1024 * 1024;

    //! Cuts the file to its newest whole lines, at most half of kMaxRunningBytes.
    static void trimRunningLog() {
        std::string tail;
        {
            std::ifstream in(FileUtil::pathOf(LOG_FILENAME), std::ios::binary);
            if (!in || !in.seekg(-kMaxRunningBytes / 2, std::ios::end)) return;
            tail.assign(std::istreambuf_iterator<char>(in), {});
        }
        const size_t lineEnd = tail.find('\n');
        std::ofstream out(FileUtil::pathOf(LOG_FILENAME), std::ios::trunc | std::ios::binary);
        if (out && lineEnd != std::string::npos) out << tail.substr(lineEnd + 1);
    }

public:
    //! Log level values. These mirror the `android.util.Log` constants so a
    //! level chosen on the Kotlin side can cross the JNI boundary unchanged
    //! (see `library.cpp`, which inits the core with kDebug).
    //!
    //! The level passed to `init`/`setMaxLogLevel` works like the
    //! *min* level of `android.util.Log` (log this level and above), despite
    //! the legacy "max" name: `kVerbose` (2) logs everything,
    //! `kError` (6) only errors.
    static constexpr int kVerbose = 2;
    static constexpr int kDebug = 3;
    static constexpr int kInfo = 4;
    static constexpr int kWarn = 5;
    static constexpr int kError = 6;

    //! Initialize the log
    static void
    init(const std::string &logFilename = "", bool logEnabled = true, int maxLogLevel_ = -1) {
        logIsEnabled = logEnabled;
        if (!logIsEnabled) return;
        LOG_FILENAME = logFilename.empty() ? LOG_FILENAME : logFilename;
        maxLogLevel = maxLogLevel_ < 0 ? maxLogLevel : maxLogLevel_;
        if (toFile) createLogFileIfNeeded();
        isInitialized = true;
        std::cout << "Initialized" << std::endl;
        i("FileLog", "Initialized");
    }

    //! Set the min log level (legacy name, see kVerbose). The level and
    //! everything more severe is logged; more verbose levels are dropped.
    static void setMaxLogLevel(int maxLogLevel) {
        if (maxLogLevel < kVerbose || maxLogLevel > kError) {
            std::cerr << "Invalid log level " << maxLogLevel << std::endl;
            return;
        }
        if (maxLogLevel != FileLog::maxLogLevel) {
            i("FileLog", "Max log level set to " + std::to_string(maxLogLevel));
        }
        FileLog::maxLogLevel = maxLogLevel;
    }

    //! false = the lines go to the console only, no file is written.
    static void setToFile(bool on) { toFile = on; }

    //! false = nothing goes to the console: where that is no terminal a system may store it (the lines name rows).
    static void setToConsole(bool on) { toConsole = on; }

    static int getMaxLogLevel() {
        return maxLogLevel;
    }

    static std::string logLevelToString(int logLevel) {
        switch (logLevel) {
            case kVerbose: return "VERBOSE";
            case kDebug: return "DEBUG";
            case kInfo: return "INFO";
            case kWarn: return "WARN";
            case kError: return "ERROR";
            default: return "UNKNOWN";
        }
    }

    static void writeToFile(int logLevel, const std::string &tag, const std::string &message) {
        if (!toFile) return;
        std::ofstream logFile(FileUtil::pathOf(LOG_FILENAME), std::ios::app);
        if (!logFile) {
            std::cerr << "Error: Could not open log file" << std::endl;
            return;
        }

        std::string timeStamp = dateTimeFormatter();
        std::string logLevelString = logLevelToString(logLevel);
        logFile << timeStamp << " " << logLevelString << " " << tag << ": " << message << std::endl;
        if (logFile.tellp() <= kMaxRunningBytes) return;
        logFile.close();
        trimRunningLog();
    }

    //! Log a message with the given tag in the VERBOSE log level
    static void v(const std::string &tag, const std::string &message) {
        if (!logIsEnabled) return;
        if (kVerbose < maxLogLevel) return;
        if (toConsole) std::cout << "VERBOSE " << tag << ": " << message << std::endl;
        if (!isInitialized) return;
        writeToFile(kVerbose, tag, message);
    }

    //! Log a message with the given tag in the DEBUG log level
    static void d(const std::string &tag, const std::string &message) {
        if (!logIsEnabled) return;
        if (kDebug < maxLogLevel) return;
        if (toConsole) std::cout << "DEBUG " << tag << ": " << message << std::endl;
        if (!isInitialized) return;
        writeToFile(kDebug, tag, message);
    }

    //! Log a message with the given tag in the INFO log level
    static void i(const std::string &tag, const std::string &message) {
        if (!logIsEnabled) return;
        if (kInfo < maxLogLevel) return;
        if (toConsole) std::cout << "INFO " << tag << ": " << message << std::endl;
        if (!isInitialized) return;
        writeToFile(kInfo, tag, "Info: " + message);
    }

    //! Log a message with the given tag in the WARN log level
    static void w(const std::string &tag, const std::string &message) {
        if (!logIsEnabled) return;
        if (kWarn < maxLogLevel) return;
        if (toConsole) std::cerr << "WARNING " << tag << ": " << message << std::endl;
        if (!isInitialized) return;
        writeToFile(kWarn, tag, "Warning: " + message);
    }

    //! Log a message with the given tag in the ERROR log level
    static void e(const std::string &tag, const std::string &message) {
        if (!logIsEnabled) return;
        if (kError < maxLogLevel) return;
        if (toConsole) std::cerr << "ERROR " << tag << ": " << message << std::endl;
        if (!isInitialized) return;
        writeToFile(kError, tag, "Error: " + message);
    }


};


#endif //NF_TX_CORE_FILELOG_H
