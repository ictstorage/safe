#ifndef __MN_RUNTIME_HH__
#define __MN_RUNTIME_HH__

#include "mn/mn_calc.hh"
#include "net/rc.hh"
#include <cstdint>

enum MNTaskType {
    RegisterMemory = 42,
    QPConnect,
    Calc,
    Exit,
    Empty
};

struct MNTask {
    MNTaskType task_type;
    union {
        uint64_t register_memory_size;
        net::QPConnectInfo info;
        MNCalcTask calc_task;
    };
}__attribute__((packed));

struct MNReply {
    MNTaskType task_type;
    union {
        struct {
            uint64_t addr;
            uint32_t lkey;
            uint32_t rkey;
        } remote_slab;
        net::QPConnectInfo info;
    };
};


#endif