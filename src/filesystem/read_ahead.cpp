/**
 * @file        read_ahead.cpp
 * @brief       Reads ahead of a game that streams a file (rex/filesystem/read_ahead.h)
 */

#include <rex/filesystem/read_ahead.h>

#include <algorithm>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/string.h>
#include <rex/thread.h>

REXCVAR_DEFINE_INT32(read_ahead_mb, 64, "Filesystem",
                     "Read this many MB ahead of a file the game reads in order, into the system's file cache, so that a "
                     "slow or sleepy drive does not stop the game (0 = off)");
REXCVAR_DEFINE_DOUBLE(log_slow_reads_ms, 0.0, "Filesystem",
                      "Log the game's file reads that take this many milliseconds or longer (0 = off)");

namespace rex::filesystem {

namespace {

constexpr uint64_t kInOrder = 256 << 10;  // read in order this far, a file is being streamed
constexpr uint64_t kGap = 64 << 10;       // a package's hash blocks lie between a file's blocks
constexpr size_t kChunk = 256 << 10;      // short reads: the game's own reads get their turn between them
constexpr size_t kStreams = 8;            // places read in order at once in one file (an archive holds many files)

struct Stream {
  uint64_t first = 0, next = 0;  // read by the game
  uint64_t asked = 0;            // asked for up to here
  uint64_t used = 0;
};

struct Request {
  std::filesystem::path path;
  uint64_t offset, end;
};

class Reader {
 public:
  void Note(const std::filesystem::path& path, uint64_t offset, uint64_t length, uint64_t window) {
    std::lock_guard lock(mutex_);
    auto& streams = files_[path];
    const uint64_t end = offset + length;
    Stream* stream = nullptr;
    for (auto& s : streams) {
      if (offset + kGap >= s.next && offset <= std::max(s.next + kGap, s.asked)) {
        stream = &s;
        break;
      }
    }
    if (!stream) {
      if (streams.size() < kStreams) {
        stream = &streams.emplace_back();
      } else {
        stream = &*std::min_element(streams.begin(), streams.end(),
                                    [](const Stream& a, const Stream& b) { return a.used < b.used; });
      }
      *stream = {offset, offset, offset, 0};
    }
    stream->used = ++clock_;
    stream->next = std::max(stream->next, end);
    // Asked for in halves of the window, not a little at every read.
    if (stream->next - stream->first < kInOrder || stream->asked >= stream->next + window / 2) {
      return;
    }
    const uint64_t from = std::max(stream->asked, stream->next);
    stream->asked = stream->next + window;
    requests_.push_back({path, from, stream->asked});
    if (!started_) {
      started_ = true;
      std::thread([this] { Run(); }).detach();
    }
    wake_.notify_one();
  }

 private:
  void Run() {
    rex::thread::set_current_thread_name("Read ahead");
    std::vector<uint8_t> buffer(kChunk);
    for (;;) {
      Request request;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [this] { return !requests_.empty(); });
        // The newest first: what the game reads now, not the song previews it went past.
        request = std::move(requests_.back());
        requests_.pop_back();
      }
      // A handle of its own, held only while reading: the game's are left alone.
      auto file = FileHandle::OpenExisting(request.path, FileAccess::kGenericRead, true);
      if (!file) {
        continue;
      }
      const auto start = std::chrono::steady_clock::now();
      uint64_t offset = request.offset;
      while (offset < request.end) {
        size_t read = 0;
        const size_t length = size_t(std::min<uint64_t>(kChunk, request.end - offset));
        if (!file->Read(size_t(offset), buffer.data(), length, &read) || !read) {
          break;  // the file's end
        }
        offset += read;
      }
      REXFS_DEBUG("Read ahead: {} from {} MB, {} KB in {:.0f} ms", rex::path_to_utf8(request.path.filename()),
                  request.offset >> 20, (offset - request.offset) >> 10,
                  std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
  }

  std::mutex mutex_;
  std::condition_variable wake_;
  std::map<std::filesystem::path, std::vector<Stream>> files_;
  std::vector<Request> requests_;
  uint64_t clock_ = 0;
  bool started_ = false;
};

}  // namespace

void ReadAhead(const std::filesystem::path& host_path, uint64_t offset, uint64_t length) {
  const int32_t megabytes = REXCVAR_GET(read_ahead_mb);
  if (megabytes <= 0 || !length) {
    return;
  }
  // Never destroyed: its thread may be reading when the process ends.
  static Reader* reader = new Reader;
  reader->Note(host_path, offset, length, uint64_t(megabytes) << 20);
}

SlowReadLog::SlowReadLog(const std::filesystem::path& host_path, uint64_t offset, uint64_t length)
    : host_path_(host_path), offset_(offset), length_(length), limit_ms_(REXCVAR_GET(log_slow_reads_ms)) {
  if (limit_ms_ > 0.0) {
    start_ = std::chrono::steady_clock::now();
  }
}

SlowReadLog::~SlowReadLog() {
  if (limit_ms_ <= 0.0) {
    return;
  }
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count();
  if (ms >= limit_ms_) {
    REXFS_INFO("Slow read: {:.1f} ms for {} bytes at {} of {}", ms, length_, offset_,
               rex::path_to_utf8(host_path_.filename()));
  }
}

}  // namespace rex::filesystem
