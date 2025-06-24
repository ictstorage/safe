import os
import subprocess
from remote.remote_prerequisites import check_remote_prerequisites

session_name = "safe"
def start_tmux_layout():
    # Check if the tmux session already exists
    tmux_ls = subprocess.run(["tmux", "ls"], capture_output=True, text=True)
    if session_name in tmux_ls.stdout:
        # Kill the existing tmux session
        subprocess.run(["tmux", "kill-session", "-t", session_name])
    # Create a new tmux session and run the command
    subprocess.run(["tmux", "new-session", "-d", "-s", session_name])

    # Set two windows CN and MNs
    subprocess.run(["tmux", "new-window", "-t", f"{session_name}:1", "-n", "CN"])
    subprocess.run(["tmux", "new-window", "-t", f"{session_name}:2", "-n", "MNs"])
    # Delete the default window 0
    subprocess.run(["tmux", "kill-window", "-t", f"{session_name}:0"])

    # Set status bar color set -g status-bg colour240
    subprocess.run(["tmux", "set", "-g", "status-bg", "colour240"])

def start_safe_mn_runtime():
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

    # Select the MNs window
    subprocess.run(["tmux", "select-window", "-t", f"{session_name}:2"])

    for i, ip in enumerate(ip_list):
        try:
            if (i != 0):
                # Create a new pane in the MN window
                subprocess.run(["tmux", "split-window", "-t", f"{session_name}:2"])
                subprocess.run(["tmux", "select-layout", "-t", f"{session_name}:2", "tiled"])
            subprocess.run(["tmux", "send-keys", "-t", f"{session_name}:2", f"ssh {ip}", "C-m"])
            subprocess.run(["tmux", "send-keys", "-t", f"{session_name}:2", "cd ~/safe", "C-m"])
            subprocess.run(["tmux", "send-keys", "-t", f"{session_name}:2", "numactl " + cpu_param_list[i] + " " + mem_param_list[i] + " ./build_release/mn/safe_mn_runtime", "C-m"])
        except Exception as e:
            print(f"Error starting MN runtime on {ip}: {e}")

    # Bind key tmux bind s setw synchronize-panes
    subprocess.run(["tmux", "bind", "s", "setw", "synchronize-panes"])

if __name__ == "__main__":
    start_tmux_layout()
    start_safe_mn_runtime()
    subprocess.run(["tmux", "attach-session", "-t", session_name])
