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
    # object_sizes = ['512B', '1KiB', '4KiB', '8KiB', '16KiB', '32KiB', '64KiB', '96KiB', '128KiB', '256KiB']
    object_sizes = ['8KiB']
    # borders = ['256B', '1MiB']
    borders = ['1MiB']
    thread_nums = [18, 20, 22, 24, 26, 28, 30]
    thread_nums = [20, 22, 24, 26]
    
    # Base command parts (excluding -z and --border)
    base_command_parts = [
        "numactl", "--cpunodebind=0", "--membind=0",
        "./build_release/test/swap/test_sc_and_cc",
        "-c", "1GiB", "-r", "300GiB", "-g", "object",
        "--defrag", "--rm_cmpct_num", "4"
    ]

    if degraded:
        base_command_parts.append("--degraded")

    print("[EXP]Starting experiments...")
    print("=" * 40)

    results_summary = []

    for obj_size in object_sizes:
        for b_val in borders:
            for td_num in thread_nums:
                evictor_num = all_threads_count - td_num
                base_command_parts_td = base_command_parts + ["-t", str(td_num), "--evictor_num", str(evictor_num)]
                # Construct the full command as a list of arguments
                # This is safer than building a single string and using shell=True
                command_to_run = base_command_parts_td + ["-z", obj_size, "--border", b_val]
                
                print(f"[EXP]Running with: object_size='{obj_size}', border='{b_val}'")
                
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
                    # if process.stdout:
                    #     print("--- Experiment STDOUT ---")
                    #     print(process.stdout.strip())
                    #     print("--- End of STDOUT ---")
                    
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
                            "object_size": obj_size,
                            "border": b_val,
                            "throughput_kops": f"Command Error (code {process.returncode})"
                        })
                        print("-" * 40)
                        # # Exit the experiment
                        # kill_all_mn_runtime(1)
                        # print("[EXP]MN runtime killed successfully.")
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
                                    "object_size": obj_size,
                                    "border": b_val,
                                    "throughput_kops": throughput
                                })
                                break # Assuming one [FINAL] line per run, or the first one is desired
                            except ValueError:
                                print(f"[EXP]Error: Could not convert throughput '{throughput_value_str}' to float.")
                                results_summary.append({
                                    "object_size": obj_size,
                                    "border": b_val,
                                    "throughput_kops": "Conversion Error"
                                })
                                break
                    
                    if throughput is None: # If loop finished without finding the throughput line
                        print("[EXP]Warning: Throughput line not found in output.")
                        results_summary.append({
                            "object_size": obj_size,
                            "border": b_val,
                            "throughput_kops": "Not found"
                        })

                except FileNotFoundError:
                    print(f"[EXP]Error: Command '{command_to_run[0]}' or script '{command_to_run[3]}' not found.")
                    print("[EXP]Please ensure 'numactl' is installed and './build/test/swap/test_sc_and_cc' exists at the correct path relative to where this script is run.")
                    sys.exit("Exiting due to FileNotFoundError.") # Critical error, stop all tests
                except Exception as e:
                    print(f"[EXP]An unexpected error occurred while running/processing for object_size={obj_size}, border={b_val}: {e}")
                    results_summary.append({
                        "object_size": obj_size,
                        "border": b_val,
                        "throughput_kops": f"Script Error: {type(e).__name__}"
                    })
                
                print("-" * 40)

    # Print the final summary of results
    print("\n" + "=" * 10 + " FINAL RESULTS SUMMARY " + "=" * 10)
    if results_summary:
        # Determine column widths for prettier printing
        obj_size_width = max(len("Object Size"), max((len(r["object_size"]) for r in results_summary), default=0))
        border_width = max(len("Border"), max((len(r["border"]) for r in results_summary), default=0))
        
        header = f"{'Object Size':<{obj_size_width}} | {'Border':<{border_width}} | Throughput"
        print(header)
        print("-" * len(header))

        for res in results_summary:
            throughput_display = res['throughput_kops']
            if isinstance(throughput_display, float):
                # Format float to 2 decimal places
                print(f"{res['object_size']:<{obj_size_width}} | {res['border']:<{border_width}} | {throughput_display:.2f} kops")
            else: 
                # Handle strings like "Not found", "Error", etc.
                print(f"{res['object_size']:<{obj_size_width}} | {res['border']:<{border_width}} | {throughput_display}")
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
