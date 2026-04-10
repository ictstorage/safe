# SAFE (Size-Aware Far Memory)

This repository contains the implementation and evaluation artifacts for our paper "Size-Aware Far Memory with Erasure Coding".

## Prerequisites
- SSH without password for all nodes
- python3 and pip3
- rdma-core
- isal
- numactl
- Intel tbb

## Installation and Setup

SAFE runs on 1 compute node and 6 memory nodes.
To get started with SAFE, follow these steps:

1. Download the repository to all nodes.

2. Navigate to the project directory:
    ```sh
    cd SAFE
    ```
3. Build SAFE
    ```sh
    python3 scripts/build.sh 
    ```
4. RDMA config

    Compute nodes:
    ```sh
    python3 scripts/rdma_info.py > rdma_config.json
    ```
    Memory nodes:
    ```sh
    python3 scripts/rdma_info.py --mn > rdma_config.json
    ```
5. Setup hugepages

    For each node, run the following command to setup hugepages:
    ```sh
    echo 4096 > /sys/devices/system/node/nodeX/hugepages/hugepages-2048kB/nr_hugepages
    ```
    X is the numa_node id, use the numa_node id of RNIC to make sure binding the memory and RNIC to the same node. You can check the NUMA node of the RNIC by running the following command:

    ```sh
    # Only run on the compute node
    python3 scripts/start_tmux.py
    ```
    It will check the hugepage and NUMA configuration on each memory nodes. Then it will write the configuration into `/tmp/remote_prerequisites.txt`. You can check the file and make sure the hugepage and NUMA configuration is correct.


## Evaluation
Run the exp scripts on compute node. The script will start and kill MN runtime automatically.
### Microbechmarks
```sh
python3 exp/microbench.py
```
### Twitter Trace
You need to download the Twitter trace for the experiment.
Follow the instructions in third-party/twitter-trace/README.md to download the trace and put the trace file in `third-party/twitter-trace/`. Then you can run the following command to run the Twitter trace experiment:
```sh
python3 exp/kvbench.py
```

### Run Carbink 
We specify the aruments for Carbink in the `exp/microbench.py` and `exp/kvbench.py` files.
```py
config['Carbink'] = {
	'granularity' : 'slab',
	'if_defrag' : False, # No span-internal GC
	'rm_cmpct_num' : str(gc_threads_num)
}
```

### Run Hydra(obj) and Rep3
We specify the aruments for them in the `exp/microbench.py` and `exp/kvbench.py` files.
```py
config['Hydra(obj)'] = {
	'granularity' : 'object',
	'if_defrag' : True,
	'rm_cmpct_num' : str(gc_threads_num),
	'border' : '32B'
}

config ['Rep3'] = {
	'granularity' : 'object',
	'if_rep' : 'rep3',
}
```


## Configuration

### Config Span Size
Span size is determined in compilation time. You can adjust the span size by modifying the `SPAN_SHIFT` variable in the `page.hh` file and recompiling the project.

### Other Configurations
Other configurations, such as the thread count, can be adjusted in the the command line arguments when running the experiments. You can check the `src/safe_config.cc` file for more details on the available configurations and their default values.

## Contact

For any questions or inquiries, please contact us at [anonymous@anonymous.com](mailto:email@example.com).
