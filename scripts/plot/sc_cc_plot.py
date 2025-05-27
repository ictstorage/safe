import numpy as np
import re
import argparse

import matplotlib.pyplot as plt

def size_to_bytes(size_str):
    """Converts a size string (e.g., "512B", "1KiB", "1MiB") to bytes."""
    match = re.match(r'([\d\.]+)([a-zA-Z]+)', size_str)
    if not match:
        # Fallback for cases like "256B" where B might not be captured as a separate group by some regexes
        # or if the unit is missing. For this script, assume valid format.
        if size_str.endswith('B') and not size_str.endswith('iB'): # Simple 'B'
             num_str = size_str[:-1]
             unit = 'B'
        else: # Could not parse
            raise ValueError(f"Invalid size format: {size_str}")
        num = float(num_str)
    else:
        num_str, unit_str_original = match.groups() # Renamed to avoid conflict with 'unit'
        num = float(num_str)
        unit = unit_str_original.upper()

    if unit == 'B':
        return num
    elif unit == 'KIB':
        return num * 1024
    elif unit == 'MIB':
        return num * 1024 * 1024
    # Add GiB, TiB etc. if needed
    # If match was successful, unit_str_original is defined.
    # If fallback, this part is not reached if unit is 'B'.
    # If somehow unit was not 'B', 'KIB', 'MIB' after match, unit_str_original is used.
    raise ValueError(f"Unknown size unit: {unit_str_original if 'unit_str_original' in locals() else unit} in {size_str}")


def parse_data(filepath):
    """Parses the data file and extracts information for plotting bandwidth."""
    object_sizes_set = set()
    data_points = []  # Stores tuples of (obj_size_str, coding_type, bandwidth_MiBps)

    with open(filepath, 'r') as f:
        lines = f.readlines()

    parsing_data = False
    for line in lines:
        line = line.strip()
        if line == "========== FINAL RESULTS SUMMARY ==========":
            continue
        # Assuming the input file still has "Throughput" column header
        if line.startswith("Object Size | Border | Throughput"):
            continue
        if line == "---------------------------------":
            parsing_data = True
            continue
        if line == "=================================":
            parsing_data = False
            continue
        
        if not parsing_data or not line:
            continue

        parts = [p.strip() for p in line.split('|')]
        if len(parts) == 3:
            obj_size_str, border_str, throughput_str_from_file = parts
            
            try:
                throughput_match = re.search(r'([\d\.]+)\s*kops', throughput_str_from_file)
                if not throughput_match:
                    print(f"Warning: Could not parse throughput from '{throughput_str_from_file}' in line: {line}")
                    continue
                throughput_kops = float(throughput_match.group(1))
            except ValueError:
                print(f"Warning: Could not convert throughput to float from '{throughput_str_from_file}' in line: {line}")
                continue

            # Calculate bandwidth
            try:
                obj_size_bytes = size_to_bytes(obj_size_str)
                # Bandwidth (Bytes/sec) = throughput_kops * 1000 ops/sec * obj_size_bytes bytes/op
                # Bandwidth (MiB/s) = (throughput_kops * 1000 * obj_size_bytes) / (1024 * 1024)
                if obj_size_bytes == 0: # Avoid division by zero if object size is 0, though unlikely for plot
                    bandwidth_mibps = 0
                else:
                    bandwidth_mibps = (throughput_kops * 1000 * obj_size_bytes) / (1024 * 1024)
            except ValueError as e:
                print(f"Warning: Could not process object size '{obj_size_str}' or calculate bandwidth: {e} in line: {line}")
                continue

            coding_type = ""
            if border_str == "256B":
                coding_type = "Self-coding"
            elif border_str == "1MiB":
                coding_type = "Cross-coding"
            else:
                print(f"Warning: Unknown border type '{border_str}' in line: {line}")
                continue

            object_sizes_set.add(obj_size_str)
            data_points.append((obj_size_str, coding_type, bandwidth_mibps))
        else:
            print(f"Warning: Skipping malformed line: {line}")


    if not object_sizes_set:
        return [], [], []

    try:
        sorted_object_sizes = sorted(list(object_sizes_set), key=size_to_bytes)
    except ValueError as e:
        print(f"Error sorting object sizes: {e}. Please check size formats.")
        return [], [], []
    
    # Prepare data for plotting bandwidth
    plot_data = {size: {"Self-coding": None, "Cross-coding": None} for size in sorted_object_sizes}
    
    for obj_size, coding_type, bandwidth in data_points:
        if obj_size in plot_data:
            plot_data[obj_size][coding_type] = bandwidth
            
    self_coding_bandwidths = [plot_data[size].get("Self-coding", 0) or 0 for size in sorted_object_sizes]
    cross_coding_bandwidths = [plot_data[size].get("Cross-coding", 0) or 0 for size in sorted_object_sizes]
    
    return sorted_object_sizes, self_coding_bandwidths, cross_coding_bandwidths

def plot_bandwidth(object_sizes, self_coding_bandwidths, cross_coding_bandwidths, output_filename):
    """Generates and saves the bar plot for bandwidth."""
    x = np.arange(len(object_sizes))  # the label locations
    width = 0.35  # the width of the bars

    fig, ax = plt.subplots(figsize=(14, 8)) # Adjusted for more labels
    rects1 = ax.bar(x - width/2, self_coding_bandwidths, width, label='Self-coding')
    rects2 = ax.bar(x + width/2, cross_coding_bandwidths, width, label='Cross-coding')

    ax.set_ylabel('Bandwidth (MiB/s)')
    ax.set_xlabel('Object Size')
    ax.set_title('Bandwidth by Object Size and Coding Type')
    ax.set_xticks(x)
    ax.set_xticklabels(object_sizes, rotation=45, ha="right") # Rotate labels if many
    ax.legend()

    ax.bar_label(rects1, padding=3, fmt='%.2f', fontsize=8)
    ax.bar_label(rects2, padding=3, fmt='%.2f', fontsize=8)

    fig.tight_layout() # Adjust layout to make room for labels
    plt.savefig(output_filename, dpi=300, bbox_inches='tight')
    print(f"Plot saved to {output_filename}")

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Plot bandwidth data from a file.")
    parser.add_argument("data_file", help="Path to the data file (containing throughput to be converted to bandwidth).")
    parser.add_argument("-o", "--output", default="bandwidth_plot.png", 
                        help="Output plot image filename (default: bandwidth_plot.png).")
    
    args = parser.parse_args()
    
    file_path = args.data_file
    output_plot_filename = args.output

    try:
        object_sizes, self_coding_bw, cross_coding_bw = parse_data(file_path)
        if object_sizes: # Check if any data was successfully parsed
            plot_bandwidth(object_sizes, self_coding_bw, cross_coding_bw, output_plot_filename)
        else:
            print(f"No data suitable for plotting found in '{file_path}'.")
    except FileNotFoundError:
        print(f"Error: Data file '{file_path}' not found.")
    except Exception as e:
        print(f"An error occurred: {e}")