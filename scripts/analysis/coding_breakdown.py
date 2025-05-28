import pandas as pd
import numpy as np
import argparse
from collections import defaultdict
import matplotlib.pyplot as plt

def parse_args():
    parser = argparse.ArgumentParser(description='Generate breakdown analysis plots')
    parser.add_argument('input_file', type=str, help='Input trace file path')
    return parser.parse_args()

def read_final_1w_lines_and_process_data(file_path):
    # Dictionary to store data for each metric
    data_low = defaultdict(list)
    data_high = defaultdict(list)
    data_avg = defaultdict(list)
    
    with open(file_path, 'r') as f:
        # Read the last 1w lines
        lines = f.readlines()[-500000:-10]
        for line in lines:
            values = [float(x) for x in line.strip().split(' ')]
            get_slab_metadata = values[0]
            wait_free = values[1]
            slab_alloc = values[2]
            slab_transfer = values[3]
            do_ec = values[4]
            pointer_set = values[5]
            insert_global_list = values[6]
            release_resource = values[7]
            local_dereference = values[8]
            total_time = values[9]
            size_class = values[10]
            # Store metrics (excluding wait_time and total_time)
            metrics = [get_slab_metadata, wait_free, slab_alloc, slab_transfer, do_ec, pointer_set, insert_global_list, release_resource, local_dereference]
            for i, metric in enumerate(metrics):
                if wait_free == 0:
                    data_low[i].append(metric)
                else:
                    data_high[i].append(metric)
                data_avg[i].append(metric)
    return data_low, data_high, data_avg

def calculate_statistics(data_low, data_high):
    # Print Every sub-step time for low and high memory load
    print("Low Memory Load Breakdown number: ", len(data_low[0]))
    print(f"Low Memory Load - Slab ID Lookup: {np.mean(data_low[0]):.2f} ± {np.std(data_low[0]):.2f}")
    print(f"Low Memory Load - Wait Memory Free: {np.mean(data_low[1]):.2f} ± {np.std(data_low[1]):.2f}")
    print(f"Low Memory Load - Slab Alloc: {np.mean(data_low[2]):.2f} ± {np.std(data_low[2]):.2f}")
    print(f"Low Memory Load - Slab Transfer: {np.mean(data_low[3]):.2f} ± {np.std(data_low[3]):.2f}")
    print(f"Low Memory Load - Do EC: {np.mean(data_low[4]):.2f} ± {np.std(data_low[4]):.2f}")
    print(f"Low Memory Load - Pointer Set: {np.mean(data_low[5]):.2f} ± {np.std(data_low[5]):.2f}")
    print(f"Low Memory Load - Insert Global List: {np.mean(data_low[6]):.2f} ± {np.std(data_low[6]):.2f}")
    print(f"Low Memory Load - Release Resource: {np.mean(data_low[7]):.2f} ± {np.std(data_low[7]):.2f}")
    print(f"Low Memory Load - Local Dereference: {np.mean(data_low[8]):.2f} ± {np.std(data_low[8]):.2f}")

    # Print Every sub-step time for high memory load
    print("High Memory Load Breakdown number: ", len(data_high[0]))
    print(f"High Memory Load - Slab ID Lookup: {np.mean(data_high[0]):.2f} ± {np.std(data_high[0]):.2f}")
    print(f"High Memory Load - Wait Memory Free: {np.mean(data_high[1]):.2f} ± {np.std(data_high[1]):.2f}")
    print(f"High Memory Load - Slab Alloc: {np.mean(data_high[2]):.2f} ± {np.std(data_high[2]):.2f}")
    print(f"High Memory Load - Slab Transfer: {np.mean(data_high[3]):.2f} ± {np.std(data_high[3]):.2f}")
    print(f"High Memory Load - Do EC: {np.mean(data_high[4]):.2f} ± {np.std(data_high[4]):.2f}")
    print(f"High Memory Load - Pointer Set: {np.mean(data_high[5]):.2f} ± {np.std(data_high[5]):.2f}")
    print(f"High Memory Load - Insert Global List: {np.mean(data_high[6]):.2f} ± {np.std(data_high[6]):.2f}")
    print(f"High Memory Load - Release Resource: {np.mean(data_high[7]):.2f} ± {np.std(data_high[7]):.2f}")
    print(f"High Memory Load - Local Dereference: {np.mean(data_high[8]):.2f} ± {np.std(data_high[8]):.2f}")



def plot_data(s_data_low, s_data_high, s_data_avg, o_data_low, o_data_high, o_data_avg):
    # plt.rcParams['font.family'] = 'Times New Roman'
    
    fig = plt.figure(figsize=(15, 5))
    gs = fig.add_gridspec(2, 1, height_ratios=[1, 1], hspace=0.5)
    
    ax1 = fig.add_subplot(gs[0])
    ax2 = fig.add_subplot(gs[1])
    
    # Define steps and colors
    steps = ['SlabID Lookup', 'Wait Memory Free', 'Memory Alloc', 'Data Transfer', 'EC', 'Pointer Set', 'Insert Global List', 'Release Resource', 'Local Dereference']
    colors = ['#bc5090', '#ff6e54', '#bc5090', '#003f5c', '#488f31', '#7a5195', '#ffa600', '#ff6e54', '#ffa600']

    # Create custom legend patches
    legend_patches = [plt.Rectangle((0,0),1,1, facecolor=color) for color in colors]
    fig.legend(legend_patches, steps, 
              title='Steps',
              bbox_to_anchor=(0.8, 0.81),
              loc='center left',
              ncol=1)

    # Convert ns to μs
    s_data_low = [[x / 1000 for x in s_data_low[i]] for i in range(6)]
    s_data_high = [[x / 1000 for x in s_data_high[i]] for i in range(6)]
    o_data_low = [[x / 1000 for x in o_data_low[i]] for i in range(6)]
    o_data_high = [[x / 1000 for x in o_data_high[i]] for i in range(6)]
    o_data_avg = [[x / 1000 for x in o_data_avg[i]] for i in range(6)]
    s_data_avg = [[x / 1000 for x in s_data_avg[i]] for i in range(6)]

    # Low memory load plot
    s_means_low = [np.mean(s_data_low[i]) for i in range(1, 6)]
    o_means_low = [np.mean(o_data_low[i]) for i in range(1, 6)]
    s_cumsum_low = np.cumsum([0] + s_means_low)[:-1]
    o_cumsum_low = np.cumsum([0] + o_means_low)[:-1]
    
    # Plot two bars for low memory load
    y_positions = [0.2, 0.4]  # Positions for the two bars
    for i, (mean, left) in enumerate(zip(s_means_low, s_cumsum_low)):
        ax1.barh(y_positions[0], mean, height=0.15, left=left, color=colors[i+1])
    for i, (mean, left) in enumerate(zip(o_means_low, o_cumsum_low)):
        ax1.barh(y_positions[1], mean, height=0.15, left=left, color=colors[i+1])

    ax1.set_title('Swap-in Breakdown (Memory Not Full)')
    ax1.set_xlabel('Time (μs)')
    ax1_x_limit = 40
    ax1.set_xlim(0, ax1_x_limit)
    ax1.set_xticks(np.arange(0, ax1_x_limit, 5))
    ax1.set_yticks(y_positions)
    ax1.set_yticklabels(['Cross-coding', 'Self-coding'])

    # # High memory load plot
    # s_means_high = [np.mean(s_data_high[i]) for i in range(6)]
    # o_means_high = [np.mean(o_data_high[i]) for i in range(6)]
    # s_cumsum_high = np.cumsum([0] + s_means_high)[:-1]
    # o_cumsum_high = np.cumsum([0] + o_means_high)[:-1]
    
    # # Plot two bars for high memory load
    # y_positions = [0.2, 0.4]  # Positions for the two bars
    # for i, (mean, left) in enumerate(zip(s_means_high, s_cumsum_high)):
    #     ax2.barh(y_positions[0], mean, height=0.15, left=left, color=colors[i])
    # for i, (mean, left) in enumerate(zip(o_means_high, o_cumsum_high)):
    #     ax2.barh(y_positions[1], mean, height=0.15, left=left, color=colors[i])

    # ax2.set_title('Swap-in Breakdown (High Memory Usage)')
    # ax2.set_xlabel('Time (μs)')
    # ax2.set_xlim(0, 1600)
    # ax2.set_xticks(np.arange(0, 1600, 200)) 
    # ax2.set_yticks(y_positions)
    # ax2.set_yticklabels(['Slab', 'Object'])

    # AVG memory load plot
    s_means_avg = [np.mean(s_data_avg[i]) for i in range(6)]
    o_means_avg = [np.mean(o_data_avg[i]) for i in range(6)]
    s_cumsum_avg = np.cumsum([0] + s_means_avg)[:-1]
    o_cumsum_avg = np.cumsum([0] + o_means_avg)[:-1]
    
    y_positions = [0.2, 0.4]  # Positions for the two bars
    for i, (mean, left) in enumerate(zip(s_means_avg, s_cumsum_avg)):
        ax2.barh(y_positions[0], mean, height=0.15, left=left, color=colors[i])
    for i, (mean, left) in enumerate(zip(o_means_avg, o_cumsum_avg)):
        ax2.barh(y_positions[1], mean, height=0.15, left=left, color=colors[i])

    ax2.set_title('Swap-in Breakdown (Average)')
    ax2.set_xlabel('Time (μs)')
    ax2_x_limit = 240
    ax2.set_xlim(0, ax2_x_limit)
    ax2.set_xticks(np.arange(0, ax2_x_limit, 20))
    ax2.set_yticks(y_positions)
    ax2.set_yticklabels(['Cross-coding', 'Self-coding'])

    # Adjust layout to prevent overlapping
    plt.subplots_adjust(right=0.8)
    
    # Save the figure with high DPI
    plt.savefig('breakdown_analysis.pdf', dpi=300, bbox_inches='tight')
    plt.savefig('breakdown_analysis.png', dpi=300, bbox_inches='tight')
    plt.close()

def main():
    parser = argparse.ArgumentParser(description='Generate breakdown analysis plots')
    parser.add_argument('cc_file', type=str, help='Input trace file path for cc test')
    parser.add_argument('sc_file', type=str, help='Input trace file path for sc test')
    args = parser.parse_args()
    
    # Read final 1w lines for swap-in while memory load is high
    slab_data_low, slab_data_high, slab_data_avg = read_final_1w_lines_and_process_data(args.cc_file)
    object_data_low, object_data_high, object_data_avg = read_final_1w_lines_and_process_data(args.sc_file)
    
    # Calculate statistics
    calculate_statistics(slab_data_low, slab_data_high)
    calculate_statistics(object_data_low, object_data_high)

    # Plot data
    plot_data(slab_data_low, slab_data_high, slab_data_avg, object_data_low, object_data_high, object_data_avg)

if __name__ == "__main__":
    main()