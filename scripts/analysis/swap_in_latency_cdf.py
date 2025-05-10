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
    data = []
    
    with open(file_path, 'r') as f:
        # Read the last 1w lines
        lines = f.readlines()[-2000000:]
        for line in lines:
            values = [float(x) for x in line.strip().split(' ')]
            wait_time = values[0]
            # Skip entries with non-zero wait time
            if wait_time != 0:
                continue
            total_time = values[7]
            data.append(total_time)

    # Remove the largest 1% from access_latency_list
    data.sort()
    n = len(data)
    # threshold = int(n * 0.02)
    # data = data[:-threshold]

    # Convert numbers from nano to microseconds
    data = [x / 1000 for x in data]
    return data

def plot_cdf(data1, data2):
    # Sort the data
    data1_sorted = np.sort(data1)
    data2_sorted = np.sort(data2)

    # Calculate the CDF
    cdf1 = np.arange(1, len(data1_sorted) + 1) / len(data1_sorted)
    cdf2 = np.arange(1, len(data2_sorted) + 1) / len(data2_sorted)

    # Create figure with specified size
    plt.figure(figsize=(10, 6))
    
    # Plot the CDFs with log scale on x-axis
    plt.semilogx(data1_sorted, cdf1, label='Swap In Slab')
    plt.semilogx(data2_sorted, cdf2, label='Swap In Object')
    
    plt.xlabel('Access Latency (μs)')
    plt.ylabel('CDF')
    plt.title('CDF of Access Latency')
    plt.legend(loc='lower right')
    plt.grid(True, which="both", ls="-", alpha=0.2)
    
    # Add grid lines for log scale
    plt.grid(True, which="major", ls="-", alpha=0.2)
    plt.grid(True, which="minor", ls="--", alpha=0.2)
    
    plt.tight_layout()
    plt.savefig('swap_in_latency.pdf', bbox_inches='tight', dpi=300)    # Sort the data


def main():
    parser = argparse.ArgumentParser(description='Generate breakdown analysis plots')
    parser.add_argument('slab_file', type=str, help='Input trace file path for test')
    parser.add_argument('object_file', type=str, help='Input trace file path for test')
    args = parser.parse_args()
    
    # Read final 1w lines for swap-in while memory load is high
    data_slab = read_and_process_data(args.slab_file)
    data_obj = read_and_process_data(args.object_file)
    
    plot_cdf(data_slab, data_obj)
if __name__ == "__main__":
    main()