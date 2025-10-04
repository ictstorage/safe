import subprocess
import sys
import os
import time
from remote.remote_cmd_exe import RemoteCommandExecutor

#!/usr/bin/env python3


def kill_processes_on_server(server, process_name="safe_mn_runtime", quiet=0):

    executor = RemoteCommandExecutor(server)

    """Kill all processes matching process_name on the server"""
    if (quiet == 0):
        print(f"\n{'=' * 50}")
        print(f"Processing server: {server}")
        print(f"{'=' * 50}")
    
    # SSH command to find and kill processes
    # Send pgrep -f {process_name} to find all processes matching the name
    ret, stdout, stderr = executor.execute_sync(f"pgrep -f {process_name}")
    if stdout.strip() == "":
        if quiet == 0:
            print(f"No {process_name} processes found.")
        return True
    pids = stdout.strip().split("\n")
    # If no processes are found, exit with status 0
    if not pids:
        if quiet == 0:
            print(f"No {process_name} processes found.")
        return True
    # Otherwise, kill each process with kill -9
    for pid in pids:
        if quiet == 0:
            print(f"Killing process {pid}...")
        ret, stdout, stderr = executor.execute_sync(f"kill -9 {pid}")
        if ret == 0:
            if quiet == 0:
                print(f"Process {pid} killed successfully.")
        else:
            print(f"Failed to kill process {pid}.")

    # Verify that all processes were killed
    ret, stdout, stderr = executor.execute_sync(f"pgrep -f {process_name}")
    if stdout == "":
        if quiet == 0:
            print(f"All {process_name} processes have been killed.")
            print(f"{'=' * 50}")
        return True
    else:
        print(f"Failed to kill all {process_name} processes.")
        print(f"{'=' * 50}")
        return False

def main():
    script_dir = os.path.dirname(os.path.abspath(__file__))
    ip_file = os.path.join(script_dir, "../../remote_ips.txt")
    
    if not os.path.exists(ip_file):
        print(f"Error: File {ip_file} not found.")
        return 1
    
    with open(ip_file, 'r') as f:
        servers = [line.strip() for line in f if line.strip() and not line.strip().startswith('#')]
    
    if not servers:
        print(f"No servers found in {ip_file}")
        return 1
    
    print(f"Found {len(servers)} servers to process")
    
    # Process each server
    start_time = time.time()
    successful = 0
    failed = 0
    
    for server in servers:
        if kill_processes_on_server(server):
            successful += 1
        else:
            failed += 1
    
    elapsed_time = time.time() - start_time
    return 0 if failed == 0 else 1

if __name__ == "__main__":
    sys.exit(main())