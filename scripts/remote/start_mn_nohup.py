from remote.remote_cmd_exe import RemoteCommandExecutor
from remote.remote_prerequisites import check_remote_prerequisites
from remote.kill_all import kill_processes_on_server
import os

def start_mn_runtime(server_ip, cpu_param, mem_param, quiet):
    """
    Args:
        server_ip: Remote server IP address
        cpu_param: CPU parameter for numactl
        mem_param: Memory parameter for numactl
    """
    kill_processes_on_server(server_ip, "safe_mn_runtime", quiet)
    executor = RemoteCommandExecutor(server_ip)
    executor.execute_async(f"numactl {cpu_param} {mem_param} ./safe/build_release/mn/safe_mn_runtime safe/rdma_config.json")

def kill_all_mn_runtime(quiet=0):
    # Read remote_ips.txt
    remote_ip_list = []
    try:
        with open("remote_ips.txt", "r") as f:
            for line in f:
                ip = line.strip()
                if ip:  # Only add non-empty lines
                    remote_ip_list.append(ip)
    except FileNotFoundError:
        print("Error: remote_ips.txt file not found")
    except Exception as e:
        print(f"Error reading remote_ips.txt: {e}")

    for ip in remote_ip_list:
        kill_processes_on_server(ip, "safe_mn_runtime", quiet)

def start_all_mn_runtime(quiet=0):
    # Read remote_ips.txt
    remote_ip_list = []
    try:
        with open("remote_ips.txt", "r") as f:
            for line in f:
                ip = line.strip()
                if ip:  # Only add non-empty lines
                    remote_ip_list.append(ip)
    except FileNotFoundError:
        print("Error: remote_ips.txt file not found")
    except Exception as e:
        print(f"Error reading remote_ips.txt: {e}")

    # Check prerequisites on each remote server

    # Check if /tmp/remote_prerequisites.txt exists on local machine
    # Or if timestamps of remote_ips.txt is newer than /tmp/remote_prerequisites.txt
    if not os.path.exists("/tmp/remote_prerequisites.txt") or \
            os.path.getmtime("remote_ips.txt") > os.path.getmtime("/tmp/remote_prerequisites.txt"):
        # Create /tmp/remote_prerequisites.txt, and write the output of check_remote_prerequisites to it
        # server_ip, numa_node, cpu_param, mem_param
        print("Checking prerequisites on remote servers...")
        with open("/tmp/remote_prerequisites.txt", "w") as f:
            for ip in remote_ip_list:
                try:
                    numa_node, cpu_param, mem_param = check_remote_prerequisites(ip, 1024)
                    f.write(f"{ip},{numa_node},{cpu_param},{mem_param}\n")
                except Exception as e:
                    f.write(f"Error checking prerequisites on {ip}: {e}\n")

    # Start MN runtime on each remote server
    # Read /tmp/remote_prerequisites.txt
    ip_list = []
    cpu_param_list = []
    mem_param_list = []
    try:
        with open("/tmp/remote_prerequisites.txt", "r") as f:
            for line in f:
                if line.startswith("Error"):
                    print(line.strip())
                    continue
                ip, numa_node, cpu_param, mem_param = line.strip().split(",")
                ip_list.append(ip)
                cpu_param_list.append(cpu_param)
                mem_param_list.append(mem_param)
    except FileNotFoundError:
        print("Error: /tmp/remote_prerequisites.txt file not found")

    for i, ip in enumerate(ip_list):
        try:
            start_mn_runtime(ip, cpu_param_list[i], mem_param_list[i], quiet)
        except Exception as e:
            print(f"Error starting MN runtime on {ip}: {e}")