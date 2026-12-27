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
/** The caller does not hold the mutex, because the function takes it. */
#define RFBENCH_EXCLUDES(mutex) RFBENCH_THREAD_SAFETY(locks_excluded(mutex))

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
};

} // namespace rfbench::device

#endif
