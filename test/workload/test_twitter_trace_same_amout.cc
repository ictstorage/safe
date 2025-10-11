#include "api/api.hh"
#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/evicting.hh"
#include "mm/mm.hh"
#include "mm/page.hh"
#include "mm/pageheap.hh"
#include "mm/sizemap.hh"
#include "safe_config.hh"
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <iostream>
#include <mutex>
#include <pthread.h>
#include <random>
#include <string>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>
#include <thread>

std::atomic<uint64_t> memory_usage(0);
std::mt19937_64 *gen;
std::uniform_int_distribution<uint64_t> *dist;

thread_local std::vector<uint64_t> obj_deref_lats;
std::mutex record_mtx;
std::vector<uint64_t> obj_deref_lats_all;
volatile int exit_flag = 0;
std::atomic<int> exit_thread_count{0};

#define IF_RECORD_LATECY 0
#define PAUSE_BY_TIMEOUT 0

// IF_RECORD_LATENCY and PAUSE_BY_TIMEOUT only one can be enabled at the same time
static_assert(IF_RECORD_LATECY != 1 || PAUSE_BY_TIMEOUT == 0,
    "IF_RECORD_LATECY and PAUSE_BY_TIMEOUT cannot be enabled at the same time");
#if IF_RECORD_LATECY
void dump_lats() {
    FILE *fp = fopen("obj_deref_lats.txt", "w");
    if (fp == nullptr) {
        common::error("Failed to open file for writing");
        return;
    }
    for (auto lat : obj_deref_lats_all) {
        fprintf(fp, "%lu\n", lat);
    }
    fclose(fp);
}
#define START_DEREF(x) \
    std::chrono::time_point<std::chrono::high_resolution_clock> start_deref; \
    do { \
        start_deref = std::chrono::high_resolution_clock::now(); \
    } while (0)

#define RECORD_LATENCY(x) \
    do { \
        auto cur = std::chrono::high_resolution_clock::now(); \
        auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(cur - start_deref); \
        auto lat = duration.count(); \
        obj_deref_lats.push_back(lat); \
        if (exit_flag == 1) { \
            record_mtx.lock(); \
            for (auto lat : obj_deref_lats) { \
                obj_deref_lats_all.push_back(lat); \
            } \
            record_mtx.unlock(); \
            exit_thread_count++; \
            while(true); \
        } \
    } while (0)
#define EXIT_RECORD(x) \
    do { \
        exit_flag = 1; \
        while (exit_thread_count.load() < safe::test_config.thread_num) { \
            std::this_thread::sleep_for(std::chrono::milliseconds(1)); \
        } \
        dump_lats(); \
        common::info("Dumped object dereference latencies"); \
        exit(0); \
    } while (0)
#else
#if PAUSE_BY_TIMEOUT
#define START_DEREF(x) \
    do { \
    } while (0)
#define RECORD_LATENCY(x) \
    do { \
        if (exit_flag == 1) { \
            while(true); \
        } \
    } while (0)
#define EXIT_RECORD(x) \
    do { \
        exit_flag = 1; \
    } while (0)
#else
#define START_DEREF(x) \
    do { \
    } while (0)
#define RECORD_LATENCY(x) \
    do { \
    } while (0)
#define EXIT_RECORD(x) \
    do { \
    } while (0)
#endif
#endif


pthread_barrier_t barrier;

struct Obj {
    safe::RemotablePointer *rp;
    int size;
};

std::atomic<uint64_t> dereference_count{0};
std::atomic<uint64_t> dereference_object_amount{0};
std::atomic<uint64_t> progress_cnt{0};
std::atomic<uint64_t> progress_total{0};
std::chrono::time_point<std::chrono::system_clock> start_time;

// Trace
struct Trace {
    std::string key;
    int value_size;
};
std::vector<Trace> traces;

std::mutex tmp_mtx;
volatile int stop_test = 0;

// ===========================================================================
//                     Trace Loader
// ===========================================================================

void load_trace(std::string filename) {
    // Load the trace file
    FILE *fp = fopen(filename.c_str(), "r");
    if (fp == nullptr) {
        common::error("Error opening file: %s", filename.c_str());
        return;
    }
    char line[256];
    while (fgets(line, sizeof(line), fp) != nullptr) {
        // Parse the line
        // timestamp, key, key_size, value_size, client_id, operation, ttl
        char *token;
        char *saveptr;
        char *key = nullptr;
        int key_size = 0;
        int value_size = 0;
        char *operation = nullptr;
        char *ttl = nullptr;
        char *client_id = nullptr;
        char *timestamp = nullptr;
        char *line_copy = strdup(line);
        if (line_copy == nullptr) {
            common::error("Error allocating memory for line copy");
            continue;
        }
        // Tokenize the line
        token = strtok_r(line_copy, " ", &saveptr);
        int i = 0;
        while (token != nullptr) {
            if (i == 1) {
                key = token;
            } else if (i == 2) {
                key_size = atoi(token);
            } else if (i == 3) {
                value_size = atoi(token);
            } else if (i == 4) {
                client_id = token;
            } else if (i == 5) {
                operation = token;
            } else if (i == 6) {
                ttl = token;
            }
            i++;
            token = strtok_r(nullptr, " ", &saveptr);
        }
        free(line_copy);
        if (key == nullptr || key_size <= 0) {
            common::error("Key or value size is not found");
            continue;
        }

        traces.push_back({key, value_size});
    }
    fclose(fp);
    common::info("Warm up %lu traces", traces.size());
}
constexpr size_t chunk_size = 1 << 20;

const void* memrchr(const void* s, int c, size_t n) throw() {
    const unsigned char* p = static_cast<const unsigned char*>(s);
    while (n--) {
        if (*(--p) == static_cast<unsigned char>(c)) {
            return p;
        }
    }
    return nullptr;
}

void process_chunk(char* start, char* end, int thread_id, std::vector<Trace>* l_traces) {
    char* ptr = start;
    uint64_t actual_start = 0, actual_end = 0;
    if (start != nullptr && start != end && thread_id != 0 && *(start-1) != '\n') {
        char* newline = static_cast<char*>(memrchr(ptr, '\n', 200));
        if (newline) {
            ptr = newline + 1;
        } else {
            return;
        }
    }

    actual_start = reinterpret_cast<uint64_t>(ptr);
    while (ptr < end) {
        char* newline = static_cast<char*>(memchr(ptr, '\n', end - ptr));
        if (!newline)
            break;
        size_t line_length = newline - ptr;
        std::string line(ptr, line_length);
        if (line.empty()) {
            ptr = newline + 1;
            continue;
        }

        // Parse the line
        // timestamp, key, key_size, value_size, client_id, operation, ttl
        char* token;
        char* saveptr;
        std::string key;
        int key_size = 0;
        int value_size = 0;
        char* operation = nullptr;
        char* ttl = nullptr;
        char* client_id = nullptr;
        char* timestamp = nullptr;
        char* line_copy = strdup(line.c_str());
        if (line_copy == nullptr) {
            common::error("Error allocating memory for line copy");
            continue;
        }
        // Tokenize the line
        token = strtok_r(line_copy, " ", &saveptr);
        int i = 0;
        while (token != nullptr) {
            if (i == 1) {
                key = std::string(token);
            } else if (i == 2) {
                key_size = atoi(token);
            } else if (i == 3) {
                value_size = atoi(token);
            } else if (i == 4) {
                client_id = token;
            } else if (i == 5) {
                operation = token;
            } else if (i == 6) {
                ttl = token;
            }
            i++;
            token = strtok_r(nullptr, " ", &saveptr);
        }
        free(line_copy);
        l_traces->push_back({key, value_size});
        ptr = newline + 1;
    }
    actual_end = reinterpret_cast<uint64_t>(ptr);
}

void parallel_load_trace(const std::string& filename) {
    int fd = open(filename.c_str(), O_RDONLY);
    if (fd == -1) {
        perror("open");
        return;
    }

    struct stat st;
    if (fstat(fd, &st) == -1) {
        perror("fstat");
        close(fd);
        return;
    }
    size_t file_size = st.st_size;

    char* data = static_cast<char*>(mmap(nullptr, file_size, PROT_READ, MAP_PRIVATE, fd, 0));
    if (data == MAP_FAILED) {
        perror("mmap");
        close(fd);
        return;
    }
    close(fd);

    std::vector<std::thread> threads;
    std::vector<std::vector<Trace> *> l_traces;
    size_t offset = 0;
    int thread_id = 0;
    while (offset < file_size) {
        size_t current_chunk_size = (offset + chunk_size <= file_size) ? chunk_size : (file_size - offset);
        char* chunk_start = data + offset;
        char* chunk_end = chunk_start + current_chunk_size;
        auto thread_traces = new std::vector<Trace>();
        l_traces.push_back(thread_traces);
        threads.emplace_back(process_chunk, chunk_start, chunk_end, thread_id, thread_traces);
        thread_id++;
        offset += chunk_size;
    }

    for (auto& t : threads)
        t.join();

    // Merge the results from all threads
    for (auto& thread_traces : l_traces) {
        for (auto& trace : *thread_traces) {
            traces.push_back(trace);
        }
        delete thread_traces;
    }

    munmap(data, file_size);

    common::info("Loaded %lu traces", traces.size());
}

// ===========================================================================
//                     Trace Loader (End)
// ===========================================================================

void test_func(int tid, int threads_num, uint64_t td_cap) {
    // common::info("Thread %d start, threads_num: %d, td_cap: %lu", tid, threads_num, td_cap);
    pthread_barrier_wait(&barrier);
    safe::safe_mutator_register();
    if (tid == 0) {
        // start_time = std::chrono::system_clock::now();
    }
    pthread_barrier_wait(&barrier);

    std::unordered_map<std::string, struct Obj> l_hashmap;
    uint64_t evictable_size = 0;
    uint64_t memory_usage = 0;
    int idx = 0;

    while (memory_usage < td_cap) {
        if (idx >= traces.size()) {
            common::error("Not enough traces to fill the memory, current memory usage: %lu, target memory usage: %lu", memory_usage, td_cap);
        }
        // If the key is already in the hashmap
        safe::RemotablePointer *ptr = nullptr;
        int obj_size = 0;
        if (l_hashmap.find(traces[idx].key) != l_hashmap.end()) {
            auto obj_ = l_hashmap[traces[idx].key];
            ptr = obj_.rp;
        }
        if (ptr != nullptr) {
            idx ++;
            continue;
            // Reference the object
            auto obj = ptr;
            auto ptr = obj->dereference();
            // Check if object value is the RemotablePointer address
            auto content = *reinterpret_cast<uint64_t*>(ptr);
            if (content != reinterpret_cast<uint64_t>(obj)) {
                common::error("Object value is not the RemotablePointer address, value: %p, address: %p, size class: %d", content, reinterpret_cast<uint64_t>(obj), obj->get_size_class());
                return;
            }
            obj->cancel_dereference();
        } else {
            // Allocate an object
            auto size = traces[idx].value_size;
            if (size > 256 * 1024) {
                size = 256 * 1024;
            }
            auto obj = safe::salloc(size);
            if (obj == nullptr) {
                common::error("Object allocation failed");
                return;
            }
            // // Set object content to the RemotablePointer address
            // auto ptr = obj->dereference();
            // uint64_t content = reinterpret_cast<uint64_t>(obj);
            // memcpy(ptr, &content, sizeof(uint64_t));
            // obj->cancel_dereference();
            // Insert the object into the hashmap
            l_hashmap[traces[idx].key] = {obj, size};
            if (size >= 512) {
                evictable_size += size;
            }
            memory_usage += size;
            idx ++;
        }
    }
    // Print current idx
    // common::info("%d", idx);
    progress_total += traces.size() - idx;
    pthread_barrier_wait(&barrier);
    if (tid == 0) {
        safe::start_eval(); // Used for breakdown and analysis
        start_time = std::chrono::system_clock::now();
    }

    // Start the test
    auto start_idx = idx;
    for (int i = start_idx; i < traces.size(); i++) {
        progress_cnt++;
        if (exit_flag == 1) {
            return;
        }
        // If the key is already in the hashmap
        safe::RemotablePointer *ptr = nullptr;
        int obj_size = 0;
        if (l_hashmap.find(traces[i].key) != l_hashmap.end()) {
            auto obj_ = l_hashmap[traces[i].key];
            ptr = obj_.rp;
            obj_size = obj_.size;
        }
        if (ptr != nullptr) {
            // Reference the object
            auto obj = ptr;
            START_DEREF(obj);
            auto ptr = obj->dereference();
            if (safe::pointer_exit_flag) {
                return;
            }
            RECORD_LATENCY(obj);
            // Check if object value is the RemotablePointer address
            auto content = *reinterpret_cast<uint64_t*>(ptr);
            if (content != reinterpret_cast<uint64_t>(obj)) {
                common::error("Object value is not the RemotablePointer address, value: %p, address: %p, size class: %d", content, reinterpret_cast<uint64_t>(obj), obj->get_size_class());
                return;
            }
            obj->cancel_dereference();
            dereference_count++;
        } else {
            continue;
            // Allocate an object
            auto size = traces[i].value_size;
            auto obj = safe::salloc(size);
            if (obj == nullptr) {
                common::error("Object allocation failed");
                return;
            }
            // Set object content to the RemotablePointer address
            auto ptr = obj->dereference();
            uint64_t content = reinterpret_cast<uint64_t>(obj);
            memcpy(ptr, &content, sizeof(uint64_t));
            obj->cancel_dereference();
            // Insert the object into the hashmap
            l_hashmap[traces[i].key] = {obj, size};
            dereference_count++;
        }
    }
    stop_test = 1;
    pthread_barrier_wait(&barrier);
    safe::safe_mutator_unregister();
}

int main(int argc, char **argv) {
    safe::safe_init(argc, argv);

    pthread_barrier_init(&barrier, nullptr, safe::test_config.thread_num);

    common::info("Trace Loading ...");
    parallel_load_trace(safe::test_config.trace_file_name);
    common::info("Trace Loading finish");
    auto threads_num = safe::test_config.thread_num;
    auto td_cap = safe::test_config.td_cap / threads_num;

    // Start threads to test
    std::vector<std::thread> threads;
    for (int i = 0; i < threads_num; i++) {
        threads.push_back(std::thread(test_func, i, threads_num, td_cap));
    }

    volatile int reporter_termination = 0;

    // Start a thread to report memory usage
    std::thread reporter([&reporter_termination]() {
        double final_throughput = 0.0;
        uint64_t last_progress = 0;
        while (reporter_termination == 0) {
            std::this_thread::sleep_for(std::chrono::seconds(5));
            safe::report_memory_statistics();
            if (dereference_count.load() == 0) {
                continue;
            }
            common::info("Dereference %lu objects", dereference_count.load());
            auto cur = std::chrono::system_clock::now();
            auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(cur - start_time);
            // Calculate the dereference bandwidth
            auto throughput = (((double)dereference_count * 1000) / duration.count()) / 1000;
            common::info ("Duration: %ld ms", duration.count());
            common::info("Dereference throughput: %f kops", throughput);
            common::info("Progress: %lu / %lu", progress_cnt.load(), progress_total.load());
            auto cur_progress = progress_cnt.load();
            if (cur_progress == last_progress) {
                DEBUG_PANIC("Blocked");
            }
            last_progress = cur_progress;
            mm::l_pageheap->print_breakdown();
            final_throughput = throughput;
            if (duration.count() > 120 * 1000 || stop_test == 1) { // 2 minutes
                EXIT_RECORD(0);
                mm::dump_evicting_breakdown();
                safe::dump_breakdown();
                #if PAUSE_BY_TIMEOUT
                    common::info("PAUSE");
                    mm::Evicting::terminate();
                    mm::RemoteMemoryCompaction::terminate();
                    usleep(1000);
                    mm::statistics_remote_usage_lists();
                    while (true);
                #endif
                exit_flag = 1;
                safe::pointer_exit_flag = 1;
                break;
            }
        }
        common::info("[FINAL] Throughput: %f kops", final_throughput);
        exit(0);
        // common::info("Evict Amount: %lu", mm::get_evict_amount());
        // common::info("Evict Time: %lu ms", mm::get_evict_time() / 1000 / 1000);
    });

    // Wait for all threads to finish
    auto cur = std::chrono::system_clock::now();
    for (int i = 0; i < threads_num; i++) {
        threads[i].join();
        common::info("Thread %d finish", i);
        reporter_termination = 1;
        if (exit_flag == 1) {
            break;
        }
    }

    reporter_termination = 1;
    reporter.join();

    pthread_barrier_destroy(&barrier);
    // safe::safe_exit();
    common::info("Test finish");
    exit(0);

    return 0;

}