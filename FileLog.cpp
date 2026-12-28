
#include "FileLog.h"

// Define static members
bool FileLog::logIsEnabled = true;
bool FileLog::isInitialized = false;
std::string FileLog::LOG_FILENAME = "CDCsvParser.log";
int FileLog::maxLogLevel = FileLog::kVerbose;
bool FileLog::toFile = true;
bool FileLog::toConsole = true;
