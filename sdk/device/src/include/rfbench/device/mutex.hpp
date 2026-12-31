#ifndef RFBENCH_DEVICE_MUTEX_HPP
#define RFBENCH_DEVICE_MUTEX_HPP

#include <mutex>

#ifdef __clang__
#define RFBENCH_THREAD_SAFETY(attribute) __attribute__((attribute))
#else
#define RFBENCH_THREAD_SAFETY(attribute)
#endif

/** The member is read and written only while the mutex is held; clang-tidy checks it. */
#define RFBENCH_GUARDED_BY(mutex) RFBENCH_THREAD_SAFETY(guarded_by(mutex))
/** The caller holds the mutex. */
#define RFBENCH_REQUIRES(mutex) RFBENCH_THREAD_SAFETY(requires_capability(mutex))

namespace rfbench::device {

/** A std::mutex that RFBENCH_GUARDED_BY can name. */
class RFBENCH_THREAD_SAFETY(capability("mutex")) Mutex : public std::mutex {};

/** Holds a Mutex until the end of the block; a std::condition_variable waits on it. */
class RFBENCH_THREAD_SAFETY(scoped_lockable) Lock : public std::unique_lock<std::mutex> {
public:
  explicit Lock(Mutex &mutex) RFBENCH_THREAD_SAFETY(acquire_capability(mutex)) : std::unique_lock<std::mutex>{mutex} {}
  ~Lock() RFBENCH_THREAD_SAFETY(release_capability()) = default;
  Lock(Lock const &) = delete;
  Lock &operator=(Lock const &) = delete;
  Lock(Lock &&) = delete;
  Lock &operator=(Lock &&) = delete;

  void lock() RFBENCH_THREAD_SAFETY(acquire_capability()) { std::unique_lock<std::mutex>::lock(); }
  void unlock() RFBENCH_THREAD_SAFETY(release_capability()) { std::unique_lock<std::mutex>::unlock(); }
  // the thread safety analysis knows none of them
  bool try_lock() = delete;
  std::mutex *release() = delete;
  void swap(std::unique_lock<std::mutex> &) = delete;
};

} // namespace rfbench::device

#endif
