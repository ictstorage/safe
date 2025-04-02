import numpy as np

import matplotlib.pyplot as plt

# Data for object size distribution
size_ranges = [
    '0-64B', '64-128B', '128-256B', '256-512B', '512-1K', 
    '1K-2K', '2K-4K', '4K-8K', '8K-16K', '16K-32K',
    '32K-64K', '64K-128K', '128K-256K', '256K-512K'
]

percentages = [
    8.599469, 0.000000, 0.033441, 4.501044, 16.685206,
    28.371327, 28.196891, 12.013185, 1.599437, 0.000000,
    0.000000, 0.000000, 0.000000, 0.000000
]

# Create figure and plot
plt.figure(figsize=(12, 6))
bars = plt.bar(size_ranges, percentages, color=plt.cm.viridis(np.linspace(0.2, 0.8, len(size_ranges))))

# Add percentage labels on top of each bar
for bar in bars:
    height = bar.get_height()
    if height > 0.01:  # Only add labels to visible bars
        plt.text(
            bar.get_x() + bar.get_width()/2.,
            height + 0.3,
            f'{height:.2f}%',
            ha='center', va='bottom',
            fontweight='bold'
        )

# Add labels and title
plt.title('Twitter Trace Cluster006 Object Size Distribution', fontsize=14, fontweight='bold')
plt.xlabel('Object Size Range', fontsize=12)
plt.ylabel('Space Occupancy Percentage (%)', fontsize=12)
plt.xticks(rotation=45, ha='right')
plt.grid(axis='y', linestyle='--', alpha=0.7)
plt.tight_layout()

# Save and show the figure
plt.savefig('object_size_distribution.png', dpi=300)
plt.show()