#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#include <string>
#include <system_error>
#endif

#include <cinttypes>
#include <algorithm>
#include <memory>
#include <utility>

#include "cista/attributes.h"
#include "cista/buffer.h"
#include "cista/checksum.h"
#include "cista/chunk.h"
#include "cista/hash.h"
#include "cista/offset_t.h"
#include "cista/serialized_size.h"
#include "cista/targets/file.h"
#include "cista/verify.h"

#ifdef _WIN32
namespace cista {

inline std::string last_error_str() {
  return std::system_category().message(static_cast<int>(::GetLastError()));
}

namespace detail {
struct file_array {};
}  // namespace detail

inline HANDLE open_file(char const* path, char const* mode) {
  bool modify = std::strcmp(mode, "r+") == 0;
  bool read = std::strcmp(mode, "r") == 0;
  bool write = std::strcmp(mode, "w+") == 0 || modify;

  verify(read || write, "open file mode not supported");

  DWORD access = read ? GENERIC_READ : GENERIC_READ | GENERIC_WRITE;
  DWORD create_mode = (read || modify) ? OPEN_EXISTING : CREATE_ALWAYS;

  auto const f = CreateFileA(path, access, FILE_SHARE_READ, nullptr,
                             create_mode, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) {
    throw_exception(std::runtime_error{std::string{"cannot open path="} + path +
                                       ", mode=" + mode + ", message=\"" +
                                       last_error_str() + "\""});
  }
  return f;
}

struct file {
  file() = default;

  file(char const* path, char const* mode)
      : f_(open_file(path, mode)), size_{size()} {}

  explicit file(HANDLE f) : f_{f}, size_{size()} {
    verify(f_ != nullptr && f_ != INVALID_HANDLE_VALUE, "invalid file handle");
  }

  ~file() {
    if (f_ != nullptr) {
      CloseHandle(f_);
    }
    f_ = nullptr;
  }

  file(file const&) = delete;
  file& operator=(file const&) = delete;

  file(file&& o) : f_{o.f_}, size_{o.size_} {
    o.f_ = nullptr;
    o.size_ = 0U;
  }

  file& operator=(file&& o) {
    auto tmp = file(std::move(o));
    std::swap(f_, tmp.f_);
    std::swap(size_, tmp.size_);
    return *this;
  }

  std::size_t size() const {
    if (f_ == nullptr) {
      return 0U;
    }
    LARGE_INTEGER filesize;
    verify(GetFileSizeEx(f_, &filesize), "file size error");
    return static_cast<std::size_t>(filesize.QuadPart);
  }

  buffer content() const {
    constexpr auto block_size = 8192u;
    std::size_t const file_size = size();

    auto b = buffer(file_size);

    chunk(block_size, size(), [&](std::size_t const from, unsigned block_size) {
      OVERLAPPED overlapped{};
      overlapped.Offset = static_cast<DWORD>(from);
#ifdef _WIN64
      overlapped.OffsetHigh = static_cast<DWORD>(from >> 32u);
#endif
      ReadFile(f_, b.data() + from, static_cast<DWORD>(block_size), nullptr,
               &overlapped);
    });

    return b;
  }

  std::uint64_t checksum(offset_t const start = 0) const {
    auto c = BASE_HASH;
    CISTA_INDETERMINATE char buf[kChecksumBlockSize];
    chunk(kChecksumBlockSize, size_ - static_cast<std::size_t>(start),
          [&](auto const from, auto const size) {
            OVERLAPPED overlapped{};
            overlapped.Offset = static_cast<DWORD>(start + from);
#ifdef _WIN64
            overlapped.OffsetHigh = static_cast<DWORD>((start + from) >> 32U);
#endif
            DWORD bytes_read = {0};
            verify(ReadFile(f_, buf, static_cast<DWORD>(size), &bytes_read,
                            &overlapped),
                   "checksum read error");
            verify(bytes_read == size, "checksum read error bytes read");
            c = hash(std::string_view{buf, size}, c);
          });
    return c;
  }

  template <typename T>
  void write(std::size_t const pos, T const& val) {
    OVERLAPPED overlapped{};
    overlapped.Offset = static_cast<DWORD>(pos);
#ifdef _WIN64
    overlapped.OffsetHigh = pos >> 32u;
#endif
    DWORD bytes_written = {0};
    verify(WriteFile(f_, &val, sizeof(T), &bytes_written, &overlapped),
           "write(pos, val) write error");
    verify(bytes_written == sizeof(T),
           "write(pos, val) write error bytes written");
  }

  offset_t write(void const* ptr, std::size_t const size,
                 std::size_t alignment) {
    auto curr_offset = size_;
    if (alignment != 0 && alignment != 1) {
      auto unaligned_ptr = reinterpret_cast<void*>(size_);
      auto space = std::numeric_limits<std::size_t>::max();
      auto const aligned_ptr =
          std::align(alignment, size, unaligned_ptr, space);
      curr_offset = aligned_ptr ? reinterpret_cast<std::uintptr_t>(aligned_ptr)
                                : curr_offset;
    }

    // Fills the gap in front of the object, which can have any size.
    static constexpr std::uint8_t const zeros[4096U] = {};
    while (size_ != curr_offset) {
      auto const num_padding_bytes =
          static_cast<DWORD>(std::min(curr_offset - size_, sizeof(zeros)));
      OVERLAPPED overlapped{};
      overlapped.Offset = static_cast<std::uint32_t>(size_);
#ifdef _WIN64
      overlapped.OffsetHigh = static_cast<std::uint32_t>(size_ >> 32u);
#endif
      DWORD bytes_written = {0};
      verify(
          WriteFile(f_, zeros, num_padding_bytes, &bytes_written, &overlapped),
          "write padding error");
      verify(bytes_written == num_padding_bytes,
             "write padding error bytes written");
      size_ += num_padding_bytes;
    }

    constexpr auto block_size = 8192u;
    chunk(block_size, size, [&](std::size_t const from, unsigned block_size) {
      OVERLAPPED overlapped{};
      overlapped.Offset = 0xFFFFFFFF;
      overlapped.OffsetHigh = 0xFFFFFFFF;
      DWORD bytes_written = {0};
      verify(WriteFile(f_, reinterpret_cast<std::uint8_t const*>(ptr) + from,
                       block_size, &bytes_written, &overlapped),
             "write error");
      verify(bytes_written == block_size, "write error bytes written");
    });

    auto const offset = size_;
    size_ += size;

    return offset;
  }

  // There is no cache: the array is written at once.
  offset_t write(void const* ptr, std::size_t const size,
                 std::size_t const alignment, detail::file_array&) {
    return write(ptr, size, alignment);
  }

  void finish(detail::file_array&) {}

  void start_caching() {}

  bool can_change_quickly() const noexcept { return false; }

  void flush() {}

  HANDLE f_{nullptr};
  std::size_t size_{0U};
};
}  // namespace cista
#else

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <array>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace cista {

namespace detail {

struct file_cache;

// A large array that is part of the object that is being saved. As long as its
// elements are visited, file_cache knows where its bytes are: [pos_, end_) of
// the file have not been written yet.
struct file_array {
  file_array() = default;
  inline ~file_array();
  file_array(file_array const&) = delete;
  file_array& operator=(file_array const&) = delete;

  std::size_t pos_{0U}, end_{0U};
  std::uint8_t const* from_{nullptr};  // what belongs to pos_
  file_cache* cache_{nullptr};
  file_array* next_{nullptr};  // the array that this one is in
};

// The parts of a file that serialize() is working on.
//
// serialize() writes an object first. It sets the offsets in it later, when it
// knows where the objects behind them are. So it goes back after almost every
// write, and a FILE needs several system calls each time. The cache keeps the
// blocks that were used last in memory: 1 MB at first. If blocks have to be
// read again, it is not enough, and the cache grows to 4 MB at most, however
// large the file is.
struct file_cache {
  static constexpr auto const kBlockSize = std::size_t{256U} * 1024U;
  static constexpr auto const kMinBlockCount = std::size_t{4U};
  static constexpr auto const kMaxBlockCount = std::size_t{16U};
  static constexpr auto const kUnused = static_cast<std::size_t>(-1);

  // From here on, the system copies an array to the file, without a block.
  static constexpr auto const kLargeSize = std::size_t{128U} * 1024U;

  // To change a value that is only in the file, this much is read around it.
  static constexpr auto const kReadSize = std::size_t{64U} * 1024U;

  // The bytes [from_, to_) of a block are in memory. The file does not have
  // them yet, or it has old values.
  struct block {
    bool contains(std::size_t const offset,
                  std::size_t const size) const noexcept {
      return offset >= from_ && offset + size <= to_;
    }

    std::size_t number_{kUnused};
    std::size_t from_{0U}, to_{0U};
    std::size_t last_use_{0U};
    std::uint8_t* data_{nullptr};  // in mem_, see is_slow_to_copy()
    std::unique_ptr<std::uint8_t[]> mem_;
  };

  file_cache(int const fd, bool const is_readable)
      : is_readable_{is_readable}, fd_{fd} {}

  ~file_cache() {
    while (arrays_ != nullptr) {
      forget(*arrays_);
    }
  }

  file_cache(file_cache const&) = delete;
  file_cache& operator=(file_cache const&) = delete;

  // Returns where the next bytes go, or nullptr: append() has to be used. The
  // file ends at pos.
  std::uint8_t* extend(std::size_t const pos, std::size_t const size) noexcept {
    auto& b = blocks_[last_block_];
    auto const offset = pos % kBlockSize;
    if (b.number_ != pos / kBlockSize || b.to_ != offset ||
        size > kBlockSize - offset) {
      return nullptr;
    }
    b.to_ += size;
    b.last_use_ = ++time_;
    return &b.data_[offset];
  }

  // Writes to the end of the file, which is at pos.
  CISTA_NEVER_INLINE void append(std::size_t const pos, void const* ptr,
                                 std::size_t const size) {
    auto const* const from = static_cast<std::uint8_t const*>(ptr);
    if (size < kLargeSize) {
      copy_to_blocks(pos, from, size);
    } else {
      write_large(pos, from, size);
    }
  }

  // The same for an array whose elements will be changed in the file. If it is
  // large, nothing is written yet: the block of an element is copied when the
  // element is changed. Otherwise, it would have to be written, read and
  // written again. The array must not change until finish().
  CISTA_NEVER_INLINE void append(std::size_t const pos, void const* ptr,
                                 std::size_t const size, file_array& a) {
    if (size < kLargeSize) {
      append(pos, ptr, size);
      return;
    }
    a.pos_ = pos;
    a.end_ = pos + size;
    a.from_ = static_cast<std::uint8_t const*>(ptr);
    a.cache_ = this;
    a.next_ = arrays_;
    arrays_ = &a;
  }

  // All elements of the array have been changed.
  CISTA_NEVER_INLINE void finish(file_array& a) {
    write_until(a, a.end_);
    forget(a);
  }

  void forget(file_array& a) noexcept {
    for (auto** x = &arrays_; *x != nullptr; x = &(*x)->next_) {
      if (*x == &a) {
        *x = a.next_;
        break;
      }
    }
    a.cache_ = nullptr;
  }

  // Returns where a value is in memory, or nullptr: overwrite() has to be used.
  std::uint8_t* find(std::size_t const pos, std::size_t const size) noexcept {
    auto const number = pos / kBlockSize;
    auto const offset = pos % kBlockSize;
    auto& b = blocks_[hints_[number % kMaxBlockCount]];
    if (b.number_ != number || !b.contains(offset, size)) {
      return nullptr;
    }
    b.last_use_ = ++time_;
    return &b.data_[offset];
  }

  // Changes what has been written before.
  CISTA_NEVER_INLINE void overwrite(std::size_t pos, void const* ptr,
                                    std::size_t size) {
    auto const* from = static_cast<std::uint8_t const*>(ptr);
    while (size != 0U) {
      auto const offset = pos % kBlockSize;
      auto const n = std::min(size, kBlockSize - offset);
      copy_from_array(pos);
      auto* const b = load(pos / kBlockSize, offset, n);
      if (b != nullptr) {
        std::memcpy(&b->data_[offset], from, n);
      } else {
        verify(write_to_file(pos, from, n), "write error");
      }
      pos += n;
      from += n;
      size -= n;
    }
  }

  // Reads what is in the file, without the changes in memory. Returns the
  // number of bytes: it is less than size at the end of the file.
  std::size_t read(std::size_t const pos, void* to,
                   std::size_t const size) const {
    auto n = std::size_t{0U};
    while (n != size) {
      auto const r = ::pread(fd_, static_cast<std::uint8_t*>(to) + n, size - n,
                             static_cast<off_t>(pos + n));
      if (r == 0) {
        break;
      }
      if (r > 0) {
        n += static_cast<std::size_t>(r);
      } else {
        verify(errno == EINTR, "read error");
      }
    }
    return n;
  }

  // Writes everything to the file that it does not have yet. Returns false on
  // an error.
  CISTA_NEVER_INLINE bool write_back() noexcept {
    auto success = true;
    while (arrays_ != nullptr) {
      auto& a = *arrays_;
      success = write_to_file(a.pos_, a.from_, a.end_ - a.pos_) && success;
      forget(a);
    }
    for (auto& b : blocks_) {
      success = write_back(b) && success;
    }
    return success;
  }

  bool is_readable_;

private:
  static constexpr auto const kCacheLine = std::size_t{64U};
  static constexpr auto const kPageSize = std::size_t{4096U};
  static constexpr auto const kPartSize = std::size_t{128U} * 1024U;

  // The kernel and memcpy() copy with "rep movsb". Some CPUs need three to
  // eight times as long for it if the target is a few bytes ahead of the source
  // modulo 4096. To the kernel, pos is as good as the address: its pages have
  // 4096 bytes, or a multiple of that.
  static bool is_slow_to_copy(std::uintptr_t const to, void const* from) {
    auto const ahead =
        (to - reinterpret_cast<std::uintptr_t>(from)) % kPageSize;
    return ahead != 0U && ahead < 32U;
  }

  bool write_to_file(std::size_t pos, std::uint8_t const* from,
                     std::size_t size) const noexcept {
    // Not every system takes 2 GB or more at once.
    constexpr auto const kMaxSize = std::size_t{1U} << 30U;
    while (size != 0U) {
      auto const r = ::pwrite(fd_, from, std::min(size, kMaxSize),
                              static_cast<off_t>(pos));
      if (r > 0) {
        pos += static_cast<std::size_t>(r);
        from += r;
        size -= static_cast<std::size_t>(r);
      } else if (r == 0 || errno != EINTR) {
        return false;
      }
    }
    return true;
  }

  // Writes bytes that the file does not have yet, from the memory of someone
  // else. If that is slow, they are copied to a better place first, in parts.
  void write_large(std::size_t pos, std::uint8_t const* from,
                   std::size_t size) {
    if (!is_slow_to_copy(pos, from)) {
      verify(write_to_file(pos, from, size), "write error");
      return;
    }
    if (part_ == nullptr) {
      part_.reset(new std::uint8_t[kPartSize + kPageSize]);
    }
    auto const mem = reinterpret_cast<std::uintptr_t>(part_.get());
    while (size != 0U) {
      // pos is a few bytes ahead of "from". This is 64 bytes ahead of pos, so
      // it is far enough from both.
      auto* const to = part_.get() + (pos + kCacheLine - mem) % kPageSize;
      auto const n = std::min(size, kPartSize - pos % kPartSize);
      std::memcpy(to, from, n);
      verify(write_to_file(pos, to, n), "write error");
      pos += n;
      from += n;
      size -= n;
    }
  }

  void copy_to_blocks(std::size_t pos, std::uint8_t const* from,
                      std::size_t size) {
    while (size != 0U) {
      auto const n = std::min(size, kBlockSize - pos % kBlockSize);
      last_block_ = static_cast<std::size_t>(&copy_to_block(pos, from, n) -
                                             blocks_.data());
      pos += n;
      from += n;
      size -= n;
    }
  }

  // Chooses where the data of an empty block start, so that it is not slow to
  // copy to it. A multiple of 64 bytes is never slow to write. Returns the
  // address of the offset.
  static std::uint8_t* place_for(block& b, std::size_t const offset,
                                 void const* from) {
    auto const mem = reinterpret_cast<std::uintptr_t>(b.mem_.get());
    b.data_ = b.mem_.get() + (kCacheLine - mem % kCacheLine) % kCacheLine;
    if (is_slow_to_copy(reinterpret_cast<std::uintptr_t>(b.data_ + offset),
                        from)) {
      b.data_ += kCacheLine;
    }
    return b.data_ + offset;
  }

  // Puts bytes that the file does not have yet into one block.
  block& copy_to_block(std::size_t const pos, std::uint8_t const* from,
                       std::size_t const size) {
    auto const number = pos / kBlockSize;
    auto const offset = pos % kBlockSize;
    auto* b = find_block(number);
    if (b != nullptr && b->to_ != offset && b->from_ != offset + size) {
      // Another part of it is in memory.
      verify(write_back(*b), "write error");
      b = nullptr;
    }
    if (b == nullptr) {
      b = &insert_block(number, offset);
      place_for(*b, offset, from);
    }
    std::memcpy(&b->data_[offset], from, size);
    b->from_ = std::min(b->from_, offset);
    b->to_ = std::max(b->to_, offset + size);
    return *b;
  }

  // Writes the next bytes of an array as they are, up to this position.
  void write_until(file_array& a, std::size_t const pos) {
    auto const size = pos - a.pos_;
    if (size != 0U) {
      write_large(a.pos_, a.from_, size);
      a.pos_ = pos;
      a.from_ += size;
    }
  }

  // If this position is in an array and not written yet, its block gets what
  // the array has of it.
  void copy_from_array(std::size_t const pos) {
    for (auto* a = arrays_; a != nullptr; a = a->next_) {
      if (pos >= a->pos_ && pos < a->end_) {
        // Nobody has changed what comes before: the elements are changed in
        // ascending order.
        auto const start = pos - pos % kBlockSize;
        write_until(*a, std::max(a->pos_, start));
        auto const size = std::min(a->end_, start + kBlockSize) - a->pos_;
        copy_to_block(a->pos_, a->from_, size);
        a->pos_ += size;
        a->from_ += size;
        return;
      }
    }
  }

  // The block is not in memory anymore after this.
  bool write_back(block& b) noexcept {
    auto const success =
        b.from_ == b.to_ || write_to_file(b.number_ * kBlockSize + b.from_,
                                          &b.data_[b.from_], b.to_ - b.from_);
    b.number_ = kUnused;
    b.from_ = b.to_ = b.last_use_ = 0U;
    return success;
  }

  // Gets a part of a block into memory that has been written before. Returns
  // nullptr if the file cannot be read.
  block* load(std::size_t const number, std::size_t const offset,
              std::size_t const size) {
    auto* b = find_block(number);
    if (b != nullptr && b->contains(offset, size)) {
      return b;
    }
    if (b == nullptr) {
      block_count_ = std::min(2U * block_count_, kMaxBlockCount);
    }
    if (!is_readable_) {
      if (b != nullptr) {
        verify(write_back(*b), "write error");
      }
      return nullptr;
    }
    // The file has valid bytes from first to last: there can be an array that
    // is not written yet in front of them, and another one behind them.
    auto const start = number * kBlockSize;
    auto first = std::size_t{0U};
    auto last = kBlockSize;
    for (auto const* a = arrays_; a != nullptr; a = a->next_) {
      if (a->end_ <= start + offset) {
        first = std::max(first, a->end_ > start ? a->end_ - start : 0U);
      } else if (a->pos_ >= start + offset + size) {
        last = std::min(last, a->pos_ - start);
      }
    }
    if (b != nullptr && (b->to_ < first || b->from_ > last)) {
      verify(write_back(*b), "write error");
      b = nullptr;
    }
    auto const from = std::max(first, offset - offset % kReadSize);
    auto const end = offset + size + (kReadSize - 1U);
    auto const to = std::min(last, end - end % kReadSize);
    if (b == nullptr) {
      b = &insert_block(number, from);
    }
    if (from < b->from_) {
      auto const n = b->from_ - from;
      verify(read(start + from, &b->data_[from], n) == n, "read error");
      b->from_ = from;
    }
    if (offset + size > b->to_) {
      b->to_ += read(start + b->to_, &b->data_[b->to_], to - b->to_);
      verify(b->contains(offset, size), "read error");
    }
    return b;
  }

  block* find_block(std::size_t const number) noexcept {
    auto& hint = hints_[number % kMaxBlockCount];
    if (blocks_[hint].number_ != number) {
      auto i = std::size_t{0U};
      while (i != kMaxBlockCount && blocks_[i].number_ != number) {
        ++i;
      }
      if (i == kMaxBlockCount) {
        return nullptr;
      }
      hint = static_cast<std::uint8_t>(i);
    }
    blocks_[hint].last_use_ = ++time_;
    return &blocks_[hint];
  }

  // The new block takes the place of the one that was not used for the longest
  // time.
  block& insert_block(std::size_t const number, std::size_t const offset) {
    auto& b = *std::min_element(blocks_.data(), blocks_.data() + block_count_,
                                [](block const& x, block const& y) {
                                  return x.last_use_ < y.last_use_;
                                });
    verify(write_back(b), "write error");
    if (b.mem_ == nullptr) {
      b.mem_.reset(new std::uint8_t[kBlockSize + 2U * kCacheLine]);
    }
    place_for(b, 0U, nullptr);
    b.number_ = number;
    b.from_ = b.to_ = offset;
    b.last_use_ = ++time_;
    return b;
  }

  int fd_;
  std::unique_ptr<std::uint8_t[]> part_;  // see write_large()
  std::size_t time_{0U};
  std::size_t last_block_{0U};  // the one that append() used last
  std::size_t block_count_{kMinBlockCount};
  file_array* arrays_{nullptr};
  std::array<block, kMaxBlockCount> blocks_;
  // number -> index in blocks_
  std::array<std::uint8_t, kMaxBlockCount> hints_{};
};

inline file_array::~file_array() {
  if (cache_ != nullptr) {
    cache_->forget(*this);
  }
}

}  // namespace detail

struct file {
  file() = default;

  file(char const* path, char const* mode)
      : f_{std::fopen(path, mode)}, size_{size()} {
    verify_str(f_ != nullptr, std::string{"unable to open file: "} + path +
                                  " [mode=" + mode + "]");
  }

  explicit file(FILE* f) : f_{f}, size_{size()} {
    verify(f_ != nullptr, "null file pointer");
  }

  ~file() {
    if (cache_ != nullptr) {
      cache_->write_back();
    }
    if (f_ != nullptr) {
      std::fclose(f_);
    }
    f_ = nullptr;
  }

  file(file const&) = delete;
  file& operator=(file const&) = delete;

  file(file&& o) : f_{o.f_}, size_{o.size_}, cache_{std::move(o.cache_)} {
    o.f_ = nullptr;
    o.size_ = 0U;
  }

  file& operator=(file&& o) {
    auto tmp = file(std::move(o));
    std::swap(f_, tmp.f_);
    std::swap(size_, tmp.size_);
    std::swap(cache_, tmp.cache_);
    return *this;
  }

  int fd() const {
    auto const fd = fileno(f_);
    verify(fd != -1, "invalid fd");
    return fd;
  }

  std::size_t size() const {
    if (f_ == nullptr) {
      return 0U;
    }
    struct stat s;
    verify(fstat(fd(), &s) != -1, "fstat error");
    return static_cast<std::size_t>(s.st_size);
  }

  buffer content() {
    stop_caching();
    std::rewind(f_);
    auto b = buffer(size());
    verify(std::fread(b.data(), 1U, b.size(), f_) == b.size(), "read error");
    return b;
  }

  std::uint64_t checksum(offset_t const start = 0) const {
    auto const from = static_cast<std::size_t>(start);
    verify(size_ >= from, "invalid checksum offset");
    if (cache_ != nullptr) {
      verify(cache_->write_back(), "write error");
    } else {
      verify(!std::fseek(f_, static_cast<long>(start), SEEK_SET),
             "fseek error");
    }
    auto c = BASE_HASH;
    CISTA_INDETERMINATE char buf[kChecksumBlockSize];
    chunk(kChecksumBlockSize, size_ - from, [&](auto const pos, auto const s) {
      // Not with fread() while caching: f_ would keep what it has read, and
      // content() would return it although the file has changed since then.
      auto const n = cache_ != nullptr ? cache_->read(from + pos, buf, s)
                                       : std::fread(buf, 1U, s, f_);
      verify(n == s, "invalid read");
      c = hash(std::string_view{buf, s}, c);
    });
    return c;
  }

  template <typename T>
  void write(std::size_t const pos, T const& val) {
    if (cache_ != nullptr) {
      auto* const to = cache_->find(pos, serialized_size<T>());
      if (to != nullptr) {
        std::memcpy(to, &val, serialized_size<T>());
      } else {
        cache_->overwrite(pos, &val, serialized_size<T>());
      }
      return;
    }
    verify(!std::fseek(f_, static_cast<long>(pos), SEEK_SET), "seek error");
    verify(std::fwrite(reinterpret_cast<std::uint8_t const*>(&val), 1U,
                       serialized_size<T>(), f_) == serialized_size<T>(),
           "write error");
  }

  offset_t write(void const* ptr, std::size_t const size,
                 std::size_t const alignment) {
    auto const start = aligned_end(alignment);
    if (cache_ != nullptr) {
      auto* const to = cache_->extend(size_, start - size_ + size);
      if (to != nullptr) {
        if (start != size_) {
          std::memset(to, 0, start - size_);
        }
        if (size != 0U) {
          std::memcpy(to + (start - size_), ptr, size);
        }
      } else {
        append_zeros(start);
        cache_->append(start, ptr, size);
      }
    } else {
      verify(!std::fseek(f_, alignment > 1U ? static_cast<long>(start) : 0L,
                         alignment > 1U ? SEEK_SET : SEEK_END),
             "seek error");
      verify(std::fwrite(ptr, 1U, size, f_) == size, "write error");
    }
    size_ = start + size;
    return static_cast<offset_t>(start);
  }

  // Writes an array whose elements will be changed in the file, in ascending
  // order. Until finish(), the array stays as it is: while caching, a large one
  // is not copied before it is changed.
  offset_t write(void const* ptr, std::size_t const size,
                 std::size_t const alignment, detail::file_array& a) {
    if (cache_ == nullptr || size < detail::file_cache::kLargeSize) {
      return write(ptr, size, alignment);
    }
    auto const start = aligned_end(alignment);
    append_zeros(start);
    cache_->append(start, ptr, size, a);
    size_ = start + size;
    return static_cast<offset_t>(start);
  }

  void finish(detail::file_array& a) {
    if (a.cache_ != nullptr) {
      a.cache_->finish(a);
    }
  }

  // From here to flush(), all writes go to a cache, not to f_. This is only
  // possible with a regular file: nothing else can be read and changed.
  void start_caching() {
    struct stat s;
    auto const flags = ::fcntl(fd(), F_GETFL);
    if (cache_ == nullptr && fstat(fd(), &s) == 0 && S_ISREG(s.st_mode) &&
        flags != -1 && (flags & O_APPEND) == 0) {
      verify(std::fflush(f_) == 0, "flush error");
      cache_ = std::make_unique<detail::file_cache>(
          fd(), (flags & O_ACCMODE) == O_RDWR);
    }
  }

  // True if it costs little to change something that was written long ago.
  bool can_change_quickly() const noexcept {
    return cache_ != nullptr && cache_->is_readable_;
  }

  void stop_caching() {
    if (cache_ != nullptr) {
      auto const cache = std::move(cache_);
      verify(cache->write_back(), "write error");
    }
  }

  void flush() {
    stop_caching();
    verify(std::fflush(f_) == 0, "flush error");
  }

  FILE* f_{nullptr};
  std::size_t size_{0U};
  std::unique_ptr<detail::file_cache> cache_;

private:
  // Where the next object starts.
  std::size_t aligned_end(std::size_t const alignment) const noexcept {
    return alignment > 1U ? (size_ + alignment - 1U) & ~(alignment - 1U)
                          : size_;
  }

  void append_zeros(std::size_t const end) {
    constexpr std::uint8_t const zeros[64U] = {};
    while (size_ != end) {
      auto const n = std::min(end - size_, sizeof(zeros));
      cache_->append(size_, zeros, n);
      size_ += n;
    }
  }
};

}  // namespace cista

#endif
