file=$1
size=$2

unzstd $file -c | head -n $size | tr ',' ' ' | sed -E -e '/^[0-9]+ [^ ]+ [0-9]+ [0-9]+ [0-9]+ (get|set|add|gets|cas|delete) [0-9]+$/!d'
