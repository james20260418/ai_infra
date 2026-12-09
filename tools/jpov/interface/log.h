// JPOV 对外日志 / 断言接口（public log facade）
//
// 为什么 JPOV 需要自己的一套，而不是把 glog 头文件发给用户：
//
//   1. glog 是 JPOV 的实现细节。它的 CHECK/LOG 是**宏**，一旦出现在公开头文件里，
//      用户的每个 TU 都会展开出对 `google::LogMessage` 的引用 —— 于是只有两条路：
//        · 用户自己安装同版本 glog（版本/符号冲突风险、链接负担）；
//        · JPOV 把 glog 的符号导出进自己的 ABI（用户另带一份 glog 就互相 interpose）。
//      两者都违背「拿到 dist、写一行 include 就能编」的目标。
//   2. JPOV_* 宏只依赖本文件 + 一个导出函数，用户的链接命令行里不会多出 -lglog。
//
// 语义与 glog 对齐（用户不需要知道）：
//   · JPOV_CHECK* 失败 / JPOV_LOG_FATAL() → 打印位置与消息后 abort；
//   · 其余级别只记录，不中断。
// 实现里仍然走 glog（见 log.cc），所以 `JPOV::Config::log_file` 的重定向、
// 消息格式、崩溃前落盘行为都保持不变。
//
// 这里**不是**一个日志库：没有 VLOG / PLOG / 日志分文件 / 条件日志的完整矩阵。
// 只暴露公共头文件真正需要的那一小组宏，其余留在实现内部。

#ifndef JPOV_INTERFACE_LOG_H_
#define JPOV_INTERFACE_LOG_H_

#include <ostream>
#include <sstream>
#include <string>

namespace jpov {
namespace internal {

enum class LogSeverity {
  kInfo = 0,
  kWarning = 1,
  kError = 2,
  kFatal = 3,
};

// 初始化 glog（每个进程一次），必须在任何日志/断言之前调用。
// 未初始化时，FATAL/CHECK 只打印一行消息，没有栈帧；初始化后才会输出栈回溯。
// JPOV::Init() 会自动调用；如果调用方已经初始化过 glog，则保留调用方的配置。
void InitLogging();

// 记录一条非致命日志（Info / Warning / Error）。
// file / line 是**调用点**的位置（由宏传入），不是本文件的位置。
void LogNonFatal(LogSeverity severity, const char* file, int line,
                 const std::string& message);

// 记录一条致命日志并终止进程（abort）。[[noreturn]] 让编译器知道调用点不返回，
// 因此 `JPOV_CHECK` 可以安全地出现在需要「条件不成立则必不继续」的位置。
[[noreturn]] void LogFatal(const char* file, int line,
                           const std::string& message);

// 收集一条日志消息；析构时按 severity 分发（致命则 abort）。
// 之所以用「临时对象 + operator<<」而不是函数返回字符串：调用点要能写
//   JPOV_CHECK(x) << "上下文 " << value;
// 且只在失败路径上付出格式化成本。
class LogMessage {
 public:
  LogMessage(LogSeverity severity, const char* file, int line)
      : severity_(severity), file_(file), line_(line) {}

  ~LogMessage();

  LogMessage(const LogMessage&) = delete;
  LogMessage& operator=(const LogMessage&) = delete;

  std::ostream& stream() { return stream_; }

 private:
  LogSeverity severity_;
  const char* file_;
  int line_;
  std::ostringstream stream_;
};

// 把 `ostream&` 转成可丢弃的 void，使 LogMessage 能以三元运算符的第三元出现：
//   condition ? (void)0 : LogMessageVoidify() & LogMessage(...).stream()
// 这是 glog 的既有手法，也是唯一能在表达式里构造临时日志对象的写法。
struct LogMessageVoidify {
  void operator&(std::ostream&) const {}
};

}  // namespace internal
}  // namespace jpov

// ---- 日志 ----

#define JPOV_LOG_INFO()                                                  \
  ::jpov::internal::LogMessage(::jpov::internal::LogSeverity::kInfo,      \
                               __FILE__, __LINE__)                        \
      .stream()

#define JPOV_LOG_WARNING()                                               \
  ::jpov::internal::LogMessage(::jpov::internal::LogSeverity::kWarning,   \
                               __FILE__, __LINE__)                        \
      .stream()

#define JPOV_LOG_ERROR()                                                 \
  ::jpov::internal::LogMessage(::jpov::internal::LogSeverity::kError,     \
                               __FILE__, __LINE__)                        \
      .stream()

#define JPOV_LOG_FATAL()                                                 \
  ::jpov::internal::LogMessage(::jpov::internal::LogSeverity::kFatal,     \
                               __FILE__, __LINE__)                        \
      .stream()

// 条件致命日志：condition 为真才记录并终止。
#define JPOV_LOG_IF_FATAL(condition)                                     \
  !(condition) ? (void)0 : ::jpov::internal::LogMessageVoidify() &        \
                               JPOV_LOG_FATAL()

// ---- 断言 ----
//
// 注意：比较类断言在**失败路径**上会再求值一次 a / b，以便把两个值打进日志。
// 这样可以接受的前提是：JPOV 公共接口里的断言只用于校验参数 / 不变量，
// 不允许出现带副作用的表达式（与 glog 的 CHECK 使用约定一致）。

#define JPOV_CHECK(condition)                                            \
  (condition) ? (void)0 : ::jpov::internal::LogMessageVoidify() &         \
                              JPOV_LOG_FATAL()

#define JPOV_CHECK_OP_(op, a, b, text_a, text_b)                         \
  (a op b) ? (void)0 : ::jpov::internal::LogMessageVoidify() &            \
                           JPOV_LOG_FATAL()                              \
                               << " [" << text_a << "=" << (a) << ", "    \
                               << text_b << "=" << (b) << "]"

#define JPOV_CHECK_EQ(a, b) JPOV_CHECK_OP_(==, a, b, #a, #b)
#define JPOV_CHECK_NE(a, b) JPOV_CHECK_OP_(!=, a, b, #a, #b)
#define JPOV_CHECK_GT(a, b) JPOV_CHECK_OP_(>, a, b, #a, #b)
#define JPOV_CHECK_GE(a, b) JPOV_CHECK_OP_(>=, a, b, #a, #b)
#define JPOV_CHECK_LT(a, b) JPOV_CHECK_OP_(<, a, b, #a, #b)
#define JPOV_CHECK_LE(a, b) JPOV_CHECK_OP_(<=, a, b, #a, #b)

#define JPOV_CHECK_NOTNULL(pointer)                                      \
  JPOV_CHECK((pointer) != nullptr) << " [" #pointer " is null]"

// 仅调试构建生效的断言（对应 glog 的 DCHECK）。NDEBUG 下完全消失，
// 与 glog 行为一致 —— 公共头里只用于「纯性能保护」的索引检查。
#ifdef NDEBUG
#define JPOV_DCHECK(condition) (void)0
#define JPOV_DCHECK_EQ(a, b) (void)0
#define JPOV_DCHECK_NE(a, b) (void)0
#define JPOV_DCHECK_GT(a, b) (void)0
#define JPOV_DCHECK_GE(a, b) (void)0
#define JPOV_DCHECK_LT(a, b) (void)0
#define JPOV_DCHECK_LE(a, b) (void)0
#else
#define JPOV_DCHECK(condition) JPOV_CHECK(condition)
#define JPOV_DCHECK_EQ(a, b) JPOV_CHECK_EQ(a, b)
#define JPOV_DCHECK_NE(a, b) JPOV_CHECK_NE(a, b)
#define JPOV_DCHECK_GT(a, b) JPOV_CHECK_GT(a, b)
#define JPOV_DCHECK_GE(a, b) JPOV_CHECK_GE(a, b)
#define JPOV_DCHECK_LT(a, b) JPOV_CHECK_LT(a, b)
#define JPOV_DCHECK_LE(a, b) JPOV_CHECK_LE(a, b)
#endif

#endif  // JPOV_INTERFACE_LOG_H_
