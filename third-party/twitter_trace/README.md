# Get Twitter Trace With wget
We choose cluster cluster 6, 8, 9 for evaluation. You can download the trace by running the following command:
```shell
cd safe

# Download the Cluster 6 trace
wget -P third-party/twitter_trace/ https://ftp.pdl.cmu.edu/pub/datasets/twemcacheWorkload/open_source/cluster6.sort.zst

# Unzip the trace
bash third-party/twitter_trace/unzstd.sh cluster6.sort.zst 50000000 > cluster6-50m
```
