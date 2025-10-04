#!/usr/bin/env python3
# filepath: /home/hongkang/safe/scripts/remote_prerequisites.py

import os
import re
import sys
from typing import Tuple, Optional, List
from remote.remote_cmd_exe import RemoteCommandExecutor

def check_remote_prerequisites(server_ip: str, required_memory_mb: int) -> Tuple[int, str, str]:
    """
    Remotely check prerequisites for RDMA applications and return NUMA binding parameters.
    
    Args:
        server_ip: Remote server IP to check
        required_memory_mb: Required memory size (MB)
    
    Returns:
        Tuple containing the following:
        - RDMA NIC NUMA node
        - CPU parameter for numactl (e.g., "--cpunodebind=0")
        - Memory parameter for numactl (e.g., "--membind=0")
    
    Raises:
        RuntimeError: If prerequisites are not met
    """
    executor = RemoteCommandExecutor(server_ip)
    
    # Step 1: Find RDMA NIC and its NUMA node on remote server
    rnic_numa_node = find_remote_rdma_nic_numa_node(executor)
    if rnic_numa_node is None:
        raise RuntimeError(f"RDMA NIC not found on server {server_ip}")
    
    # Step 2: Check if there are enough hugepages on the NUMA node
    if not check_remote_hugepages(executor, rnic_numa_node, required_memory_mb):
        raise RuntimeError(f"Not enough hugepages on NUMA node {rnic_numa_node}")
    
    # Step 3: Return NUMA node and numactl parameters
    cpu_param = f"--cpunodebind={rnic_numa_node}"
    mem_param = f"--membind={rnic_numa_node}"
    
    return rnic_numa_node, cpu_param, mem_param

def find_remote_rdma_nic_numa_node(executor: RemoteCommandExecutor) -> Optional[int]:
    """
    Find the NUMA node where the RDMA NIC is located on the remote server.
    
    Args:
        executor: Remote command executor
    
    Returns:
        NUMA node ID, or None if RDMA NIC is not found
    """
    # Check if infiniband directory exists
    ret_code, stdout, stderr = executor.execute_sync("ls -la /sys/class/infiniband 2>/dev/null || echo 'NOT_EXIST'")
    if "NOT_EXIST" in stdout:
        return None
    
    # List all RDMA devices
    ret_code, stdout, stderr = executor.execute_sync("ls /sys/class/infiniband")
    if ret_code != 0 or not stdout.strip():
        return None
    
    # For simplicity, use the first RDMA device found
    rdma_device = stdout.strip().split()[0]
    
    # Find the NUMA node of the device
    ret_code, stdout, stderr = executor.execute_sync(
        f"cat /sys/class/infiniband/{rdma_device}/device/numa_node 2>/dev/null || echo -1"
    )
    
    numa_node = stdout.strip()
    if numa_node != "-1" and numa_node.isdigit():
        return int(numa_node)
    
    # If numa_node file doesn't exist, try to extract from path
    ret_code, stdout, stderr = executor.execute_sync(
        f"readlink -f /sys/class/infiniband/{rdma_device}/device"
    )
    if ret_code == 0:
        real_path = stdout.strip()
        match = re.search(r'/node(\d+)/', real_path)
        if match:
            return int(match.group(1))
    
    # Default to NUMA node 0 if node cannot be determined
    return 0

def check_remote_hugepages(executor: RemoteCommandExecutor, numa_node: int, required_memory_mb: int) -> bool:
    """
    Check if there are enough hugepages available on the specified NUMA node.
    
    Args:
        executor: Remote command executor
        numa_node: NUMA node to check
        required_memory_mb: Required memory (MB)
    
    Returns:
        True if there are enough hugepages available, False otherwise
    """
    hugepage_dir = f"/sys/devices/system/node/node{numa_node}/hugepages"
    
    # Check if hugepages directory exists
    ret_code, stdout, stderr = executor.execute_sync(f"ls -la {hugepage_dir} 2>/dev/null || echo 'NOT_EXIST'")
    if "NOT_EXIST" in stdout:
        return False
    
    # Find directory for 2MB hugepages (usually hugepages-2048kB)
    ret_code, stdout, stderr = executor.execute_sync(f"ls {hugepage_dir}")
    if ret_code != 0:
        return False
    
    hugepage_sizes = stdout.strip().split()
    two_mb_dir = None
    
    for size_dir in hugepage_sizes:
        if '2048' in size_dir:
            two_mb_dir = size_dir
            break
    
    if not two_mb_dir:
        return False
    
    # Get the number of hugepages
    nr_hugepages_path = f"{hugepage_dir}/{two_mb_dir}/nr_hugepages"
    ret_code, stdout, stderr = executor.execute_sync(f"cat {nr_hugepages_path}")
    if ret_code != 0:
        return False
    
    try:
        nr_hugepages = int(stdout.strip())
        
        # Calculate memory size of hugepages (2MB each)
        hugepage_memory_mb = nr_hugepages * 2
        
        # Check if there is enough memory
        return hugepage_memory_mb >= required_memory_mb
    except ValueError:
        return False

def get_remote_numa_cpus(executor: RemoteCommandExecutor, numa_node: int) -> List[int]:
    """
    Get a list of CPUs belonging to a specific NUMA node.
    
    Args:
        executor: Remote command executor
        numa_node: NUMA node ID
    
    Returns:
        List of CPU IDs
    """
    ret_code, stdout, stderr = executor.execute_sync('numactl --hardware')
    if ret_code != 0:
        return []
    
    # Find CPU list for the specified node
    node_pattern = re.compile(r'node ' + str(numa_node) + r' cpus: ([\d\s]+)')
    match = node_pattern.search(stdout)
    if match:
        cpu_list = match.group(1).strip().split()
        return [int(cpu) for cpu in cpu_list]
    return []
