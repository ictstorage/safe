import re
from tabulate import tabulate

def parse_and_display_data(data_string):
    """
    Parses the input data string and displays it in a tabular format.
    Ratios are displayed as percentages with one decimal place.
    """
    lines = data_string.strip().split('\n')
    
    headers = ["Object size", "Slab size", "Data ratio (%)", "Holes ratio (%)", "Frag ratio (%)"]
    table_data = []
    total_data = None

    # Regex to capture the values
    # Handles both regular lines and the total line
    line_regex = re.compile(
        r"\[Info\]: Object size: (\d+), Slab size: (\d+), Data ratio: ([\d.]+), Holes ratio: ([\d.]+), Frag ratio: ([\d.]+)"
    )
    total_line_regex = re.compile(
        r"\[Info\]: Total Data Ratio: ([\d.]+), Total Holes Ratio: ([\d.]+), Total Frag Ratio: ([\d.]+)"
    )

    for line in lines:
        match = line_regex.match(line)
        if match:
            obj_size, slab_size, data_ratio, holes_ratio, frag_ratio = match.groups()
            table_data.append([
                int(obj_size), 
                int(slab_size), 
                f"{float(data_ratio) * 100:.1f}", 
                f"{float(holes_ratio) * 100:.1f}", 
                f"{float(frag_ratio) * 100:.1f}"
            ])
        else:
            total_match = total_line_regex.match(line)
            if total_match:
                data_ratio, holes_ratio, frag_ratio = total_match.groups()
                total_data = [
                    "Total", 
                    "-", 
                    f"{float(data_ratio) * 100:.1f}", 
                    f"{float(holes_ratio) * 100:.1f}", 
                    f"{float(frag_ratio) * 100:.1f}"
                ]

    print("Slab Allocation Statistics:")
    print(tabulate(table_data, headers=headers, tablefmt="grid"))

    if total_data:
        print("\nOverall Totals:")
        # For total, the headers are slightly different or we can reuse and mark object/slab size as N/A
        total_headers = ["Description", "Slab size", "Total Data Ratio (%)", "Total Holes Ratio (%)", "Total Frag Ratio (%)"]
        print(tabulate([total_data], headers=total_headers, tablefmt="grid"))


if __name__ == "__main__":
    input_data = """
[Info]: Object size: 512, Slab size: 8192, Data ratio: 0.089802, Holes ratio: 0.494915, Frag ratio: 0.415283
[Info]: Object size: 576, Slab size: 8192, Data ratio: 0.071831, Holes ratio: 0.600087, Frag ratio: 0.328082
[Info]: Object size: 640, Slab size: 8192, Data ratio: 0.068876, Holes ratio: 0.641683, Frag ratio: 0.289441
[Info]: Object size: 704, Slab size: 8192, Data ratio: 0.063489, Holes ratio: 0.680765, Frag ratio: 0.255746
[Info]: Object size: 768, Slab size: 8192, Data ratio: 0.060534, Holes ratio: 0.705031, Frag ratio: 0.234435
[Info]: Object size: 896, Slab size: 8192, Data ratio: 0.051972, Holes ratio: 0.761793, Frag ratio: 0.186235
[Info]: Object size: 1024, Slab size: 8192, Data ratio: 0.050159, Holes ratio: 0.781588, Frag ratio: 0.168254
[Info]: Object size: 1152, Slab size: 8192, Data ratio: 0.049748, Holes ratio: 0.807278, Frag ratio: 0.142974
[Info]: Object size: 1280, Slab size: 8192, Data ratio: 0.046145, Holes ratio: 0.828650, Frag ratio: 0.125205
[Info]: Object size: 1408, Slab size: 16384, Data ratio: 0.034462, Holes ratio: 0.844997, Frag ratio: 0.120541
[Info]: Object size: 1536, Slab size: 8192, Data ratio: 0.064183, Holes ratio: 0.800260, Frag ratio: 0.135557
[Info]: Object size: 1664, Slab size: 40960, Data ratio: 0.061646, Holes ratio: 0.587080, Frag ratio: 0.351273
[Info]: Object size: 2048, Slab size: 8192, Data ratio: 0.052697, Holes ratio: 0.879776, Frag ratio: 0.067527
[Info]: Object size: 2304, Slab size: 16384, Data ratio: 0.049286, Holes ratio: 0.837386, Frag ratio: 0.113328
[Info]: Object size: 2560, Slab size: 8192, Data ratio: 0.050085, Holes ratio: 0.901508, Frag ratio: 0.048407
[Info]: Object size: 2816, Slab size: 57344, Data ratio: 0.049927, Holes ratio: 0.703325, Frag ratio: 0.246748
[Info]: Object size: 3072, Slab size: 16384, Data ratio: 0.051825, Holes ratio: 0.850906, Frag ratio: 0.097269
[Info]: Object size: 3328, Slab size: 40960, Data ratio: 0.053578, Holes ratio: 0.754209, Frag ratio: 0.192213
[Info]: Object size: 4096, Slab size: 8192, Data ratio: 0.032741, Holes ratio: 0.944405, Frag ratio: 0.022854
[Info]: Object size: 4608, Slab size: 32768, Data ratio: 0.050419, Holes ratio: 0.800755, Frag ratio: 0.148826
[Info]: Object size: 5120, Slab size: 16384, Data ratio: 0.043443, Holes ratio: 0.897576, Frag ratio: 0.058981
[Info]: Object size: 5632, Slab size: 57344, Data ratio: 0.034576, Holes ratio: 0.798884, Frag ratio: 0.166541
[Info]: Object size: 6144, Slab size: 24576, Data ratio: 0.025582, Holes ratio: 0.915153, Frag ratio: 0.059265
[Info]: Object size: 6656, Slab size: 40960, Data ratio: 0.022178, Holes ratio: 0.906893, Frag ratio: 0.070929
[Info]: Object size: 8192, Slab size: 8192, Data ratio: 0.027317, Holes ratio: 0.972683, Frag ratio: 0.000000
[Info]: Object size: 9216, Slab size: 65536, Data ratio: 0.067684, Holes ratio: 0.702046, Frag ratio: 0.230270
[Info]: Object size: 10240, Slab size: 40960, Data ratio: 0.118750, Holes ratio: 0.602273, Frag ratio: 0.278977
[Info]: Object size: 11264, Slab size: 57344, Data ratio: 0.082895, Holes ratio: 0.664474, Frag ratio: 0.252632
[Info]: Object size: 12288, Slab size: 24576, Data ratio: 0.178344, Holes ratio: 0.689490, Frag ratio: 0.132166
[Info]: Object size: 13312, Slab size: 40960, Data ratio: 0.220238, Holes ratio: 0.557143, Frag ratio: 0.222619
[Info]: Object size: 14336, Slab size: 57344, Data ratio: 0.250000, Holes ratio: 0.500000, Frag ratio: 0.250000
[Info]: Object size: 16384, Slab size: 16384, Data ratio: 0.575758, Holes ratio: 0.424242, Frag ratio: 0.000000
[Info]: Total Data Ratio: 0.042552, Total Holes Ratio: 0.842843, Total Frag Ratio: 0.114605
"""
    parse_and_display_data(input_data)

    # If you want to read from a file instead:
    # try:
    #     with open("your_log_file.txt", "r") as f:
    #         file_content = f.read()
    #     parse_and_display_data(file_content)
    # except FileNotFoundError:
    #     print("Error: Log file not found.")

