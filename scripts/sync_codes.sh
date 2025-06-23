#!/bin/bash
# filepath: /home/hongkang/sync_code.sh

# 节点列表
NODES=("hongkang@10.118.0.42" "hongkang@10.118.0.35" "hongkang@10.118.0.36" "hongkang@10.118.0.40" "hongkang@10.118.0.48" "hongkang@10.118.0.45")

# 源代码路径（末尾必须带斜杠以确保内容同步而不是目录本身）
SOURCE_PATH="/home/hongkang/safe/"

# 定义排除选项（每个目录单独指定一个 --exclude 参数）
EXCLUDE_OPTIONS=(
  "--exclude=third-party/**"  # 排除整个 traces 目录及其所有内容
  "--exclude=.git/**"    # 排除 .git 目录
  "--exclude=build/**"   # 排除 build 目录
  "--exclude=build_release/**"   # 排除 build 目录
  "--exclude=.cache/**"   # 排除 build 目录
  "--exclude=data/**"   # 排除 build 目录
  "--exclude=*.o"        # 排除所有目标文件
  "--exclude=rdma_config.json"
)

# 同步到每个节点
for node in "${NODES[@]}"; do
  echo "正在同步到 $node..."
  
  # 先使用 --dry-run 显示将要传输的文件，但不实际传输
  echo "以下是将被传输的文件："
  rsync -avzn "${EXCLUDE_OPTIONS[@]}" "$SOURCE_PATH" "$node:$SOURCE_PATH" | head -20
  echo "..."
  
  # 询问是否继续
  read -p "是否继续同步到 $node? (y/n) " -n 1 -r
  echo
  if [[ ! $REPLY =~ ^[Yy]$ ]]; then
    echo "跳过 $node"
    continue
  fi
  
  # 实际执行同步
  rsync -avz "${EXCLUDE_OPTIONS[@]}" "$SOURCE_PATH" "$node:$SOURCE_PATH"
  
  echo "完成同步到 $node"
  echo "-----------------------------------"
done

echo "所有同步操作完成!"
