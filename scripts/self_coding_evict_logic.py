parsed_list = []
with open('size_map.txt', 'r') as f:
    for line in f:
        line = line.strip()
        if not line:
            continue
        parts = line.split(',')
        entry = {}
        for part in parts:
            key, value = part.strip().split(':')
            entry[key.strip()] = int(value.strip())
        parsed_list.append(entry)

for item in parsed_list:
    size = item.get('size', 0)
    num_pages = item.get('num_pages_per_slab', 0)
    object_num_per_slab = (num_pages * 8192) // size if size > 0 else 0
    split_size = size // 4
    split_size_class = -1
    num_pages_split = 0
    split_size_aligned = 0
    # Find size class most closely matching split_size
    for i, entry in enumerate(parsed_list):
        if entry['size'] >= split_size:
            split_size_class = i
            num_pages_split = entry['num_pages_per_slab']
            split_size_aligned = entry['size']
            break
    object_num_per_slab_split = (num_pages_split * 8192) // split_size_aligned if split_size_aligned > 0 else 0
    slab_num = 1
    stripe_num = 1
    slab_set_per_stripe = (slab_num * object_num_per_slab) / (stripe_num * object_num_per_slab_split) if object_num_per_slab_split > 0 else 0
    # print(f"Initial slab set per stripe for size {size}: {slab_set_per_stripe}")
    if slab_set_per_stripe > 1:
        while slab_set_per_stripe > 1:
            stripe_num += 1
            slab_set_per_stripe = (slab_num * object_num_per_slab) / (stripe_num * object_num_per_slab_split) if object_num_per_slab_split > 0 else 0
    # print(f"After increasing stripe num, slab set per stripe for size {size}: {slab_set_per_stripe}")
    while slab_set_per_stripe < 1:
        slab_num += 1
        slab_set_per_stripe = (slab_num * object_num_per_slab) / (stripe_num * object_num_per_slab_split) if object_num_per_slab_split > 0 else 0
    if slab_set_per_stripe == 1:
        slab_set_per_stripe = slab_set_per_stripe
    else:
        slab_num -= 1
        slab_set_per_stripe = (slab_num * object_num_per_slab) / (stripe_num * object_num_per_slab_split) if object_num_per_slab_split > 0 else 0

    if stripe_num > 1:
        print(f"Slab num per stripe for size {size}: {slab_set_per_stripe}")
        print(f"Slab num: {slab_num}, Stripe num: {stripe_num}")