// log.h - app-wide file logger.
#pragma once

#include <string>

namespace hr::log {
    // level is a short plain tag, e.g. "INFO", "WARN", "ERROR" - kept as a
    // free-form string rather than an enum so call sites stay readable.
    void write(const char *level, const std::string &message);

    inline void info(const std::string &message)  { write("INFO", message); }
    inline void warn(const std::string &message)  { write("WARN", message); }
    inline void error(const std::string &message) { write("ERROR", message); }
}

// Old names, for branches that still call HrLog::Info(...) etc. Nothing in this tree uses them; delete once no
// open branch does. (A namespace alias would not work: the function names changed case.)
namespace HrLog {
    inline void Write(const char *level, const std::string &message) { hr::log::write(level, message); }
    inline void Info(const std::string &message)  { hr::log::info(message); }
    inline void Warn(const std::string &message)  { hr::log::warn(message); }
    inline void Error(const std::string &message) { hr::log::error(message); }
}
