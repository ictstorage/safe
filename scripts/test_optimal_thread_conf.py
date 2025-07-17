import subprocess
import re
import sys
from remote.start_mn_nohup import start_all_mn_runtime
from remote.start_mn_nohup import kill_all_mn_runtime
import server_coor
import time

all_threads_count = 36
def run_experiments(degraded=False):
    # Configuration
    local_memory_size = 300 # in MiB
    # Base command parts (excluding -c, -r, -t, -g, --evictor_num)
    user_thread_num = [4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30, 32, 34]
    # user_thread_num = [6, 8, 10, 12, 16, 18, 20, 24, 26, 28, 30, 32, 34]
    # user_thread_num = [6, 8, 10, 14, 22]
    base_command_parts = [
        "numactl", "--cpunodebind=0", "--membind=0",
        "./build_release/test/workload/test_twitter_trace_same_amout",
        "-f", "third-party/twitter_trace/cluster6-50m",
        # "-c", "1GiB", "-r", "300GiB", "-t", "18", "-g", "object",
        # "--evictor_num", "26"
    ]

    if degraded:
        base_command_parts.append("--degraded")

    print("[EXP]Starting experiments...")
    print("=" * 40)

    results_summary = []

    for u_td_num in user_thread_num:
        # Construct the full command as a list of arguments
        # This is safer than building a single string and using shell=True
        local_capacity = local_memory_size
        evictor_num = all_threads_count - u_td_num
        command_to_run = base_command_parts + ["-c", f"{local_capacity}MiB", "-r", "300GiB", "-t", str(u_td_num), "-g", "object", "--evictor_num", str(evictor_num), "--rm_cmpct_num", "4"]
        # command_to_run = base_command_parts + ["-c", f"{local_capacity}MiB", "-r", "300GiB", "-t", str(u_td_num), "-g", "object", "--evictor_num", str(evictor_num)]
        
        print(f"[EXP]Running with: user_thread_num='{u_td_num}', local_capacity='{local_capacity}MiB', evictor_num='{evictor_num}'")
        try:
            # Start the MN runtime on the remote server
            start_all_mn_runtime(1)
            time.sleep(2)
            print("[EXP]MN runtime started successfully.")
            print(f"[EXP]Executing: {' '.join(command_to_run)}")

            # Execute the command
            # capture_output=True to get stdout/stderr in result object
            # text=True to decode output as string (UTF-8 by default)
            # check=False to manually handle non-zero exit codes, otherwise it raises CalledProcessError
            process = subprocess.run(command_to_run, capture_output=True, text=True, check=False)

            # Print the command's full stdout and stderr to the console
            # Showing what the experiment produced.
            if process.stdout:
                print("--- Experiment STDOUT ---")
                print(process.stdout.strip())
                print("--- End of STDOUT ---")
            
            if process.stderr:
                print("--- Experiment STDERR ---")
                print(process.stderr.strip())
                print("--- End of STDERR ---")

            if process.returncode != 0:
                print(f"[EXP]Warning: Command exited with code {process.returncode}")
                # print current time
                print(f"[EXP]Current time: {subprocess.run(['date'], capture_output=True, text=True).stdout.strip()}")
                # Store error information for this run
                results_summary.append({
                    "user_threads": u_td_num,
                    "throughput_kops": f"Command Error (code {process.returncode})"
                })
                print("-" * 40)
                # Exit the experiment
                kill_all_mn_runtime(1)
                print("[EXP]MN runtime killed successfully.")
                # exit(0)

            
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
                            "user_threads": u_td_num,
                            "throughput_kops": throughput
                        })
                        break # Assuming one [FINAL] line per run, or the first one is desired
                    except ValueError:
                        print(f"[EXP]Error: Could not convert throughput '{throughput_value_str}' to float.")
                        results_summary.append({
                            "user_threads": u_td_num,
                            "throughput_kops": "Conversion Error"
                        })
                        break
            
            if throughput is None: # If loop finished without finding the throughput line
                print("[EXP]Warning: Throughput line not found in output.")
                results_summary.append({
                    "user_threads": u_td_num,
                    "throughput_kops": "Not found"
                })

        except FileNotFoundError:
            print(f"[EXP]Error: Command '{command_to_run[0]}' or script '{command_to_run[3]}' not found.")
            print("[EXP]Please ensure 'numactl' is installed and './build/test/swap/test_sc_and_cc' exists at the correct path relative to where this script is run.")
            sys.exit("Exiting due to FileNotFoundError.") # Critical error, stop all tests
        except Exception as e:
            print(f"[EXP]An error occurred while running the command: {e}")
            results_summary.append({
                "user_threads": u_td_num,
                "throughput_kops": f"Script Error: {type(e).__name__}"
            })
        
        print("-" * 40)

    # Print the final summary of results
    print("\n" + "=" * 10 + " FINAL RESULTS SUMMARY " + "=" * 10)
    if results_summary:
        # Determine column widths for prettier printing
        user_threads_width = max(len("User Threads Num"), max((len(str(r["user_threads"])) for r in results_summary), default=0))
        
        header = f"{'User Threads Num':<{user_threads_width}} | Throughput"
        print(header)
        print("-" * len(header))

        for res in results_summary:
            throughput_display = res['throughput_kops']
            if isinstance(throughput_display, float):
                # Format float to 2 decimal places
                print(f"{res['user_threads']:<{user_threads_width}} | {throughput_display:.2f} kops")
            else: 
                # Handle strings like "Not found", "Error", etc.
                print(f"{res['user_threads']:<{user_threads_width}} | {throughput_display}")
    else:
        print("No experiments were run or no results were collected.")

    print("=" * (len(header) if results_summary else 40))
    print("All experiments finished.")

if __name__ == "__main__":
    degraded = True
    if len(sys.argv) > 1 and sys.argv[1] == "--no-degraded":
        degraded = False
        print("[EXP]Running experiments without degraded mode.")
    else:
        print("[EXP]Running experiments with degraded mode.")
    c = server_coor.Coordinator()
    exc = True# Set to True if you want to use exclusive lock
    # if you want to wait for the lock, use c.lock instead
    server_list = ["48", "35", "36", "42", "49", "45"]
    if c.trylock(server_list, is_exclusive=exc):
        try:
            # do your experiment
            run_experiments(degraded)
        except:
            print("An error occurred during the experiments.")
        finally:
            c.unlock(server_list, is_exclusive=exc)
    else:
        print("failed to acquire server_coordinator's lock")
