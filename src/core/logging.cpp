/**
 * @file        core/logging.cpp
 * @brief       Logging infrastructure implementation
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include <spdlog/details/log_msg_buffer.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/platform/env.h>

#if REX_PLATFORM_WIN32
#include <spdlog/sinks/msvc_sink.h>
#else
#include <spdlog/sinks/stdout_sinks.h>
#endif

REXCVAR_DEFINE_STRING(log_level, "info", "Log",
                      "Global log level: trace, debug, info, warn, error, critical, off")
    .allowed({"trace", "debug", "info", "warn", "error", "critical", "off"});

REXCVAR_DEFINE_STRING(log_file, "", "Log", "Log file path (empty = auto sequential naming)");

REXCVAR_DEFINE_BOOL(log_verbose, false, "Log", "Enable verbose logging (sets level to trace)")
    .debug_only();

REXCVAR_DEFINE_BOOL(log_noisy, false, "Log", "Enable noisy/high-frequency log macros");

REXCVAR_DEFINE_INT32(log_flush_interval, 0, "Log", "Periodic flush interval in seconds (0 = off)")
    .range(0, 60)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(log_max_file_size_mb, 5, "Log", "Max log file size in MB before rotation")
    .range(1, 100)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(log_max_files, 20, "Log", "Max number of rotated log files to keep")
    .range(1, 100)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(log_async, true, "Log",
                    "Write the log file on a background thread (false = write each line on the "
                    "thread that logs it)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(log_test_write_delay_ms, 0, "Log",
                     "For tests: each write of a line to the log file takes this many extra "
                     "milliseconds (imitates a slow disk)")
    .range(0, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(log_test_error_after_lines, 0, "Log",
                     "For tests: log one error-level line after this many lines went to the "
                     "background log file writer (0 = off)")
    .range(0, 100000000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex {

namespace {

// ==========================================================================
// Background log file writer
// ==========================================================================
//
// The file sink wrapped so that the thread that logs a line only copies it
// (a log_msg_buffer keeps the logged time, thread id, level and text) into a
// bounded queue; one worker thread formats it through the rotating file sink,
// writes it and flushes. Lines reach the file in the order they were queued,
// with the time they were logged. Everything else (the debugger sink, the
// console sink, the in-game capture sink) stays on the logging thread.
//
// Drain: a line at error level or above waits, in the logging call, until it
// and everything queued before it is written and flushed (bounded by
// kDrainTimeout, so a dead disk cannot hang the caller for ever). FlushLogging
// drains the same way; every hard exit calls it before std::_Exit.
//
// Not async-signal-safe (neither was the synchronous sink: it locks a mutex,
// formats into heap memory and calls fwrite): the queue copy may allocate, and
// the waits use a std::mutex and std::condition_variable. A fault handler that
// logs from a synchronous signal (the POSIX stuck-thread report) only waits for
// the worker thread, which is not the faulting thread; the one case that would
// deadlock is a fault raised inside this writer's own locked section, which
// deadlocked the same way before (the file sink's own mutex).

// At most this many lines wait for the worker; a logging thread that finds the
// queue full waits for room (nothing is dropped). A line costs about 300 bytes
// here plus any text beyond 250 characters, so the bound is about 2.5 MB. A whole
// two-minute race logs about 1400 lines and start-up a few hundred at once.
constexpr size_t kFileWriterQueueLines = 8192;
constexpr auto kDrainTimeout = std::chrono::milliseconds(2000);

// True while this thread is inside the writer's locked section (or waiting on
// it), so a fault handler on the same thread does not try to drain into itself.
thread_local bool t_in_file_writer = false;

struct InFileWriter {
  bool prev;
  InFileWriter() : prev(t_in_file_writer) { t_in_file_writer = true; }
  ~InFileWriter() { t_in_file_writer = prev; }
};

// State shared with the worker thread. Held by shared_ptr from both sides, so a
// worker stuck in a write on a dead disk can be detached at shutdown without
// touching freed memory.
struct FileWriterState {
  spdlog::sink_ptr inner;
  std::chrono::milliseconds write_delay{0};
  std::atomic<int> flush_level{static_cast<int>(spdlog::level::info)};

  std::mutex mu;
  std::condition_variable work_cv;   // worker: a line queued, or stop
  std::condition_variable space_cv;  // logging threads: room in the queue
  std::condition_variable done_cv;   // drainers: lines written and flushed
  std::deque<spdlog::details::log_msg_buffer> queue;
  uint64_t queued = 0;   // lines ever put in the queue
  uint64_t written = 0;  // lines the worker has passed to the inner sink
  uint64_t flushed = 0;  // `written` as of the last finished inner flush
  bool stop = false;
  bool worker_running = false;
  bool reported_error = false;

  // The one step that writes a line to the file (both modes).
  void Write(const spdlog::details::log_msg& msg) {
    if (write_delay.count() > 0)
      std::this_thread::sleep_for(write_delay);
    inner->log(msg);
  }

  void ReportError(const char* what) {
    // The worker has no logger to report to; say it once on stderr, as
    // spdlog's default error handler does.
    if (reported_error)
      return;
    reported_error = true;
    std::fprintf(stderr, "[log file writer] %s\n", what);
  }

  static void WorkerLoop(std::shared_ptr<FileWriterState> s) {
    t_in_file_writer = true;  // a fault here must not drain into itself
    std::unique_lock lk(s->mu);
    for (;;) {
      s->work_cv.wait(lk, [&] { return !s->queue.empty() || s->stop; });
      if (s->queue.empty())
        break;  // stop, and nothing left
      spdlog::details::log_msg_buffer msg(std::move(s->queue.front()));
      s->queue.pop_front();
      s->space_cv.notify_all();
      lk.unlock();
      try {
        s->Write(msg);
      } catch (const std::exception& e) {
        std::lock_guard g(s->mu);
        s->ReportError(e.what());
      } catch (...) {
        std::lock_guard g(s->mu);
        s->ReportError("unknown error writing a line");
      }
      const bool flush_line =
          msg.level != spdlog::level::off &&
          static_cast<int>(msg.level) >= s->flush_level.load(std::memory_order_relaxed);
      lk.lock();
      ++s->written;
      // Flush after each line at the flush level (what the synchronous logger
      // did) and whenever the queue runs dry, so nothing waits in the stdio
      // buffer once the worker has caught up.
      if (flush_line || s->queue.empty()) {
        const uint64_t upto = s->written;
        lk.unlock();
        try {
          s->inner->flush();
        } catch (...) {
          std::lock_guard g(s->mu);
          s->ReportError("error flushing the log file");
        }
        lk.lock();
        s->flushed = upto;
      }
      s->done_cv.notify_all();
    }
    s->worker_running = false;
    s->done_cv.notify_all();
    s->space_cv.notify_all();
  }
};

class FileWriterSink final : public spdlog::sinks::sink {
 public:
  FileWriterSink(spdlog::sink_ptr inner, bool async, int write_delay_ms,
                 spdlog::level::level_enum flush_level, uint64_t test_error_after_lines)
      : s_(std::make_shared<FileWriterState>()),
        async_(async),
        test_error_after_(test_error_after_lines) {
    s_->inner = std::move(inner);
    s_->write_delay = std::chrono::milliseconds(write_delay_ms);
    s_->flush_level.store(static_cast<int>(flush_level));
    if (async_) {
      s_->worker_running = true;
      worker_ = std::thread(&FileWriterState::WorkerLoop, s_);
    }
  }

  ~FileWriterSink() override { Stop(); }

  void log(const spdlog::details::log_msg& msg) override {
    if (!async_) {
      // log_async = false with a test delay: today's write on this thread.
      s_->Write(msg);
      return;
    }
    bool fire_test_error = false;
    {
      InFileWriter guard;
      std::unique_lock lk(s_->mu);
      s_->space_cv.wait(
          lk, [&] { return s_->queue.size() < kFileWriterQueueLines || !s_->worker_running; });
      if (!s_->worker_running) {
        // After Stop (shutdown): write here, as the synchronous sink did.
        lk.unlock();
        WriteDirect(msg);
        return;
      }
      s_->queue.emplace_back(msg);
      const uint64_t ticket = ++s_->queued;
      s_->work_cv.notify_one();
      if (msg.level >= spdlog::level::err && msg.level != spdlog::level::off) {
        // Errors are what a crash log is for: this line and every line before
        // it are on disk when the logging call returns.
        s_->done_cv.wait_for(lk, kDrainTimeout,
                             [&] { return s_->flushed >= ticket || !s_->worker_running; });
      }
      if (test_error_after_ != 0 && ++test_lines_ == test_error_after_)
        fire_test_error = true;
    }
    if (fire_test_error) {
      REXLOG_ERROR("log test: error-level line after {} lines (log_test_error_after_lines)",
                   test_error_after_);
    }
  }

  // Called by the logger after each line at the flush level. In async mode the
  // worker flushes by the same rule, so there is nothing to do here (a wait
  // would put the disk back on the logging thread); FlushLogging drains.
  void flush() override {
    if (!async_)
      s_->inner->flush();
  }

  void set_pattern(const std::string& pattern) override { s_->inner->set_pattern(pattern); }

  void set_formatter(std::unique_ptr<spdlog::formatter> sink_formatter) override {
    s_->inner->set_formatter(std::move(sink_formatter));
  }

  void set_flush_level(spdlog::level::level_enum level) {
    s_->flush_level.store(static_cast<int>(level), std::memory_order_relaxed);
  }

  // Block until every line queued before this call is written and flushed, or
  // the timeout passes. Returns true if drained.
  bool Drain(std::chrono::milliseconds timeout) {
    if (!async_) {
      s_->inner->flush();
      return true;
    }
    InFileWriter guard;
    std::unique_lock lk(s_->mu);
    if (!s_->worker_running)
      return true;
    const uint64_t ticket = s_->queued;
    return s_->done_cv.wait_for(lk, timeout,
                                [&] { return s_->flushed >= ticket || !s_->worker_running; });
  }

  // Drain, then stop and join the worker. A worker that did not drain in time
  // (stuck in a write) is detached; it owns its share of the state. Lines
  // logged afterwards are written on the logging thread.
  void Stop() {
    if (!async_)
      return;
    const bool drained = Drain(kDrainTimeout);
    {
      std::lock_guard lk(s_->mu);
      s_->stop = true;
    }
    s_->work_cv.notify_all();
    if (worker_.joinable()) {
      if (drained && worker_.get_id() != std::this_thread::get_id())
        worker_.join();
      else
        worker_.detach();
    }
  }

 private:
  void WriteDirect(const spdlog::details::log_msg& msg) {
    s_->Write(msg);
    if (msg.level != spdlog::level::off &&
        static_cast<int>(msg.level) >= s_->flush_level.load(std::memory_order_relaxed))
      s_->inner->flush();
  }

  std::shared_ptr<FileWriterState> s_;
  const bool async_;
  const uint64_t test_error_after_;
  uint64_t test_lines_ = 0;  // under s_->mu
  std::thread worker_;
};

std::vector<LogCategoryEntry> g_registry;
spdlog::sink_ptr g_console_sink;
spdlog::sink_ptr g_file_sink;
spdlog::sink_ptr g_early_sink;
std::vector<spdlog::sink_ptr> g_extra_sinks;
// The file sink when it is wrapped by the writer (log_async, or a test write
// delay); g_file_sink then points at the same object. The raw pointer is for
// fault handlers, which must not take g_mutex.
std::shared_ptr<FileWriterSink> g_file_writer;
std::atomic<FileWriterSink*> g_file_writer_raw{nullptr};

// abort() ends the process without a word to anybody: a failed assert,
// FatalError, an uncaught C++ exception (std::terminate) and the C library's own
// aborts all come this way, and none of them logs at error level first. With the
// synchronous sink every line was already on disk; with the background writer
// the last few may still be queued, so SIGABRT drains them (2026-12-21). The
// handler returns and abort() carries on (both the Microsoft and the GNU C
// library end the process after a SIGABRT handler returns); a handler that was
// there before is called first. Not async-signal-safe, like every other way a
// fault reaches the log here; abort() raises the signal on the calling thread,
// so the wait is for the writer's thread, and a thread that aborts inside the
// writer itself is skipped (see FlushLoggingFromFaultHandler).
void (*g_prev_abort_handler)(int) = SIG_DFL;

void DrainLogOnAbort(int sig) {
  void (*prev)(int) = g_prev_abort_handler;
  if (prev != SIG_DFL && prev != SIG_IGN && prev != SIG_ERR && prev != &DrainLogOnAbort)
    prev(sig);
  rex::FlushLoggingFromFaultHandler();
}

void InstallAbortDrain() {
  static std::atomic<bool> installed{false};
  if (installed.exchange(true))
    return;
  void (*prev)(int) = std::signal(SIGABRT, &DrainLogOnAbort);
  if (prev != SIG_ERR)
    g_prev_abort_handler = prev;
}
bool g_early_initialized = false;
bool g_initialized = false;
std::mutex g_mutex;
LogConfig g_config;

std::filesystem::path NextSequentialLogPath(const std::filesystem::path& logs_dir,
                                            std::string_view app_name) {
  std::filesystem::create_directories(logs_dir);

  int max_seq = 0;
  std::string prefix = std::string(app_name) + "_";
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(logs_dir, ec)) {
    if (!entry.is_regular_file())
      continue;
    auto stem = entry.path().stem().string();
    if (stem.starts_with(prefix)) {
      auto num_str = stem.substr(prefix.size());
      int num = 0;
      auto [ptr, parse_ec] = std::from_chars(num_str.data(), num_str.data() + num_str.size(), num);
      if (parse_ec == std::errc() && ptr == num_str.data() + num_str.size())
        max_seq = std::max(max_seq, num);
    }
  }

  return logs_dir / fmt::format("{}_{:03d}.log", app_name, max_seq + 1);
}

std::vector<spdlog::sink_ptr> BuildDefaultSinks() {
  std::vector<spdlog::sink_ptr> sinks;
  if (g_early_sink)
    sinks.push_back(g_early_sink);
  if (g_console_sink)
    sinks.push_back(g_console_sink);
  if (g_file_sink)
    sinks.push_back(g_file_sink);
  for (auto& s : g_extra_sinks)
    sinks.push_back(s);
  return sinks;
}

// Build sinks for a specific category (handles per-category sinks from config)
std::vector<spdlog::sink_ptr> BuildCategorySinks(const std::string& name) {
  auto it = g_config.category_sinks.find(name);
  if (it != g_config.category_sinks.end()) {
    if (g_config.category_sinks_exclusive) {
      // Replace default sinks entirely
      return it->second;
    }
    // Additive: default sinks + category-specific sinks
    auto sinks = BuildDefaultSinks();
    for (auto& s : it->second)
      sinks.push_back(s);
    return sinks;
  }
  return BuildDefaultSinks();
}

// Resolve per-category level from config, or return default
spdlog::level::level_enum ResolveCategoryLevel(const std::string& name) {
  auto it = g_config.category_levels.find(name);
  if (it != g_config.category_levels.end())
    return it->second;
  return g_config.default_level;
}

// Create a logger and register it
std::shared_ptr<spdlog::logger> CreateCategoryLogger(const std::string& name) {
  auto sinks = BuildCategorySinks(name);
  auto logger = std::make_shared<spdlog::logger>(name, sinks.begin(), sinks.end());
  logger->set_level(ResolveCategoryLevel(name));
  logger->flush_on(g_config.flush_level);
  spdlog::register_logger(logger);
  return logger;
}

}  // namespace

void InitLoggingEarly() {
  std::lock_guard lock(g_mutex);
  if (g_early_initialized || g_initialized)
    return;

#if REX_PLATFORM_WIN32
  auto sink = std::make_shared<spdlog::sinks::msvc_sink_mt>();
#else
  auto sink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
#endif
  sink->set_level(spdlog::level::trace);
  sink->set_pattern("[%l] [%n] %v");
  g_early_sink = sink;

  g_config.default_level = kDefaultLogLevel;

  // Create loggers for any categories already registered during static init
  for (auto& entry : g_registry) {
    if (!entry.name.empty() && !entry.logger)
      entry.logger = CreateCategoryLogger(entry.name);
  }

  // Set default logger to "core" if registered
  for (auto& entry : g_registry) {
    if (entry.name == "core") {
      spdlog::set_default_logger(entry.logger);
      break;
    }
  }
  g_early_initialized = true;
}

void InitLogging(const LogConfig& config) {
  std::lock_guard lock(g_mutex);

  if (g_initialized) {
    g_config = config;
    if (g_file_writer)
      g_file_writer->set_flush_level(config.flush_level);
    for (auto& entry : g_registry) {
      if (!entry.logger)
        continue;
      entry.logger->set_level(ResolveCategoryLevel(entry.name));
      entry.logger->flush_on(config.flush_level);
      if (g_config.category_levels.count(entry.name))
        entry.has_explicit_level = true;
    }
    return;
  }

  g_config = config;

  // Early sink handling:
  //   Windows: the early msvc_sink is the persistent debug channel for GUI
  //     apps and does not conflict with the stdout console sink, so keep it.
  //   Non-Windows: drop the early stdout sink unconditionally so file-only
  //     configs don't leak to stdout and console configs don't duplicate.
#if !REX_PLATFORM_WIN32
  if (g_early_sink) {
    for (auto& entry : g_registry) {
      if (entry.logger)
        std::erase(entry.logger->sinks(), g_early_sink);
    }
    g_early_sink.reset();
  }
#endif

  // Console sink (stdout, colored). Intended for console-subsystem processes.
  if (config.log_to_console) {
    auto sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    sink->set_level(spdlog::level::trace);
    sink->set_pattern(config.console_pattern);
    g_console_sink = sink;
  }

  // File sink (rotating) with sequential naming fallback
  std::string resolved_path;
  if (config.log_file) {
    resolved_path = config.log_file;
  } else if (!config.app_name.empty()) {
    auto log_dir = config.log_dir.empty() ? std::filesystem::current_path() / "logs"
                                          : std::filesystem::path(config.log_dir);
    resolved_path = NextSequentialLogPath(log_dir, config.app_name).string();
  }
  if (!resolved_path.empty()) {
    auto sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
        resolved_path, static_cast<size_t>(REXCVAR_GET(log_max_file_size_mb)) * 1024 * 1024,
        static_cast<size_t>(REXCVAR_GET(log_max_files)), false);
    sink->set_level(spdlog::level::trace);
    sink->set_pattern(config.file_pattern);
    g_file_sink = sink;

    // log_async (default): the file is written on a background thread. Off
    // with no test delay: the rotating sink as it is, on the logging thread.
    const bool async = REXCVAR_GET(log_async);
    const int write_delay_ms = REXCVAR_GET(log_test_write_delay_ms);
    if (async || write_delay_ms > 0) {
      g_file_writer = std::make_shared<FileWriterSink>(
          sink, async, write_delay_ms, config.flush_level,
          static_cast<uint64_t>(REXCVAR_GET(log_test_error_after_lines)));
      g_file_writer->set_level(spdlog::level::trace);
      g_file_sink = g_file_writer;
      g_file_writer_raw.store(g_file_writer.get(), std::memory_order_release);
      if (async)
        InstallAbortDrain();
    }
  }

  g_extra_sinks = config.extra_sinks;

  // Rebuild all loggers with new sinks
  for (auto& entry : g_registry) {
    if (entry.name.empty())
      continue;
    if (entry.logger)
      spdlog::drop(entry.name);
    entry.logger = CreateCategoryLogger(entry.name);
    if (g_config.category_levels.count(entry.name))
      entry.has_explicit_level = true;
  }

  // Set default logger to "core"
  for (auto& entry : g_registry) {
    if (entry.name == "core") {
      spdlog::set_default_logger(entry.logger);
      break;
    }
  }
  g_initialized = true;

  // Periodic flush
  int flush_interval = REXCVAR_GET(log_flush_interval);
  if (flush_interval > 0)
    spdlog::flush_every(std::chrono::seconds(flush_interval));
}

void InitLogging(const char* log_file, spdlog::level::level_enum level) {
  LogConfig config;
  config.log_file = log_file;
  config.default_level = level;
  InitLogging(config);
}

void ShutdownLogging() {
  std::lock_guard lock(g_mutex);
  if (!g_initialized && !g_early_initialized)
    return;

  for (auto& entry : g_registry)
    if (entry.logger)
      entry.logger->flush();

  // Drain the background file writer and join its thread. A logger still held
  // elsewhere keeps the sink alive; its lines are then written on the calling
  // thread.
  g_file_writer_raw.store(nullptr, std::memory_order_release);
  if (g_file_writer) {
    g_file_writer->Stop();
    g_file_writer.reset();
  }

  spdlog::shutdown();
  g_registry.clear();
  g_console_sink.reset();
  g_file_sink.reset();
  g_early_sink.reset();
  g_extra_sinks.clear();
  g_initialized = false;
  g_early_initialized = false;
}

void FlushLogging() {
  std::shared_ptr<FileWriterSink> writer;
  {
    std::lock_guard lock(g_mutex);
    for (auto& entry : g_registry)
      if (entry.logger)
        entry.logger->flush();
    writer = g_file_writer;
  }
  // Outside g_mutex: this can wait for the disk (at most kDrainTimeout).
  if (writer)
    writer->Drain(kDrainTimeout);
}

void FlushLoggingFromFaultHandler() {
  // No g_mutex (the faulting thread may hold it) and nothing freed: only the
  // writer, through its raw pointer. Skipped on a thread that faulted inside
  // the writer itself, which would wait on itself.
  if (t_in_file_writer)
    return;
  if (FileWriterSink* writer = g_file_writer_raw.load(std::memory_order_acquire))
    writer->Drain(kDrainTimeout);
}

LogCategoryId RegisterLogCategory(const char* name) {
  std::lock_guard lock(g_mutex);

  // Check for duplicates
  for (size_t i = 0; i < g_registry.size(); ++i) {
    if (g_registry[i].name == name) {
      return LogCategoryId{static_cast<uint16_t>(i)};
    }
  }

  uint16_t id = static_cast<uint16_t>(g_registry.size());
  LogCategoryEntry entry;
  entry.name = name;
  if (g_initialized || g_early_initialized) {
    entry.logger = CreateCategoryLogger(name);
  }
  g_registry.push_back(std::move(entry));
  return LogCategoryId{id};
}

LogCategoryId RegisterLogSubcategory(const char* name, LogCategoryId parent) {
  std::lock_guard lock(g_mutex);

  std::string parent_name;
  if (parent.id < g_registry.size())
    parent_name = g_registry[parent.id].name;
  std::string full_name = parent_name + "." + name;

  for (size_t i = 0; i < g_registry.size(); ++i) {
    if (g_registry[i].name == full_name)
      return LogCategoryId{static_cast<uint16_t>(i)};
  }

  uint16_t id = static_cast<uint16_t>(g_registry.size());
  LogCategoryEntry entry;
  entry.name = full_name;
  entry.parent = parent;
  if (g_initialized || g_early_initialized) {
    entry.logger = CreateCategoryLogger(full_name);
    if (g_config.category_levels.count(full_name))
      entry.has_explicit_level = true;
  }
  g_registry.push_back(std::move(entry));
  return LogCategoryId{id};
}

std::optional<LogCategoryId> FindCategory(const std::string& name) {
  std::lock_guard lock(g_mutex);
  for (size_t i = 0; i < g_registry.size(); ++i) {
    if (g_registry[i].name == name) {
      return LogCategoryId{static_cast<uint16_t>(i)};
    }
  }
  return std::nullopt;
}

std::span<const LogCategoryEntry> GetAllCategories() {
  // No lock: only safe to call from main thread or after init.
  return {g_registry.data(), g_registry.size()};
}

spdlog::logger* GetLoggerRaw(LogCategoryId category) {
  if (!g_initialized && !g_early_initialized)
    InitLoggingEarly();
  if (category.id < g_registry.size()) {
    return g_registry[category.id].logger.get();
  }
  return nullptr;
}

std::shared_ptr<spdlog::logger> GetLogger(LogCategoryId category) {
  if (!g_initialized && !g_early_initialized)
    InitLoggingEarly();
  if (category.id < g_registry.size()) {
    return g_registry[category.id].logger;
  }
  return nullptr;
}

std::shared_ptr<spdlog::logger> GetLogger() {
  return GetLogger(rex::log::core());
}

void SetCategoryLevel(LogCategoryId category, spdlog::level::level_enum level) {
  if (category.id < g_registry.size()) {
    if (auto& logger = g_registry[category.id].logger) {
      logger->set_level(level);
    }
  }
}

void SetAllLevels(spdlog::level::level_enum level) {
  for (auto& entry : g_registry) {
    if (entry.logger)
      entry.logger->set_level(level);
  }
}

void SetRootLevel(LogCategoryId root, spdlog::level::level_enum level) {
  SetCategoryLevel(root, level);
  for (auto& entry : g_registry) {
    if (entry.parent.has_value() && entry.parent->id == root.id && !entry.has_explicit_level &&
        entry.logger)
      entry.logger->set_level(level);
  }
}

void RegisterLogLevelCallback() {
  rex::cvar::RegisterChangeCallback("log_level", [](std::string_view, std::string_view value) {
    if (auto level = ParseLogLevel(std::string(value))) {
      for (size_t i = 0; i < g_registry.size(); ++i) {
        auto& entry = g_registry[i];
        if (!entry.parent.has_value() && entry.logger && !entry.has_explicit_level)
          SetRootLevel(LogCategoryId{static_cast<uint16_t>(i)}, *level);
      }
    }
  });
}

void AddSink(spdlog::sink_ptr sink) {
  std::lock_guard lock(g_mutex);
  g_extra_sinks.push_back(sink);
  for (auto& entry : g_registry) {
    if (entry.logger)
      entry.logger->sinks().push_back(sink);
  }
}

void AddSink(LogCategoryId category, spdlog::sink_ptr sink) {
  std::lock_guard lock(g_mutex);
  if (category.id < g_registry.size()) {
    if (auto& logger = g_registry[category.id].logger) {
      logger->sinks().push_back(sink);
    }
  }
}

void RemoveSink(spdlog::sink_ptr sink) {
  std::lock_guard lock(g_mutex);
  std::erase(g_extra_sinks, sink);
  for (auto& entry : g_registry) {
    if (entry.logger)
      std::erase(entry.logger->sinks(), sink);
  }
}

void RemoveSink(LogCategoryId category, spdlog::sink_ptr sink) {
  std::lock_guard lock(g_mutex);
  if (category.id < g_registry.size()) {
    if (auto& logger = g_registry[category.id].logger) {
      std::erase(logger->sinks(), sink);
    }
  }
}

void ReplaceConsoleSink(spdlog::sink_ptr sink) {
  std::lock_guard lock(g_mutex);
  for (auto& entry : g_registry) {
    if (!entry.logger)
      continue;
    auto& sinks = entry.logger->sinks();
    if (g_console_sink)
      std::erase(sinks, g_console_sink);
    if (sink)
      sinks.push_back(sink);
  }
  g_console_sink = sink;
}

void SetConsolePattern(const std::string& pattern) {
  if (g_console_sink)
    g_console_sink->set_pattern(pattern);
}

void SetFilePattern(const std::string& pattern) {
  if (g_file_sink)
    g_file_sink->set_pattern(pattern);
}

// ==========================================================================
// CLI Helpers
// ==========================================================================

std::optional<spdlog::level::level_enum> ParseLogLevel(const std::string& level_str) {
  static const std::unordered_map<std::string, spdlog::level::level_enum> level_map = {
      {"trace", spdlog::level::trace},  {"debug", spdlog::level::debug},
      {"info", spdlog::level::info},    {"warn", spdlog::level::warn},
      {"warning", spdlog::level::warn}, {"error", spdlog::level::err},
      {"err", spdlog::level::err},      {"critical", spdlog::level::critical},
      {"off", spdlog::level::off},
  };

  std::string lower = level_str;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return std::tolower(c); });

  auto it = level_map.find(lower);
  if (it != level_map.end())
    return it->second;
  return std::nullopt;
}

spdlog::level::level_enum ParseLogLevelOr(const std::string& level_str,
                                          spdlog::level::level_enum default_level) {
  return ParseLogLevel(level_str).value_or(default_level);
}

LogConfig BuildLogConfig(const char* log_file, const std::string& cli_level,
                         const std::map<std::string, std::string>& category_levels) {
  LogConfig config;
  config.log_file = log_file;

  // Build-type default
  config.default_level = kDefaultLogLevel;

  // Environment variable
  if (auto env_level = rex::platform::env::get("REX_LOG_LEVEL")) {
    if (auto level = ParseLogLevel(*env_level))
      config.default_level = *level;
  } else if (auto env_level2 = rex::platform::env::get("SPDLOG_LEVEL")) {
    if (auto level = ParseLogLevel(*env_level2))
      config.default_level = *level;
  }

  // CLI global level overrides environment
  if (!cli_level.empty()) {
    if (auto level = ParseLogLevel(cli_level))
      config.default_level = *level;
  }

  // Per-category CLI levels (string-keyed)
  for (const auto& [cat_name, level_str] : category_levels) {
    if (level_str.empty())
      continue;
    if (auto level = ParseLogLevel(level_str)) {
      config.category_levels[cat_name] = *level;
    }
  }

  return config;
}

std::map<std::string, std::string> ParseCategoryLevelsFromConfig(
    const std::filesystem::path& config_path) {
  std::map<std::string, std::string> result;
  if (!std::filesystem::exists(config_path))
    return result;

  std::ifstream file(config_path);
  if (!file)
    return result;

  auto trim = [](std::string_view s) -> std::string_view {
    constexpr const char* kWs = " \t\r\n";
    size_t b = s.find_first_not_of(kWs);
    if (b == std::string_view::npos)
      return {};
    size_t e = s.find_last_not_of(kWs);
    return s.substr(b, e - b + 1);
  };

  // INI: collect `category = level` pairs under the `[log.levels]` section.
  std::string line;
  bool in_levels = false;
  while (std::getline(file, line)) {
    std::string_view sv = trim(line);
    if (sv.empty() || sv.front() == '#' || sv.front() == ';')
      continue;
    if (sv.front() == '[') {
      size_t close = sv.find(']');
      std::string_view sec =
          trim(sv.substr(1, close == std::string_view::npos ? sv.size() - 1 : close - 1));
      in_levels = (sec == "log.levels" || sec == "log_levels");
      continue;
    }
    if (!in_levels)
      continue;
    size_t eq = sv.find('=');
    if (eq == std::string_view::npos)
      continue;
    std::string_view key = trim(sv.substr(0, eq));
    std::string_view val = trim(sv.substr(eq + 1));
    if (val.size() >= 2 && val.front() == '"' && val.back() == '"')
      val = val.substr(1, val.size() - 2);
    if (!key.empty())
      result[std::string(key)] = std::string(val);
  }

  return result;
}

}  // namespace rex
