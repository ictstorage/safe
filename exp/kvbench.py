import subprocess
import re
import sys
from remote.start_mn_nohup import start_all_mn_runtime
from remote.start_mn_nohup import kill_all_mn_runtime
import server_coor
import time

all_threads_count = 48
print_output = False
print_output = True
wait_time = 0
def run_experiments(workload_idx, degraded=False):
    # Configuration
    application_threads_num = 32
    evicting_threads_num = 8
    # application_threads_num = 8
    # evicting_threads_num = 32
    filtering_threads_num = 4
    gc_threads_num = 4
    lats = []
    usage = []

    baselines = ['Non-FT', 'Rep3', 'Carbink', 'Carbink-degraded', 'EC-Cache', 'EC-Cache-degraded', 'SAFE', 'SAFE-degraded']
    # baselines = ['Carbink', 'Carbink-degraded', 'EC-Cache', 'EC-Cache-degraded', 'SAFE', 'SAFE-degraded']
    # baselines = ['Carbink', 'Carbink-degraded']
    # baselines = ['Non-FT', 'Carbink', 'EC-Cache', 'SAFE']
    baselines = ['SAFE']
    workloads = ['third-party/twitter_trace/cluster6-50m',
                 'third-party/twitter_trace/cluster8-50m',
                 'third-party/twitter_trace/cluster9-50m']
    workloads_amount = [450 * 1024 * 1024, 560 * 1024 * 1024, 200 * 1024 * 1024] # in bytes
    workload_use = 0
    # workload_use = workload_idx # index to workloads and workloads_amount
    ratios = [0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 1.0] # 9 points
    ratios = [0.2, 0.4, 0.6, 0.8, 1.0] # 5 points
    ratios = [0.2] # 5 points
    config = {}
    config ['Non-FT'] = {
        'granularity' : 'object',
        'if_non_ft' : 'non-ft',
    }

    config ['Rep3'] = {
        'granularity' : 'object',
        'if_rep' : 'rep3',
    }
    config['Carbink'] = {
        'granularity' : 'slab',
        'if_defrag' : False,
        'rm_cmpct_num' : str(gc_threads_num)
    }
    # config['Carbink-degraded'] = {
    #     'granularity' : 'slab',
    #     'if_defrag' : False,
    #     'rm_cmpct_num' : str(gc_threads_num),
    #     'degraded' : True
    # }
    # config['Carbink'] = {
    #     'granularity' : 'slab',
    #     'no_gc' : True,
    # }
    # config['Carbink-degraded'] = {
    #     'granularity' : 'slab',
    #     'no_gc' : True,
    #     'degraded' : True
    # }
    config['SAFE'] = {
        'granularity' : 'object',
        'if_defrag' : True,
        'rm_cmpct_num' : str(gc_threads_num),
        'border' : '8KiB'
    }

    # config['SAFE'] = {
    #     'granularity' : 'object',
    #     'no_gc': True,
    #     'border' : '8KiB',
    # }
    # config['SAFE'] = {
    #     'granularity' : 'object',
    #     'if_defrag' : True,
    #     'rm_cmpct_num' : str(gc_threads_num),
    #     'default_gc': True,
    #     'border' : '8KiB'
    # }

    # config['SAFE-degraded'] = {
    #     'granularity' : 'object',
    #     'no_gc': True,
    #     'border' : '8KiB',
    #     'degraded' : True
    # }

    # config['SAFE-degraded'] = {
    #     'granularity' : 'object',
    #     'if_defrag' : True,
    #     'rm_cmpct_num' : str(gc_threads_num),
    #     'default_gc': True,
    #     'border' : '8KiB',
    #     'degraded' : True
    # }

   # config['SAFE-degraded'] = {
    #     'granularity' : 'object',
    #     'if_defrag' : True,
    #     'rm_cmpct_num' : str(gc_threads_num),
    #     'border' : '8KiB',
    #     'degraded' : True
    # }

    # config['SAFE-degraded'] = {
    #     'granularity' : 'object',
    #     'no_gc': True,
    #     'border' : '8KiB',
    #     'degraded' : True
    # }

    # config['EC-Cache'] = {
    #     'granularity' : 'object',
    #     'if_defrag' : True,
    #     'rm_cmpct_num' : str(gc_threads_num),
    #     'default_gc': True,
    #     'border' : '32B'
    # }
    # config['EC-Cache-degraded'] = {
    #     'granularity' : 'object',
    #     'if_defrag' : True,
    #     'rm_cmpct_num' : str(gc_threads_num),
    #     'default_gc': True,
    #     'border' : '32B',
    #     'degraded': True
    # }

    # config['EC-Cache'] = {
    #     'granularity' : 'object',
    #     'if_defrag' : True,
    #     'rm_cmpct_num' : str(gc_threads_num),
    #     'border' : '32B'
    # }
    # config['EC-Cache-degraded'] = {
    #     'granularity' : 'object',
    #     'if_defrag' : True,
    #     'rm_cmpct_num' : str(gc_threads_num),
    #     'border' : '32B',
    #     'degraded': True
    # }

    # config['EC-Cache'] = {
    #     'granularity' : 'object',
    #     'no_gc': True,
    #     'border' : '32B'
    # }
    config['EC-Cache-degraded'] = {
        'granularity' : 'object',
        'no_gc': True,
        'border' : '32B',
        'degraded': True
    }

    # Base command parts (excluding -z and --border)
    base_command_parts = [
        "numactl", "--cpunodebind=0", "--membind=0",
        "./build_release/test/workload/test_twitter_trace_same_amout",
    ]
    base_command_parts += ["-f", workloads[workload_use]]

    print("[EXP]Starting experiments...")
    print("=" * 40)

    results_summary = []
    if workload_use == 2:
        base_command_parts += ["--td_cap", "100MiB"]
        base_command_parts += ["--min_evicting_size", "8"]
    if workload_use == 0:
        base_command_parts += ["--max_thread_cache_size", "64KiB"]
    elif workload_use == 1:
        base_command_parts += ["--max_thread_cache_size", "8KiB"]
    elif workload_use == 2:
        base_command_parts += ["--max_thread_cache_size", "1KiB"]

    for ratio in ratios:
        local_capacity = workloads_amount[workload_use] * ratio
        # Covert to MiB string
        local_capacity_mib_str = f"{int(local_capacity / (1024 * 1024))}MiB"

        for baseline in baselines:
            command = base_command_parts.copy()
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
            if 'if_rep' in config[baseline]:
                command += ["--rep3"]
            if 'degraded' in config[baseline]:
                command += ["--degraded"]
            if 'no_gc' in config[baseline]:
                command += ["--no_gc"]
            if 'default_gc' in config[baseline]:
                command += ["--default_release"]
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
                    # Search if the line contains word "FINAL" and "throughput"
                    if "[FINAL]" in line and "Throughput" in line:
                        # Extract the throughput value splitting by spaces
                        # and taking the last part
                        throughput_value_str = line.split()[-2]
                        try:
                            throughput = float(throughput_value_str)
                            print(f"[EXP]Extracted throughput: {throughput:.2f} kops")
                            results_summary.append({
                                "system": baseline,
                                "ratio" : ratio,
                                "throughput_kops": throughput
                            })
                        except ValueError:
                            print(f"[EXP]Error: Could not convert throughput '{throughput_value_str}' to float.")
                            results_summary.append({
                                "system": baseline,
                                "ratio" : ratio,
                                "throughput_kops": "Conversion Error"
                            })
                    if "[Latency]" in line:
                        print(f"[EXP]Baseline: {baseline}, Ratio: {ratio}, {line.strip()}")
                        lats.append({'Baseline': baseline, 'Ratio': ratio, 'Latency': line.strip()})
                    if "[Usage]" in line:
                        print(f"[Usage]Baseline: {baseline}, Ratio: {ratio}, {line.strip()}")
                        usage.append({'Baseline': baseline, 'Ratio': ratio, 'Usage': line.strip()})
                if throughput is None: # If loop finished without finding the throughput line
                    print("[EXP]Warning: Throughput line not found in output.")
                    results_summary.append({
                        "system": baseline,
                        "ratio" : ratio,
                        "throughput_kops": "Not found"
                    })

            except FileNotFoundError:
                print(f"[EXP]Error: Command '{command_to_run[0]}' or script '{command_to_run[3]}' not found.")
                sys.exit("Exiting due to FileNotFoundError.") # Critical error, stop all tests
            except Exception as e:
                print(f"[EXP]An unexpected error occurred while running/processing")
                results_summary.append({
                    "system": baseline,
                    "ratio" : 0.5,
                    "throughput_kops": f"Script Error: {type(e).__name__}"
                })
            
            print("-" * 40)

    # Print the final summary of results
    print("\n" + "=" * 10 + " FINAL RESULTS SUMMARY " + "=" * 10)
    if results_summary:
        # Determine column widths for prettier printing
        system_width = max(len(baselines), max((len(r["system"]) for r in results_summary), default=0))
        ratio_width = 1
        
        header = f"{'system':<{system_width}} | {'ratio':<{ratio_width}} | throughput(kops)"
        print(header)
        print("-" * len(header))

        for res in results_summary:
            throughput_display = res['throughput_kops']
            if isinstance(throughput_display, float):
                # Format float to 2 decimal places
                print(f"{res['system']:<{system_width}} | {res['ratio']:<{ratio_width}} | {throughput_display:.2f} kops")
            else: 
                # Handle strings like "Not found", "Error", etc.
                print(f"{res['system']:<{system_width}} | {res['ratio']:<{ratio_width}} | {throughput_display}")
    else:
        print("No experiments were run or no results were collected.")

    print("=" * (len(header) if results_summary else 40))
    with open('lat_res.txt', 'w') as f:
        for item in lats:
            line = f"{item['Baseline']} {item['Ratio']} {item['Latency']}\n"
            f.write(line)
    with open('usage_res.txt', 'w') as f:
        for item in usage:
            line = f"{item['Baseline']} {item['Ratio']} {item['Usage']}\n"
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
            run_experiments(2, degraded)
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