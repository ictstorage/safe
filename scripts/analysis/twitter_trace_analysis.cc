#if 0
proName="${0%.*}"
g++ -o $proName "$0" -O3
./$proName "$@"
rm $proName
exit
#endif
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include<stdio.h>
#include <unordered_map>

// Open file from command line
// Trace file format:
// timestamp: the time when the cache receives the request, in sec
// anonymized key: the original key with anonymization
// key size: the size of key in bytes
// value size: the size of value in bytes
// client id: the anonymized clients (frontend service) who sends the request
// operation: one of get/gets/set/add/replace/cas/append/prepend/delete/incr/decr
// TTL: the time-to-live (TTL) of the object set by the client, it is 0 when the request is not a write request

// Get the key+value size distribution
// 0 - 64 bytes
// 64 - 128 bytes
// 128 - 256 bytes
// 256 - 512 bytes
// 512 - 1K bytes
// 1K - 2K bytes
// 2K - 4K bytes
// 4K - 8K bytes
// 8K - 16K bytes
// 16K - 32K bytes
// 32K - 64K bytes
// 64K - 128K bytes
// 128K - 256K bytes
// If the size is larger than 256K bytes, it is not supported by the current implementation
// Record in > 256K bytes

uint64_t key_size_distribution[14] = {0};
std::unordered_map<std::string, int>* if_exist_map;

void parse_trace_line(char *line)
{
    // Line example:
    // 0,xP0QPL3/BpWwgsKpS83TExHlSUda3WXTbs9lntzO36I=,44,227,1,get,0
    char *token;
    char *saveptr;
    char *value = NULL;
    int key_size = 0;
    int value_size = 0;
    int i = 0;
    char *operation = NULL;
    char *ttl = NULL;
    char *client_id = NULL;
    char *timestamp = NULL;
    char *key_size_str = NULL;
    char *value_size_str = NULL;
    char *operation_str = NULL;
    char *ttl_str = NULL;
    char *client_id_str = NULL;
    char *timestamp_str = NULL;
    char *line_copy = strdup(line);
    if (line_copy == NULL) {
        printf("Error allocating memory for line copy\n");
        return;
    }

    // Tokenize the line
    token = strtok_r(line_copy, ", ", &saveptr);
    while (token != NULL) {
        if (i == 1) {
            std::string key(token);
            if (if_exist_map->find(key) != if_exist_map->end()) {
                free(line_copy);
                return;
            }
            if_exist_map->insert(std::make_pair(key, 1));
        } else if (i == 2) {
            key_size_str = token;
            key_size = atoi(key_size_str);
        } else if (i == 3) {
            value_size_str = token;
            value_size = atoi(value_size_str);
        }
        i++;
        token = strtok_r(NULL, ", ", &saveptr);
    }
    free(line_copy);
    if (key_size_str == NULL || value_size_str == NULL) {
        printf("Key size or value size is not found\n");
        return;
    }
    if (key_size < 0 || value_size < 0) {
        printf("Key size or value size is negative\n");
        return;
    }
    if (key_size > 256 * 1024 || value_size > 256 * 1024) {
        printf("Key size or value size is larger than 256K bytes\n");
        return;
    }

    if (key_size + value_size > 256 * 1024) {
        printf("Key+value size is larger than 256K bytes\n");
        return;
    }
    if (value_size == 0) {
        value_size = 16;
    }
    if (value_size < 64) {
        key_size_distribution[0] += value_size;
    } else if (value_size < 128) {
        key_size_distribution[1] += value_size;
    } else if (value_size < 256) {
        key_size_distribution[2] += value_size;
    } else if (value_size < 512) {
        key_size_distribution[3] += value_size;
    } else if (value_size < 1024) {
        key_size_distribution[4] += value_size;
    } else if (value_size < 2048) {
        key_size_distribution[5] += value_size;
    } else if (value_size < 4096) {
        key_size_distribution[6] += value_size;
    } else if (value_size < 8192) {
        key_size_distribution[7] += value_size;
    } else if (value_size < 16384) {
        key_size_distribution[8] += value_size;
    } else if (value_size < 32768) {
        key_size_distribution[9] += value_size;
    } else if (value_size < 65536) {
        key_size_distribution[10] += value_size;
    } else if (value_size < 131072) {
        key_size_distribution[11] += value_size;
    } else if (value_size < 262144) {
        key_size_distribution[12] += value_size;
    } else {
        key_size_distribution[13] += value_size;
    }
}

int main(int argc, char *argv[])
{
    if (argc != 2) {
        printf("Usage: %s <trace_file>\n", argv[0]);
        return 1;
    }

    if_exist_map = new std::unordered_map<std::string, int>();
    memset(key_size_distribution, 0, sizeof(key_size_distribution));

    FILE *fp = fopen(argv[1], "r");
    if (fp == NULL) {
        printf("Error opening file: %s\n", argv[1]);
        return 1;
    }

    char line[256];
    int count = 0;
    while (fgets(line, sizeof(line), fp)) {
        parse_trace_line(line);
        count++;
        if (count % 1000000 == 0) {
            printf("Processed %d lines\n", count);
        }

        // only process the first 100 million lines
        if (count >= 1000000000) {
            break;
        }
    }

    fclose(fp);


    auto total_size = 0UL;
    for (int i = 0; i < 14; i++) {
        total_size += key_size_distribution[i];
    }
    printf("Total size: %lu bytes\n", total_size);
    printf("Key+value size distribution:\n");
    printf("0 - 64 bytes: %lu, percentage: %f\n", key_size_distribution[0], (double)key_size_distribution[0] / total_size * 100);
    printf("64 - 128 bytes: %lu, percentage: %f\n", key_size_distribution[1], (double)key_size_distribution[1] / total_size * 100);
    printf("128 - 256 bytes: %lu, percentage: %f\n", key_size_distribution[2], (double)key_size_distribution[2] / total_size * 100);
    printf("256 - 512 bytes: %lu, percentage: %f\n", key_size_distribution[3], (double)key_size_distribution[3] / total_size * 100);
    printf("512 - 1K bytes: %lu, percentage: %f\n", key_size_distribution[4], (double)key_size_distribution[4] / total_size * 100);
    printf("1K - 2K bytes: %lu, percentage: %f\n", key_size_distribution[5], (double)key_size_distribution[5] / total_size * 100);
    printf("2K - 4K bytes: %lu, percentage: %f\n", key_size_distribution[6], (double)key_size_distribution[6] / total_size * 100);
    printf("4K - 8K bytes: %lu, percentage: %f\n", key_size_distribution[7], (double)key_size_distribution[7] / total_size * 100);
    printf("8K - 16K bytes: %lu, percentage: %f\n", key_size_distribution[8], (double)key_size_distribution[8] / total_size * 100);
    printf("16K - 32K bytes: %lu, percentage: %f\n", key_size_distribution[9], (double)key_size_distribution[9] / total_size * 100);
    printf("32K - 64K bytes: %lu, percentage: %f\n", key_size_distribution[10], (double)key_size_distribution[10] / total_size * 100);
    printf("64K - 128K bytes: %lu, percentage: %f\n", key_size_distribution[11], (double)key_size_distribution[11] / total_size * 100);
    printf("128K - 256K bytes: %lu, percentage: %f\n", key_size_distribution[12], (double)key_size_distribution[12] / total_size * 100);
    printf("256K - 512K bytes: %lu, percentage: %f\n", key_size_distribution[13], (double)key_size_distribution[13] / total_size * 100);
    printf("Key+value size distribution end\n");

    return 0;

}
