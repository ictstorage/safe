#ifndef __MN_RUNTIME_HH__
#define __MN_RUNTIME_HH__

#include "net/rc.hh"
#include <cstdint>

enum MNTaskType {
    RegisterMemory = 0,
    QPConnect,
    Exit,
    Empty
};

struct MNTask {
    MNTaskType task_type;
    union {
        uint64_t register_memory_size;
        net::QPConnectInfo info;
    };
}__attribute__((packed));

struct MNReply {
    MNTaskType task_type;
    union {
        uint64_t remote_addr;
        net::QPConnectInfo info;
    };
};


#endif