# 读取文件并建立size_class到size的映射
size_map = {}

with open('size_map.txt', 'r') as file:
    for line in file:
        # 提取sc和size
        parts = line.strip().split(', ')
        sc = None
        size = None
        
        for part in parts:
            if part.startswith('sc:'):
                sc = int(part.split(': ')[1])
            elif part.startswith('size:'):
                size = int(part.split(': ')[1])
        
        if sc is not None and size is not None:
            size_map[sc] = size

# 按size_class排序
size_classes = sorted(size_map.keys())

# 计算每个size_class的额外存储开销
print("sc\tsize\tsplit\tsplit_sc\tsplit_size\textra_overhead")
for sc in size_classes:
    size = size_map[sc]
    split = size / 4
    
    # 找到第一个比split大的size class
    split_sc = None
    for candidate_sc in size_classes:
        if size_map[candidate_sc] >= split:
            split_sc = candidate_sc
            break
    
    if split_sc is not None:
        split_size = size_map[split_sc]
        # 计算额外的存储开销: split / split_size
        extra_overhead = split / split_size
        if extra_overhead < 1.0:
            print(f"{sc}\t{size}\t{split:.1f}\t{split_sc}\t{split_size}\t{extra_overhead:.3f}")
