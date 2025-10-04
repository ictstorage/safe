import sys
import matplotlib.pyplot as plt
import numpy as np
import os

def read_files(file1_path, file2_path):
    # Read first file, and parse every line
    # Format: slab_id, slab_size, accessed_size, access_latency
    swap_in_amout = 0
    accessed_amount = 0
    access_latency_list = []
    first_time_latency = []
    tmp = 0
    with open(file1_path, 'r') as file1:
        for line in file1:
            if line.startswith("#"):
                continue
            parts = line.strip().split(" ")
            if len(parts) != 5:
                continue
            slab_id, slab_size, accessed_size, access_latency ,first_time = map(int, parts)
            if (access_latency == 0):
                continue
            if (access_latency <= 8000):
                continue
            swap_in_amout += slab_size
            accessed_amount += accessed_size
            access_latency_list.append(access_latency)
            first_time_latency.append(first_time)
    print(f"Swap in amount: {swap_in_amout}")
    print(f"Accessed amount: {accessed_amount}")
    print(f"Swap in amplification: {swap_in_amout / accessed_amount}")

    # Read second file, and parse every line
    # Format: slab_id, accumulated_access_latency
    accumulated_access_latency_list = []
    with open(file2_path, 'r') as file2:
        for line in file2:
            if line.startswith("#"):
                continue
            parts = line.strip().split(" ")
            if len(parts) != 2:
                continue
            slab_id, accumulated_access_latency = map(int, parts)
            if (accumulated_access_latency == 0):
                continue
            accumulated_access_latency_list.append(accumulated_access_latency)

    # Remove the largest 1% from access_latency_list
    access_latency_list.sort()
    n = len(access_latency_list)
    # threshold = int(n * 0.02)
    # access_latency_list = access_latency_list[:-threshold]
    print(f"Access latency list size: {len(access_latency_list)}")
    # Remove the largest 1% from accumulated_access_latency_list
    accumulated_access_latency_list.sort()
    n = len(accumulated_access_latency_list)
    # threshold = int(n * 0.02)
    # accumulated_access_latency_list = accumulated_access_latency_list[:-threshold]
    print(f"Accumulated access latency list size: {len(accumulated_access_latency_list)}")

    # Convert numbers from nano to microseconds
    access_latency_list = [x / 1000 for x in access_latency_list]
    accumulated_access_latency_list = [x / 1000 for x in accumulated_access_latency_list]


    # Print Mean, P50, P90, P99, P999 with format [Mean, P50, P90, P99, P999]
    def print_stats(data, label):
        mean = np.mean(data)
        p50 = np.percentile(data, 50)
        p90 = np.percentile(data, 90)
        p95 = np.percentile(data, 95)
        p99 = np.percentile(data, 99)
        p999 = np.percentile(data, 99.9)
        print(f"{label} Latency (μs): [Mean: {mean:.2f}, P50: {p50:.2f}, P90: {p90:.2f}, P95: {p95:.2f}, P99: {p99:.2f}, P999: {p999:.2f}]")
    print_stats(access_latency_list, "Chunk")
    print_stats(first_time_latency, "Chunk first time")
    print_stats(accumulated_access_latency_list, "Object")

    return access_latency_list, accumulated_access_latency_list

    return access_latency_list, accumulated_access_latency_list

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
    plt.semilogx(data1_sorted, cdf1, label='Access Latency (Swap In Slab)')
    plt.semilogx(data2_sorted, cdf2, label='Accumulated Access Latency (Swap In Object)')
    
    plt.xlabel('Access Latency (μs)')
    plt.ylabel('CDF')
    plt.title('CDF of Access Latency')
    plt.legend(loc='lower right')
    plt.grid(True, which="both", ls="-", alpha=0.2)
    
    # Add grid lines for log scale
    plt.grid(True, which="major", ls="-", alpha=0.2)
    plt.grid(True, which="minor", ls="--", alpha=0.2)
    
    plt.tight_layout()
    plt.savefig('swapin_latency_cdf.pdf', bbox_inches='tight', dpi=300)

def main():
    if len(sys.argv) != 3:
        print("Usage: python script.py <file1> <file2>")
        sys.exit(1)
    
    file1_path = sys.argv[1]
    file2_path = sys.argv[2]
    
    lat_list_1, lat_list_2 = read_files(file1_path, file2_path)
    # plot_cdf(lat_list_1, lat_list_2)

if __name__ == "__main__":
    main()