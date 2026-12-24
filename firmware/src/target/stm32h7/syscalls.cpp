#include <sys/stat.h>

// Minimal bare-metal syscall stubs with poisoned _sbrk (zero heap invariant).
extern "C" {

void *_sbrk(int /*incr*/) noexcept { return reinterpret_cast<void *>(-1); }

int _close(int /*file*/) noexcept { return -1; }

int _fstat(int /*file*/, struct stat *st) noexcept {
  if (st != nullptr) {
    st->st_mode = S_IFCHR;
  }
  return 0;
}

int _isatty(int /*file*/) noexcept { return 1; }

int _lseek(int /*file*/, int /*ptr*/, int /*dir*/) noexcept { return 0; }

int _read(int /*file*/, char * /*ptr*/, int /*len*/) noexcept { return 0; }

int _write(int /*file*/, const char * /*ptr*/, int len) noexcept { return len; }

[[noreturn]] void _exit(int /*status*/) noexcept {
  while (true) {
  }
}

int _kill(int /*pid*/, int /*sig*/) noexcept { return -1; }

int _getpid() noexcept { return 1; }

} // extern "C"
