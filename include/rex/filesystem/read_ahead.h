/**
 * @file        rex/filesystem/read_ahead.h
 * @brief       Reads ahead of a game that streams a file, so that it does not wait for a slow drive
 *
 * A game's reads are carried out on the thread that asks (NtReadFile answers when the data is there), so a drive that
 * takes tens of milliseconds to answer stops that thread for as long. Once a file is being read in order, a thread of
 * the host's reads the part that follows into the system's file cache; the game's own reads are unchanged, and find
 * their data in memory.
 */
#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>

namespace rex::filesystem {

// A read of a host file by the game: notes it, and asks for what follows when the file is read in order.
void ReadAhead(const std::filesystem::path& host_path, uint64_t offset, uint64_t length);

// Logs a read that took log_slow_reads_ms or longer, with the thread that waited for it.
class SlowReadLog {
 public:
  SlowReadLog(const std::filesystem::path& host_path, uint64_t offset, uint64_t length);
  ~SlowReadLog();

 private:
  const std::filesystem::path& host_path_;
  uint64_t offset_, length_;
  double limit_ms_;
  std::chrono::steady_clock::time_point start_{};
};

}  // namespace rex::filesystem
