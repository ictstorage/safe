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
    tmp = 0
    with open(file1_path, 'r') as file1:
        for line in file1:
            if line.startswith("#"):
                continue
            parts = line.strip().split(" ")
            if len(parts) != 4:
                continue
            slab_id, slab_size, accessed_size, access_latency = map(int, parts)
            if (access_latency == 0):
                continue
            if (access_latency <= 8000):
                continue
            swap_in_amout += slab_size
            accessed_amount += accessed_size
            access_latency_list.append(access_latency)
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
    plt.savefig('cdf_plot.pdf', bbox_inches='tight', dpi=300)

def main():
    if len(sys.argv) != 3:
        print("Usage: python script.py <file1> <file2>")
        sys.exit(1)
    
    file1_path = sys.argv[1]
    file2_path = sys.argv[2]
    
    lat_list_1, lat_list_2 = read_files(file1_path, file2_path)
    plot_cdf(lat_list_1, lat_list_2)

if __name__ == "__main__":
    main()