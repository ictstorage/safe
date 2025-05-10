import sys
import matplotlib.pyplot as plt
import numpy as np
import os

def read_files(file1_path, file2_path):
    # Read first file, and parse every line
    # Format: access_latency
    # Only one column
    slab_access_latency_list = []
    tmp = 0
    with open(file1_path, 'r') as file1:
        for line in file1:
            if line.startswith("#"):
                continue
            parts = line.strip().split(" ")
            if len(parts) != 1:
                continue
            access_latency = int(parts[0])
            if (access_latency == 0):
                continue
            slab_access_latency_list.append(access_latency)


    # Read second file, and parse every line
    obj_access_latency_list = []
    with open(file2_path, 'r') as file2:
        for line in file2:
            if line.startswith("#"):
                continue
            parts = line.strip().split(" ")
            if len(parts) != 1:
                continue
            access_latency = int(parts[0])
            if (access_latency == 0):
                continue
            obj_access_latency_list.append(access_latency)

    # Remove the largest 1% from access_latency_list
    slab_access_latency_list.sort()
    n = len(slab_access_latency_list)
    # threshold = int(n * 0.02)
    # access_latency_list = access_latency_list[:-threshold]
    print(f"Slab Access latency list size: {len(slab_access_latency_list)}")
    # Remove the largest 1% from accumulated_access_latency_list
    obj_access_latency_list.sort()
    n = len(obj_access_latency_list)
    # threshold = int(n * 0.02)
    # accumulated_access_latency_list = accumulated_access_latency_list[:-threshold]
    print(f"Accumulated access latency list size: {len(obj_access_latency_list)}")

    # Convert numbers from nano to microseconds
    slab_access_latency_list = [x / 1000 for x in slab_access_latency_list]
    obj_access_latency_list = [x / 1000 for x in obj_access_latency_list]

    return slab_access_latency_list, obj_access_latency_list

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
    plt.savefig('object_deref_cdf.pdf', bbox_inches='tight', dpi=300)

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