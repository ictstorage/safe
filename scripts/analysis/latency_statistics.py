import pandas as pd
import numpy as np
import argparse
from collections import defaultdict
import matplotlib.pyplot as plt

def parse_args():
    parser = argparse.ArgumentParser(description='Generate breakdown analysis plots')
    parser.add_argument('input_file', type=str, help='Input trace file path')
    return parser.parse_args()

def read_and_process_data(file_path):
    # Dictionary to store data for each metric
    data = defaultdict(list)
    
    with open(file_path, 'r') as f:
        # Read the last 1w lines
        lines = f.readlines()[-2000000:]
        for line in lines:
            values = [float(x) for x in line.strip().split(' ')]
            wait_time = values[0]
            # Skip entries with non-zero wait time
            if wait_time != 0:
                continue
            wait_free = values[1]
            size_class = values[7]
            # Store metrics (excluding wait_time and total_time)
            metrics = values[1:8]
            # wait_memory_free, slab_alloc, slab_transfer, pointer_set, release_resource, local_dereference
            for i, metric in enumerate(metrics):
                data[i].append(metric)
    return data

def calculate_statistics(data):
    # Get total latencies from data[6]
    total_latencies = np.array(data[6])
    
    # Sort latencies
    sorted_latencies = np.sort(total_latencies)

    # convert to microseconds
    sorted_latencies = sorted_latencies / 1000

    # Calculate mean and percentiles
    mean = np.mean(sorted_latencies)
    std = np.std(sorted_latencies)
    p50 = np.percentile(sorted_latencies, 50)
    p90 = np.percentile(sorted_latencies, 90)
    p99 = np.percentile(sorted_latencies, 99)
    p999 = np.percentile(sorted_latencies, 99.9)
    
    # Print statistics
    print("Breakdown number: ", len(data[0]))
    print("\nLatency Statistics (microseconds):")
    print(f"Mean:  {mean:.2f}")
    print(f"Std:   {std:.2f}")
    print(f"P50:   {p50:.2f}")
    print(f"P90:   {p90:.2f}")
    print(f"P99:   {p99:.2f}")
    print(f"P99.9: {p999:.2f}")

def main():
    parser = argparse.ArgumentParser(description='Generate breakdown analysis plots')
    parser.add_argument('file', type=str, help='Input trace file path for test')
    args = parser.parse_args()
    
    # Read final 1w lines for swap-in while memory load is high
    data = read_and_process_data(args.file)
    
    # Calculate statistics
    calculate_statistics(data)

if __name__ == "__main__":
    main()