import sys
import numpy as np
from tabulate import tabulate
from collections import deque

#!/usr/bin/env python3
# -*- coding: utf-8 -*-


def get_last_n_lines(file_path, n):
    """Get the last n lines from a file."""
    lines = deque(maxlen=n)
    with open(file_path, 'r') as f:
        for line in f:
            lines.append(line.strip())
    return list(lines)

def calculate_stats(data):
    """Calculate mean, std, p50, p90, p99, and p999 for the given data."""
    data_arr = np.array(data)
    mean = np.mean(data_arr)
    std = np.std(data_arr)
    p50 = np.percentile(data_arr, 50)
    p90 = np.percentile(data_arr, 90)
    p99 = np.percentile(data_arr, 99)
    p999 = np.percentile(data_arr, 99.9)
    
    return mean, std, p50, p90, p99, p999

def compare_traces(trace_file1, trace_file2):
    """Compare two trace files and print the statistics."""
    # Operation names
    operations = [
        "get_evicting_slab",
        "allocate_remote_slab",
        "set_pointer_evicting",
        "send_data_reqs",
        "do_ec",
        "wait_data_reqs",
        "transfer_parity",
        "set_pointer_remote",
        "release_local_slab",
        "total"
    ]
    
    # Initialize data arrays for each operation and total
    data1 = {op: [] for op in operations}
    data2 = {op: [] for op in operations}
    
    try:
        # Read the last 100k lines from both trace files
        lines1 = get_last_n_lines(trace_file1, 100000)
        lines2 = get_last_n_lines(trace_file2, 100000)
        
        # Parse lines for trace_file1
        for line in lines1:
            values = [int(val) for val in line.split()]
            if len(values) == len(operations) - 1:
                for i, op in enumerate(operations[:-1]):
                    data1[op].append(values[i] / 1000)
                total = sum(values) / 1000
                data1["total"].append(total)
            else:
                print(f"Warning (trace1): Skipping line with unexpected format: {line}")

        # Parse lines for trace_file2
        for line in lines2:
            values = [int(val) for val in line.split()]
            if len(values) == len(operations) - 1:
                for i, op in enumerate(operations[:-1]):
                    data2[op].append(values[i] / 1000)
                total = sum(values) / 1000
                data2["total"].append(total)
            else:
                print(f"Warning (trace2): Skipping line with unexpected format: {line}")
        
        # Calculate means for comparison
        means1 = {}
        means2 = {}
        
        for op in operations:
            if data1[op]:
                means1[op] = np.mean(np.array(data1[op]))
                means1[op] = means1[op] / 4
            else:
                means1[op] = 0.0
                print(f"Warning (trace1): No data for operation {op}")
            
            if data2[op]:
                means2[op] = np.mean(np.array(data2[op]))
            else:
                means2[op] = 0.0
                print(f"Warning (trace2): No data for operation {op}")
        
        # Calculate difference and contribution
        total_diff = means2["total"] - means1["total"]
        
        contributions = {}
        if total_diff != 0:
            for op in operations:
                op_diff = means2[op] - means1[op]
                contributions[op] = (op_diff / total_diff) * 100
        else:
            for op in operations:
                contributions[op] = 0.0 # Or handle as undefined, e.g., "N/A"

        # Prepare data for tabulate
        comparison_table = []
        for op in operations:
            comparison_table.append([op, f"{means1[op]:.2f}", f"{means2[op]:.2f}", 
                                     f"{contributions[op]:.2f}%"])
            
        headers = ["Operation", f"Cross-coding", f"Self-coding", "Contribution (%)"]
        print("\nComparison of Mean Latencies (µs):")
        print(tabulate(comparison_table, headers=headers, tablefmt="pretty"))

    except FileNotFoundError as e:
        print(f"Error: File not found. ({e.filename})")
        sys.exit(1)
    except Exception as e:
        print(f"Error: {e}")
        sys.exit(1)

def main():
    # Check if trace file is provided
    if len(sys.argv) > 3:
        print(f"Usage: {sys.argv[0]} <trace_file> or {sys.argv[0]} <trace_file1> <trace_file2>")
        sys.exit(1)
    elif len(sys.argv) == 3:
        compare_traces(sys.argv[1], sys.argv[2])
        sys.exit(0)

    if len(sys.argv) != 2:
        print(f"Usage: {sys.argv[0]} <trace_file>")
        sys.exit(1)
    
    trace_file = sys.argv[1]
    
    # Operation names
    operations = [
        "get_evicting_slab",
        "allocate_remote_slab",
        "set_pointer_evicting",
        "send_data_reqs",
        "do_ec",
        "wait_data_reqs",
        "transfer_parity",
        "set_pointer_remote",
        "release_local_slab",
        "total"
    ]
    
    # Initialize data arrays for each operation and total
    data = {op: [] for op in operations}
    
    try:
        # Read the last 100k lines
        lines = get_last_n_lines(trace_file, 100000)
        
        # Parse each line
        for line in lines:
            values = [int(val) for val in line.split()]
            
            # Check if the line has the expected number of values
            if len(values) == len(operations) - 1:  # -1 because "total" is calculated
                # Record each operation's value (convert ns to μs)
                for i, op in enumerate(operations[:-1]):
                    data[op].append(values[i] / 1000)
                
                # Calculate and record the total latency (convert ns to μs)
                total = sum(values) / 1000
                data["total"].append(total)
            else:
                print(f"Warning: Skipping line with unexpected format: {line}")
        
        # Calculate statistics for each operation and total
        stats = []
        means = {}  # Store means for percentage calculation
        for op in operations:
            if data[op]:  # Check if there's data for this operation
                mean, std, p50, p90, p99, p999 = calculate_stats(data[op])
                means[op] = mean  # Store mean for percentage calculation
                stats.append([op, f"{mean:.2f}", f"{std:.2f}", f"{p50:.2f}", 
                             f"{p90:.2f}", f"{p99:.2f}", f"{p999:.2f}"])
            else:
                print(f"Warning: No data for operation {op}")
                means[op] = 0.0
                stats.append([op, "0.00", "0.00", "0.00", "0.00", "0.00", "0.00"])
        
        # Calculate and insert percentages
        total_mean = means["total"]
        for i, stat in enumerate(stats):
            op = stat[0]
            if total_mean > 0:
                percentage = (means[op] / total_mean) * 100
                stats[i].insert(1, f"{percentage:.2f}%")
            else:
                stats[i].insert(1, "0.00%")
        
        # Display the results using tabulate with µs units
        headers = ["Operation", "%", "Mean (µs)", "Std (µs)", "P50 (µs)", 
                  "P90 (µs)", "P99 (µs)", "P999 (µs)"]
        print(tabulate(stats, headers=headers, tablefmt="pretty"))
        
    except FileNotFoundError:
        print(f"Error: File '{trace_file}' not found.")
        sys.exit(1)
    except Exception as e:
        print(f"Error: {e}")
        sys.exit(1)

if __name__ == "__main__":
    main()
