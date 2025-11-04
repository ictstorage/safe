#include "safe_config.hh"
#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "common/string_util.hh"
#include "mm/evicting.hh"
#include "mm/mm.hh"
#include "mm/page.hh"
#include "mm/thread_slab_cache.hh"
#include <cstdlib>
#include <iostream>
#include <string>

namespace safe {

TestConfig test_config;

void SafeConfig::add_option(char short_name, std::string long_name, std::string desc, bool has_arg, int arg_no) {
    if (short_name == ' ') {
        for (auto i = options.begin(); i != options.end(); i++) {
            if (i->long_name == long_name) {
                common::error("Option %s already exists", long_name.c_str());
                std::exit(1);
            }

            if (arg_no == i->arg_no) {
                common::error("Argument number %d already exists", arg_no);
                std::exit(1);
            }
        }
        options.push_back(Option{short_name, long_name, desc, has_arg, arg_no});
        return;
    }
    for (auto i = options.begin(); i != options.end(); i++) {
        if (i->short_name == short_name || i->long_name == long_name) {
            common::error("Option %c or %s already exists", short_name, long_name.c_str());
            std::exit(1);
        }

        if (arg_no == i->arg_no) {
            common::error("Argument number %d already exists", arg_no);
            std::exit(1);
        }
    }

    options.push_back(Option{short_name, long_name, desc, has_arg, arg_no});
}

void SafeConfig::add_options() {
    add_option('h', "help", "Print help message", false, 0);
    add_option('c', "capacity", "Capacity of local memory", true, 1);
    add_option('t', "threads_num", "Number of test threads", true, 2);
    add_option(' ', "local_mm", "Use SAFE as a local memory allocator", false, 3);
    add_option('r', "remote_capacity", "Capacity of remote memory", true, 4);
    add_option('f', "trace_file", "Trace name for testing", true, 5);
    add_option('g', "granularity", "Swap-in granularity [slab] [object]", true, 6);
    add_option('z', "object_size", "Object size", true, 7);
    add_option(' ', "border", "Border of self-coding and cross-coding, only used when granularity == object", true, 8);
    add_option(' ', "degraded", "Degraded mode, one machine will be assumed failed", false, 9);
    add_option(' ', "evictor_num", "Thread number of evicting", true, 10);
    add_option(' ', "rm_cmpct_num", "Thread number of remote compacting", true, 11);
    add_option(' ', "defrag", "Do defragmentation, only used when granularity == object", false, 12);
    add_option(' ', "td_cap", "", true, 13);
    add_option(' ', "max_local_used", "", true, 14);
    add_option(' ', "min_evicting_size", "", true, 15);
    add_option(' ', "max_thread_cache_size", "", true, 16);
    add_option(' ', "non-ft", "", false, 17);
    add_option(' ', "max_on_flight", "", true, 18);
    add_option(' ', "rep3", "", false, 19);
    add_option(' ', "no_gc", "", false, 20);
    add_option(' ', "default_release", "", false, 21);
}

SafeConfig::SafeConfig(int argc, char** argv) {
    argc --;
    argv ++;
    add_options();

    // Parse arguments from command line
    // Get the arg_no and arg
    for (int i = 0; i < argc; i ++) {
        int cur_arg_no = -1;
        std::string cur_arg;
        if (argv[i][0] == '-') {
            if (argv[i][1] == '-') {
                // Long option
                std::string long_name = argv[i] + 2;
                for (auto j = options.begin(); j != options.end(); j++) {
                    if (j->long_name == long_name) {
                        if (j->has_arg) {
                            if (i + 1 < argc) {
                                cur_arg = argv[i + 1];
                            } else {
                                common::error("Option %s needs an argument", long_name.c_str());
                                std::exit(1);
                            }
                            i++;
                        } else {
                            cur_arg = "";
                        }
                        cur_arg_no = j->arg_no;
                    }
                }
            } else {
                // Short option
                char short_name = argv[i][1];
                for (auto j = options.begin(); j != options.end(); j++) {
                    if (j->short_name == short_name) {
                        if (j->has_arg) {
                            if (i + 1 < argc) {
                                cur_arg = argv[i + 1];
                            } else {
                                common::error("Option %c needs an argument", short_name);
                                std::exit(1);
                            }
                            i++;
                        } else {
                            cur_arg = "";
                        }
                        cur_arg_no = j->arg_no;
                    }
                }
            }
        }
        do_option(cur_arg_no, cur_arg);
    }
    check_options();
}

void SafeConfig::do_help() {
    std::cout << "Help message" << std::endl;
    for (auto opt : options) {
        std::cout << "-" << opt.short_name << ", --" << opt.long_name << " " << opt.desc << std::endl;
    }
}

void SafeConfig::do_option(int i, std::string cur_arg) {
    switch (i) {
        case 0:
            do_help();
            std::exit(0);
        case 1: {
            common::info("Capacity of Local Memory is %s", cur_arg.c_str());
            auto capacity = common::parse_size(cur_arg);
            if (capacity < 2 * MiB) {
                common::error("Capacity should be larger than 2MiB");
                std::exit(1);
            }
            if (capacity % 2 * MiB != 0) {
                common::error("Capacity should be multiple of 2MiB");
                std::exit(1);
            }
            if (capacity > 50 * GiB) {
                common::error("Capacity should be less than 50GiB");
                std::exit(1);
            }
            max_pages_usage_local = capacity >> mm::page_shift_;
            break;
        }
        case 2: {
            test_config.thread_num = std::stoi(cur_arg);
            break;
        }
        case 3:
            local_only = true;
            break;
        case 4: {
            if (local_only) {
                common::error("Remote memory is not needed when using SAFE as a local memory allocator");
                std::exit(1);
            }
            common::info("Capacity of Remote Memory is %s", cur_arg.c_str());
            auto capacity = common::parse_size(cur_arg);
            if (capacity < 2 * MiB) {
                common::error("Capacity should be larger than 2MiB");
                std::exit(1);
            }
            if (capacity % 1 * GiB != 0) {
                common::error("Capacity should be multiple of 1GiB");
                std::exit(1);
            }
            if (capacity > 300 * GiB) {
                common::error("Capacity should be less than 50GiB");
                std::exit(1);
            }
            max_pages_usage_remote = capacity >> mm::page_shift_;
            break;
        }
        case 5: {
            if (test_config.trace_file_name != "") {
                common::error("Trace file name is already set");
                std::exit(1);
            }
            if (cur_arg == "") {
                common::error("Trace file name is empty");
                std::exit(1);
            }
            test_config.trace_file_name = cur_arg;
            common::info("Trace file name is %s", test_config.trace_file_name.c_str());
            break;
        }
        case 6: {
            if (cur_arg == "slab") {
                granularity = Granularity::slab_granularity;
            } else if (cur_arg == "object") {
                granularity = Granularity::object_granularity;
            } else {
                common::error("Granularity should be slab or object");
                std::exit(1);
            }
            break;
        }
        case 7: {
            if (cur_arg == "") {
                common::error("Object size is empty");
                std::exit(1);
            }
            test_config.obj_size = common::parse_size(cur_arg);
            if (test_config.obj_size > 256 * KiB) {
                common::error("Not support object size larger than 256KiB yet :(, because we only implemented allocate object within size class");
                std::exit(1);
            }
            break;
        }
        case 8: {
            if (cur_arg == "") {
                common::error("Border is empty");
                std::exit(1);
            }
            auto border = common::parse_size(cur_arg);
            if (border < 0) {
                common::error("Border should be larger than 0");
                std::exit(1);
            }
            border_size = border;
            break;
        }
        case 9: {
            degraded_mode = true;
            break;
        }
        case 10: {
            if (cur_arg == "") {
                common::error("Evictor thread number is empty");
                std::exit(1);
            }
            evict_threads_num = std::stoi(cur_arg);
            if (evict_threads_num <= 0) {
                common::error("Evictor thread number should be larger than 0");
                std::exit(1);
            }
            break;
        }
        case 11: {
            if (cur_arg == "") {
                common::error("Remote memory compaction thread number is empty");
                std::exit(1);
            }
            remote_compaction_threads_num = std::stoi(cur_arg);
            if (remote_compaction_threads_num <= 0) {
                common::error("Remote memory compaction thread number should be larger than 0");
                std::exit(1);
            }
            remote_memory_compaction = true;
            break;
        }
        case 12: {
            remote_memory_defrag = true;
            break;
        }
        case 13: {
            test_config.td_cap = common::parse_size(cur_arg);
            break;
        }
        case 14:{
            mm::alloc_threshold = max_local_used;
            break;
        }
        case 15: {
            min_evicting_size = std::stoi(cur_arg);
            break;
        }
        case 16: {
            max_cache_size_per_size_class = common::parse_size(cur_arg);
            break;
        }
        case 17: {
            RELEASE_SLAB_ON_SWAPPING = 1;
            mm::if_non_ft = 1;
            break;
        }
        case 18: {
            mm::max_on_flight_reqs = std::stoi(cur_arg);
            break;
        }
        case 19: {
            RELEASE_SLAB_ON_SWAPPING = 1;
            mm::if_rep = 1;
            if_release_stripe = 1;
            break;
        }
        case 20: {
            RELEASE_SLAB_ON_SWAPPING = 1;
            break;
        }
        case 21: {
            mm::default_release = true;
            break;
        }
        default:{
            common::error("Unknown option");
            std::exit(1);
        }
    }
}

void SafeConfig::check_options() {
    if (max_pages_usage_local == 0) {
        common::error("Capacity of Local Memory is not set");
        std::exit(1);
    }

    if (max_pages_usage_remote == 0 && !local_only) {
        common::error("Capacity of Remote Memory is not set");
        std::exit(1);
    }

    if (granularity != Granularity::slab_granularity && granularity != Granularity::object_granularity) {
        common::error("Granularity should be slab or object");
        std::exit(1);
    }

    // if (granularity == Granularity::slab_granularity && degraded_mode) {
    //     common::error("Degraded mode is not supported in slab granularity yet");
    //     std::exit(1);
    // }
}

} // namespace safe