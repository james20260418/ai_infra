// JPOV 公共日志接口的实现 —— glog 在这里，且只在这里。
//
// 公共头（interface/log.h）只声明一个记录函数和一个致命函数；把 glog 的
// 头文件与符号限制在本 TU 内，是「glog 降级为实现细节」的落点：
//   · 用户的 TU 不会展开任何 glog 宏；
//   · 用户的链接命令不会出现 -lglog（符号由 libjpov 提供）。
//
// 仍然使用 google::LogMessage（而不是 std::cerr）是为了保持既有行为：
// `JPOV::Config::log_file` 的 stderr 重定向、崩溃前落盘、消息前缀格式都不变。

#include "tools/jpov/interface/log.h"

#include <cstdlib>
#include <mutex>

#include <glog/logging.h>

namespace jpov {
namespace internal {
namespace {

google::LogSeverity ToGlogSeverity(LogSeverity severity) {
  switch (severity) {
    case LogSeverity::kInfo:
      return google::GLOG_INFO;
    case LogSeverity::kWarning:
      return google::GLOG_WARNING;
    case LogSeverity::kError:
      return google::GLOG_ERROR;
    case LogSeverity::kFatal:
      return google::GLOG_FATAL;
  }
  // 防御：枚举被扩展时不要让静默走 GLOG_INFO。
  return google::GLOG_FATAL;
}

}  // namespace

void InitLogging() {
    static std::once_flag once;
    std::call_once(once, [] {
        if (!google::IsGoogleLoggingInitialized()) {
            // JPOV 自己把 stderr 重定向到 jpov_debug.log；glog 只需要写 stderr，
            // 不要另外在 /tmp 建日志文件。
            FLAGS_logtostderr = true;
            google::InitGoogleLogging("jpov");
#if !defined(_WIN32)
            // Linux 没有 JPOV 自己的未捕获异常 filter（Windows 有
            // JpovUnhandledExceptionFilter）。装 glog 的信号处理器，
            // 让 SIGSEGV/SIGFPE/SIGBUS 也把栈写进 stderr（= jpov_debug.log）。
            google::InstallFailureSignalHandler();
#endif
        }
    });
}

LogMessage::~LogMessage() {
  const std::string message = stream_.str();
  if (severity_ == LogSeverity::kFatal) {
    LogFatal(file_, line_, message);
  } else {
    LogNonFatal(severity_, file_, line_, message);
  }
}

void LogNonFatal(LogSeverity severity, const char* file, int line,
                 const std::string& message) {
  google::LogMessage log_message(file, line, ToGlogSeverity(severity));
  log_message.stream() << message;
  // 析构负责 flush。
}

void LogFatal(const char* file, int line, const std::string& message) {
  {
    google::LogMessage log_message(file, line, google::GLOG_FATAL);
    log_message.stream() << message;
    // 让析构走 glog 的 Fail()：flush + 栈回溯 + abort。
    // 之前显式 Flush()+abort() 会跳过析构，栈回溯永远打不出来。
  }
  // 理论上不可达（上面的析构会 abort）；只为满足 [[noreturn]] 的静态语义。
  std::abort();
}

}  // namespace internal
}  // namespace jpov
