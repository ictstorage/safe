#include <iostream>
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>
#include <chrono>
#include <string>
#include <iomanip> // For std::setprecision
#include <numeric> // For std::accumulate (optional, not used here for sum)
#include <functional> // For std::ref

// CPU Pause hint for spin loops
#if (defined(__i386__) || defined(__x86_64__)) && (defined(__GNUC__) || defined(__clang__))
    #define CPU_PAUSE() __asm__ __volatile__("pause")
#elif defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
    #include <intrin.h> // For _mm_pause
    #define CPU_PAUSE() _mm_pause()
#else
    #define CPU_PAUSE() do {} while (0) // No-op on other architectures/compilers
#endif

std::atomic_int work{0};

// Interface for different lock implementations
struct ILock {
    virtual ~ILock() = default;
    virtual void lock() = 0;
    virtual void unlock() = 0;
};

// Wrapper for std::mutex
class StdMutexLock : public ILock {
public:
    void lock() override {
        mu_.lock();
    }
    void unlock() override {
        mu_.unlock();
    }
private:
    std::mutex mu_;
};

// Basic Test-And-Set (TAS) SpinLock using std::atomic_flag
class SpinLock : public ILock {
public:
    SpinLock() : flag_(ATOMIC_FLAG_INIT) {} // Initialize atomic_flag

    void lock() override {
        while (flag_.test_and_set(std::memory_order_acquire)) {
            CPU_PAUSE(); // Hint to the CPU that we are in a spin loop
        }
    }
    void unlock() override {
        flag_.clear(std::memory_order_release);
    }
private:
    std::atomic_flag flag_;
};

// GLIBC spinlock
class GlibcSpinLock : public ILock {
public:
    GlibcSpinLock() {
        pthread_spin_init(&spinlock_, PTHREAD_PROCESS_PRIVATE);
    }

    ~GlibcSpinLock() {
        pthread_spin_destroy(&spinlock_);
    }

    void lock() override {
        pthread_spin_lock(&spinlock_);
    }

    void unlock() override {
        pthread_spin_unlock(&spinlock_);
    }
private:
    pthread_spinlock_t spinlock_;
};

// Ticket Lock implementation
class TicketLock : public ILock {
public:
    TicketLock() : next_ticket_(0), now_serving_(0) {}

    void lock() override {
        unsigned int my_ticket = next_ticket_.fetch_add(1, std::memory_order_relaxed);
        while (now_serving_.load(std::memory_order_acquire) != my_ticket) {
            CPU_PAUSE();
        }
    }

    void unlock() override {
        // Atomically increment now_serving_ and release the change.
        // This ensures that the critical section's memory operations are visible
        // to the next thread acquiring the lock.
        now_serving_.fetch_add(1, std::memory_order_release);
    }

private:
    std::atomic<unsigned int> next_ticket_;
    std::atomic<unsigned int> now_serving_;
};

// Expoential backoff spinlock
class ExponentialBackoffSpinLock : public ILock {
public:
    ExponentialBackoffSpinLock() : flag_(ATOMIC_FLAG_INIT) {}

    void lock() override {
        unsigned int backoff = 1;
        while (flag_.test_and_set(std::memory_order_acquire)) {
            for (unsigned int i = 0; i < backoff; ++i) {
                CPU_PAUSE(); // Hint to the CPU that we are in a spin loop
            }
            backoff = std::min(backoff * 2, 1024u); // Cap backoff to prevent overflow
        }
    }

    void unlock() override {
        flag_.clear(std::memory_order_release);
    }
private:
    std::atomic_flag flag_;
};

// Function executed by each benchmark thread
void benchmark_thread_func(
    ILock& lock_instance,
    std::atomic<bool>& stop_flag,
    long long& ops_count,          // Output: operations done by this thread
    double& total_latency_ns) {   // Output: total latency for ops by this thread
    
    ops_count = 0;
    total_latency_ns = 0.0;

    while (!stop_flag.load(std::memory_order_acquire)) {
        auto op_start_time = std::chrono::high_resolution_clock::now();
        lock_instance.lock();
        work.fetch_add(1, std::memory_order_relaxed); // Simulate work
        lock_instance.unlock();
        auto op_end_time = std::chrono::high_resolution_clock::now();
        total_latency_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(op_end_time - op_start_time).count();
        ops_count++;
    }
}

// Runs the benchmark for a given lock type
void run_benchmark(ILock& lock_instance, const std::string& lock_name, int num_threads, int duration_seconds) {
    std::vector<std::thread> threads;
    threads.reserve(num_threads);

    std::vector<long long> per_thread_ops_counts(num_threads);
    std::vector<double> per_thread_total_latencies_ns(num_threads);
    std::atomic<bool> stop_flag{false};

    auto benchmark_start_time = std::chrono::high_resolution_clock::now();

    for (int i = 0; i < num_threads; ++i) {
        threads.emplace_back(benchmark_thread_func,
                             std::ref(lock_instance),
                             std::ref(stop_flag),
                             std::ref(per_thread_ops_counts[i]),
                             std::ref(per_thread_total_latencies_ns[i]));
    }

    std::this_thread::sleep_for(std::chrono::seconds(duration_seconds));
    stop_flag.store(true, std::memory_order_release);

    for (auto& t : threads) {
        if (t.joinable()) {
            t.join();
        }
    }
    auto benchmark_end_time = std::chrono::high_resolution_clock::now();
    double actual_duration_seconds = std::chrono::duration_cast<std::chrono::microseconds>(benchmark_end_time - benchmark_start_time).count() / 1e6;

    long long total_operations = 0;
    for (long long count : per_thread_ops_counts) {
        total_operations += count;
    }

    double total_latency_all_threads_ns = 0;
    for (double latency_sum : per_thread_total_latencies_ns) {
        total_latency_all_threads_ns += latency_sum;
    }

    double throughput = (actual_duration_seconds > 0) ? (total_operations / actual_duration_seconds) : 0;
    double avg_latency_ns = (total_operations == 0) ? 0 : (total_latency_all_threads_ns / total_operations);

    std::cout << "Benchmark: " << lock_name << std::endl;
    std::cout << "Threads: " << num_threads << ", Duration: ~" << duration_seconds << "s (Actual: " << std::fixed << std::setprecision(3) << actual_duration_seconds << "s)" << std::endl;
    std::cout << "Total Operations: " << total_operations << std::endl;
    std::cout << "Throughput: " << std::fixed << std::setprecision(0) << throughput << " ops/sec" << std::endl;
    std::cout << "Average Latency: " << std::fixed << std::setprecision(2) << avg_latency_ns << " ns/op" << std::endl;
    std::cout << "----------------------------------------" << std::endl;
}

int main() {
    const int num_threads = 32;
    const int duration_seconds = 5; // Benchmark duration in seconds

    std::cout << "Starting lock benchmark with " << num_threads << " threads for " << duration_seconds << " seconds each." << std::endl;
    std::cout << "----------------------------------------" << std::endl;

    StdMutexLock std_mutex_lock;
    run_benchmark(std_mutex_lock, "std::mutex", num_threads, duration_seconds);

    SpinLock spin_lock;
    run_benchmark(spin_lock, "SpinLock (TAS)", num_threads, duration_seconds);
    
    TicketLock ticket_lock;
    run_benchmark(ticket_lock, "TicketLock", num_threads, duration_seconds);

    GlibcSpinLock glibc_spin_lock;
    run_benchmark(glibc_spin_lock, "Glibc SpinLock", num_threads, duration_seconds);

    ExponentialBackoffSpinLock exp_backoff_spin_lock;
    run_benchmark(exp_backoff_spin_lock, "Exponential Backoff SpinLock", num_threads, duration_seconds);

    // Add more lock implementations here:
    // MyCustomLock custom_lock;
    // run_benchmark(custom_lock, "MyCustomLock", num_threads, duration_seconds);

    return 0;
}