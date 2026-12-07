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
  google::LogMessage log_message(file, line, google::GLOG_FATAL);
  log_message.stream() << message;
  // google::LogMessage 在析构时会 abort，但这里显式先 flush + abort：
  // 一是保证 [[noreturn]] 语义，二是避免编译器把后面的代码当作可达。
  log_message.Flush();
  std::abort();
}

}  // namespace internal
}  // namespace jpov
