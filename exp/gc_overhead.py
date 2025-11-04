import subprocess
import re
import sys
from remote.start_mn_nohup import start_all_mn_runtime
from remote.start_mn_nohup import kill_all_mn_runtime
import server_coor
import time

all_threads_count = 48
print_output = False
# print_output = True
wait_time = 0
def run_experiments():
    # Configuration
    application_threads_num = 32
    evicting_threads_num = 8
    filtering_threads_num = 4
    gc_threads_num = 4
    lats = []
    usage = []

    baselines = ['Carbink', 'SAFE']
    workloads = ['third-party/twitter_trace/cluster6-50m',
                 'third-party/twitter_trace/cluster8-50m',
                 'third-party/twitter_trace/cluster9-50m']
    workloads_amount = [450 * 1024 * 1024, 560 * 1024 * 1024, 200 * 1024 * 1024] # in bytes
    workload_use = [0, 1, 2]
    workload_use = [2]
    ratios = [0.2]
    config = {}

    config['Carbink'] = {
        'granularity' : 'slab',
        'if_defrag' : False,
        'rm_cmpct_num' : str(gc_threads_num)
    }
    config['SAFE'] = {
        'granularity' : 'object',
        'if_defrag' : True,
        'rm_cmpct_num' : str(gc_threads_num),
        'border' : '8KiB'
    }

    # Base command parts (excluding -z and --border)
    base_command_parts = [
        "numactl", "--cpunodebind=0", "--membind=0",
        "./build_release/test/workload/test_twitter_trace_same_amout",
    ]

    print("[EXP]Starting experiments...")
    print("=" * 40)

    results_summary = []
    for workload in workload_use:
        command_workload = base_command_parts.copy()
        command_workload += ["-f", workloads[workload]]
        if workload == 2:
            command_workload += ["--td_cap", "100MiB"]

        if workload == 0:
            command_workload += ["--max_thread_cache_size", "64KiB"]
        elif workload == 1:
            command_workload += ["--max_thread_cache_size", "8KiB"]
        elif workload == 2:
            command_workload += ["--max_thread_cache_size", "1KiB"]

        for ratio in ratios:
            local_capacity = workloads_amount[workload] * ratio
            # Covert to MiB string
            local_capacity_mib_str = f"{int(local_capacity / (1024 * 1024))}MiB"

            for baseline in baselines:
                command = command_workload.copy()
                duration_str = ""
                # Add baseline-specific parameters
                command += ["-c", local_capacity_mib_str]
                command += ["-r", "300GiB"]
                command += ["-g", config[baseline]['granularity']]
                command += ["-t", str(application_threads_num)]
                command += ["--evictor_num", str(evicting_threads_num)]
                if 'if_defrag' in config[baseline] and config[baseline]['if_defrag']:
                    command.append("--defrag")
                if 'rm_cmpct_num' in config[baseline]:
                    command += ["--rm_cmpct_num", config[baseline]['rm_cmpct_num']]
                if 'border' in config[baseline]:
                    command += ["--border", config[baseline]['border']]
                if 'if_non_ft' in config[baseline]:
                    command += ["--non-ft"]
                if 'degraded' in config[baseline]:
                    command += ["--degraded"]
                print(f"[EXP]: command for baseline '{baseline}': {' '.join(command)}")
                try:
                    # Start the MN runtime on the remote server
                    start_all_mn_runtime(1)
                    time.sleep(2)
                    print("[EXP]MN runtime started successfully.")
                    print(f"[EXP]Executing: {' '.join(command)}")

                    # Execute the command
                    # capture_output=True to get stdout/stderr in result object
                    # text=True to decode output as string (UTF-8 by default)
                    # check=False to manually handle non-zero exit codes, otherwise it raises CalledProcessError
                    process = subprocess.run(command, capture_output=True, text=True, check=False)

                    # Print the command's full stdout and stderr to the console
                    # Showing what the experiment produced.
                    if print_output and process.stdout:
                        print("--- Experiment STDOUT ---")
                        print(process.stdout.strip())
                        print("--- End of STDOUT ---")
                    
                    if process.stderr:
                        print("--- Experiment STDERR ---")
                        print(process.stderr.strip())
                        print("--- End of STDERR ---")

                    # Extract throughput from stdout
                    throughput = None
                    for line in process.stdout.splitlines():
                        if "[Duration]" in line:
                            print(f"[EXP]Baseline: {baseline}, Workload: {workload}, Ratio: {ratio}, {line.strip()}")
                            duration_str = line.strip()
                        if "[GC]" in line:
                            print(f"[EXP]Baseline: {baseline}, Workload: {workload}, Ratio: {ratio}, {line.strip()}")
                            usage.append({'Baseline': baseline, 'Workload': workload, 'Ratio': ratio, 'Duration': duration_str, 'GC': line.strip()})
                except Exception as e:
                    print(f"[EXP]An unexpected error occurred while running/processing")
                print("-" * 40)

    with open('gc_overhead.txt', 'w') as f:
        for item in usage:
            line = f"{item['Baseline']} {item['Workload']} {item['Ratio']} {item['Duration']} {item['GC']}\n"
            f.write(line)
    print("All experiments finished.")

if __name__ == "__main__":
    degraded = False
    if len(sys.argv) > 1 and sys.argv[1] == "--degraded":
        degraded = False
        print("[EXP]Running experiments without degraded mode.")
    else:
        print("[EXP]Running experiments without degraded mode.")
    print("waiting...")
    time.sleep(wait_time)
    print("start")
    c = server_coor.Coordinator()
    exc = True# Set to True if you want to use exclusive lock
    # if you want to wait for the lock, use c.lock instead
    server_list = ["48", "35", "36", "42", "49", "45"]
    if c.trylock(server_list, is_exclusive=exc):
        try:
            # do your experiment
            run_experiments()
        except:
            print("An error occurred during the experiments.")
            # print the exception message
            import traceback
            traceback.print_exc()
        finally:
            c.unlock(server_list, is_exclusive=exc)
    else:
        print("failed to acquire server_coordinator's lock")
    kill_all_mn_runtime(1)
