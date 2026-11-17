// Project Nuclidean Source File
#include "logging.h"
#include "common.h"
#include "types.h"

#include<iostream>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <tuple>

#ifdef NC_OS_ANDROID
#include <android/log.h>
#endif

namespace nc::logging 
{


//==============================================================================
static LoggingFunction PLAIN_STDOUT_WRITER = [](const std::string& message, const LoggingContext& ctx) 
{
    (void)ctx;
    std::cout << message << std::endl;
};

//==============================================================================
static LoggingFunction IMPORTANT_STDERR_WRITER = [](const std::string& message, const LoggingContext& ctx)
{
    const char* const heading = ctx.severity == LoggingSeverity::error ? "!ERROR" : "Warning";
    std::cerr << heading << ": \"" << message << "\" in " << ctx.file_name<< ", ln." << ctx.line_number << std::endl;
};

#if defined(NC_OS_ANDROID)

// All android logs must use this tag so that our logs are observable via `adb logcat -s Nuclidean`
static const cstr ANDROID_LOGCAT_TAG = "Nuclidean";

//==============================================================================
// std::cout/std::cerr go nowhere on Android - logcat is the only place the output is observable (adb logcat -s Nuclidean).
static LoggingFunction ANDROID_LOGCAT_MESSAGE_WRITER = [](const std::string& message, const LoggingContext&)
{
    __android_log_print(ANDROID_LOG_INFO, ANDROID_LOGCAT_TAG, "%s", message.c_str());
};

//==============================================================================
static LoggingFunction ANDROID_LOGCAT_IMPORTANT_WRITER = [](const std::string& message, const LoggingContext& ctx)
{
    const bool is_error = (ctx.severity == LoggingSeverity::error);
    __android_log_print
    (
        (is_error ? ANDROID_LOG_ERROR : ANDROID_LOG_WARN), 
        ANDROID_LOGCAT_TAG, "%s: \"%s\" in %s, ln.%s",
        (is_error ? "!ERROR" : "Warning"), message.c_str(), ctx.file_name, ctx.line_number
    );
};
#endif



class Logger 
{
  public:
    Logger(std::initializer_list<std::pair<LoggingSeverity, const LoggingFunction&>> to_register) 
    {
        for (auto& kv : to_register) {
            this->register_logging_output(kv.first, kv.second);
        }
    }


    //==============================================================================
    void log_message(const LoggingSeverity severity, const std::string& message, const LoggingContext& ctx) 
    {
        auto bucket = registered_logging_functions.find(severity);
        if (bucket == registered_logging_functions.end())
            return;
        LoggingContext context(ctx);
        context.severity = severity;

        for (auto& f : bucket->second) {
            (*f)(message, context);
        }
    }

    //==============================================================================
    void register_logging_output(LoggingSeverity severity, const LoggingFunction& output)
    {
        registered_logging_functions[severity].push_back(&output);
    }

    //==============================================================================
    void unregister_logging_output(LoggingSeverity severity, const LoggingFunction& output)
    {
        auto& functions = registered_logging_functions[severity];
        functions.erase(std::find(functions.begin(), functions.end(), &output));
    }
        

  private:
    std::unordered_map<LoggingSeverity, std::vector<const LoggingFunction*>> registered_logging_functions;

};

static Logger DefaultLogger = Logger
{
    { LoggingSeverity::message, PLAIN_STDOUT_WRITER },
    { LoggingSeverity::warning, IMPORTANT_STDERR_WRITER },
    { LoggingSeverity::error, IMPORTANT_STDERR_WRITER }
#if defined(__ANDROID__)
    // Both destinations stay registered: logcat is what adb shows, stdout is still where a redirected run (e.g. SDL stdout capture) lands.
    , { LoggingSeverity::message, ANDROID_LOGCAT_MESSAGE_WRITER }
    , { LoggingSeverity::warning, ANDROID_LOGCAT_IMPORTANT_WRITER }
    , { LoggingSeverity::error,   ANDROID_LOGCAT_IMPORTANT_WRITER }
#endif
};




//==============================================================================
void log_message_impl(const LoggingSeverity severity, const std::string& message, const LoggingContext &ctx)
{
    DefaultLogger.log_message(severity, message, ctx);
}

//==============================================================================
void register_logging_output(const LoggingSeverity severity, const LoggingFunction& output)
{
    DefaultLogger.register_logging_output(severity, output);
}

//==============================================================================
void unregister_logging_output(const LoggingSeverity severity, const LoggingFunction& output)
{
    DefaultLogger.unregister_logging_output(severity, output);
}


}
