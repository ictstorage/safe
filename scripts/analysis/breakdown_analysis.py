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
        for line in f:
            values = [float(x) for x in line.strip().split(' ')]
            wait_time = values[0]
            
            # Skip entries with non-zero wait time
            if wait_time != 0:
                continue
                
            # Store metrics (excluding wait_time and total_time)
            metrics = values[1:6]  # slab_alloc, slab_transfer, pointer_set, release_resource, local_dereference
            
            for i, metric in enumerate(metrics):
                data[i].append(metric)
    
    return data

def calculate_statistics(data):
    stats = {}
    for i in range(5):
        stats[i] = {
            'avg': np.mean(data[i]),
            '90th': np.percentile(data[i], 90),
            '95th': np.percentile(data[i], 95),
            '99th': np.percentile(data[i], 99)
        }
    return stats

def plot_breakdown(stats):
    labels = ['Slab Alloc', 'Slab Transfer', 'Pointer Set', 'Release Resource', 'Local Deref']
    colors = ['#1f77b4', '#ff7f0e', '#2ca02c', '#d62728', '#9467bd']
    x_labels = ['Average', '90th', '95th', '99th']
    
    plt.figure(figsize=(12, 6))
    x = np.arange(len(x_labels))
    
    # Create arrays for stacking
    bottoms = np.zeros(len(x_labels))
    for i in range(5):
        values = [stats[i]['avg'], stats[i]['90th'], stats[i]['95th'], stats[i]['99th']]
        plt.bar(x, values, bottom=bottoms, label=labels[i], color=colors[i])
        bottoms += values
    
    plt.xlabel('Percentile')
    plt.ylabel('Time (us)')
    plt.title('Breakdown Analysis')
    plt.legend(bbox_to_anchor=(1.05, 1), loc='upper left')
    plt.xticks(x, x_labels)
    plt.tight_layout()
    plt.savefig('breakdown_stacked.pdf')
    plt.close()

def main():
    args = parse_args()
    
    # Read and process data
    data = read_and_process_data(args.input_file)
    
    # Calculate statistics
    stats = calculate_statistics(data)
    
    # Plot combined breakdown
    plot_breakdown(stats)

if __name__ == "__main__":
    main()
