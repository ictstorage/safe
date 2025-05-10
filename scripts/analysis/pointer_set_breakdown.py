import sys
import pandas as pd
import numpy as np

def convert_ns_to_us(value):
    return value / 1000.0

def calculate_stats(data):
    mean = np.mean(data)
    p50 = np.percentile(data, 50)
    p90 = np.percentile(data, 90)
    p99 = np.percentile(data, 99)
    return mean, p50, p90, p99

def process_file(filename):
    # Read the file and create a dictionary to store values for each operation
    operations = {
        'get_reverse_pointer': [],
        'cas_pointer': [],
        'set_reverse_pointer': [],
        'mark_slot': []
    }
    
    try:
        with open(filename, 'r') as f:
            for line in f:
                parts = line.strip().split(' ')
                if len(parts) == 4:
                    # 将每个值添加到对应的列表中
                    operations['get_reverse_pointer'].append(int(parts[0].strip()))
                    operations['cas_pointer'].append(int(parts[1].strip()))
                    operations['set_reverse_pointer'].append(int(parts[2].strip()))
                    operations['mark_slot'].append(int(parts[3].strip()))
    except FileNotFoundError:
        print(f"Error: File '{filename}' not found")
        sys.exit(1)

    # Calculate statistics for each operation
    print("\nLatency Statistics (microseconds):")
    print("Operation            Average    P50       P90       P99")
    print("-" * 55)

    for op_type, values in operations.items():
        if values:
            mean, p50, p90, p99 = calculate_stats(values)
            print(f"{op_type:<20} {mean:8.2f} {p50:8.2f} {p90:8.2f} {p99:8.2f}")
        else:
            print(f"{op_type:<20} No data available")

if __name__ == "__main__":
    if len(sys.argv) != 2:
        print("Usage: python pointer_set_breakdown.py <filename>")
        sys.exit(1)
    
    filename = sys.argv[1]
    process_file(filename)