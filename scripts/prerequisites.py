import os
import subprocess
import re
import sys
from typing import Tuple, Optional, Dict, List

#!/usr/bin/env python3


def check_prerequisites(required_memory_mb: int) -> Tuple[int, str, str]:
    """
    Check prerequisites for RDMA applications and return NUMA binding parameters.
    
    Args:
        required_memory_mb: Required memory size in megabytes
    
    Returns:
        Tuple containing:
        - RDMA NIC NUMA node
        - CPU parameter for numactl (e.g., "--cpunodebind=0")
        - Memory parameter for numactl (e.g., "--membind=0")
    
    Raises:
        RuntimeError: If prerequisites are not met
    """
    # Step 1: Find the RDMA NIC and its NUMA node
    rnic_numa_node = find_rdma_nic_numa_node()
    if rnic_numa_node is None:
        raise RuntimeError("No RDMA NIC found on the system")
    
    # Step 2: Check if there are enough hugepages on the NUMA node
    if not check_hugepages(rnic_numa_node, required_memory_mb):
        raise RuntimeError(f"Not enough hugepages on NUMA node {rnic_numa_node}")
    
    # Step 3: Return the NUMA node and numactl parameters
    cpu_param = f"--cpunodebind={rnic_numa_node}"
    mem_param = f"--membind={rnic_numa_node}"
    
    return rnic_numa_node, cpu_param, mem_param

def find_rdma_nic_numa_node() -> Optional[int]:
    """
    Find the NUMA node where the RDMA NIC is located.
    
    Returns:
        NUMA node ID or None if no RDMA NIC found
    """
    # Check if the infiniband directory exists
    if not os.path.exists("/sys/class/infiniband"):
        return None
    
    # List all RDMA devices
    rdma_devices = os.listdir("/sys/class/infiniband")
    if not rdma_devices:
        return None
    
    # For simplicity, use the first RDMA device found
    rdma_device = rdma_devices[0]
    
    # Find the NUMA node for the device
    try:
        device_path = f"/sys/class/infiniband/{rdma_device}/device"
        real_path = os.path.realpath(device_path)
        
        # Extract NUMA node information
        numa_node_path = os.path.join(real_path, "numa_node")
        if os.path.exists(numa_node_path):
            with open(numa_node_path, 'r') as f:
                numa_node = int(f.read().strip())
                return numa_node
        
        # If numa_node file doesn't exist, try to extract from the path
        match = re.search(r'/node(\d+)/', real_path)
        if match:
            return int(match.group(1))
        
        # Default to NUMA node 0 if we can't determine the node
        return 0
    
    except (IOError, ValueError) as e:
        print(f"Error finding NUMA node: {e}")
        return None

def check_hugepages(numa_node: int, required_memory_mb: int) -> bool:
    """
    Check if there are enough hugepages available on the specified NUMA node.
    
    Args:
        numa_node: NUMA node to check
        required_memory_mb: Required memory in megabytes
    
    Returns:
        True if enough hugepages are available, False otherwise
    """
    hugepage_dir = f"/sys/devices/system/node/node{numa_node}/hugepages"
    
    # Check if hugepages directory exists
    if not os.path.exists(hugepage_dir):
        return False
    
    # Find directories for 2MB hugepages (usually hugepages-2048kB)
    hugepage_sizes = os.listdir(hugepage_dir)
    two_mb_dir = None
    
    for size_dir in hugepage_sizes:
        if '2048' in size_dir:
            two_mb_dir = size_dir
            break
    
    if not two_mb_dir:
        return False
    
    # Get the number of hugepages
    nr_hugepages_path = f"{hugepage_dir}/{two_mb_dir}/nr_hugepages"
    try:
        with open(nr_hugepages_path, 'r') as f:
            nr_hugepages = int(f.read().strip())
        
        # Calculate the memory size of the hugepages (2MB each)
        hugepage_memory_mb = nr_hugepages * 2
        
        # Check if we have enough memory
        return hugepage_memory_mb >= required_memory_mb
    
    except (IOError, ValueError) as e:
        print(f"Error checking hugepages: {e}")
        return False

def get_numa_cpus(numa_node: int) -> List[int]:
    """
    Get the list of CPUs belonging to a specific NUMA node.
    
    Args:
        numa_node: NUMA node ID
    
    Returns:
        List of CPU IDs
    """
    try:
        result = subprocess.run(['numactl', '--hardware'], capture_output=True, text=True)
        output = result.stdout
        
        # Find CPU list for the specified node
        node_pattern = re.compile(r'node ' + str(numa_node) + r' cpus: ([\d\s]+)')
        match = node_pattern.search(output)
        if match:
            cpu_list = match.group(1).strip().split()
            return [int(cpu) for cpu in cpu_list]
        return []
    
    except (subprocess.SubprocessError, ValueError):
        return []

# Example of how this can be called from another script
if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("Usage: python prerequisites.py <required_memory_mb>")
        sys.exit(1)
    
    try:
        required_mem = int(sys.argv[1])
        numa_node, cpu_param, mem_param = check_prerequisites(required_mem)
        cpus = get_numa_cpus(numa_node)
        
        print(f"RDMA NIC NUMA Node: {numa_node}")
        print(f"CPU parameter: {cpu_param}")
        print(f"Memory parameter: {mem_param}")
        print(f"CPUs on node {numa_node}: {cpus}")
    except Exception as e:
        print(f"Error: {e}")
        sys.exit(1)