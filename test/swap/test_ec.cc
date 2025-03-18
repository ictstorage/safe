#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <isa-l.h>
#include <iostream>

int main() {
    // EC parameters
    const int k = 4;  // number of data shards
    const int m = 2;  // number of parity shards
    const int total_shards = k + m;
    const size_t shard_size = 4096;  // 4KB per shard
    
    // Allocate memory for shards
    unsigned char* data[total_shards];
    unsigned char* recovered[total_shards];
    for (int i = 0; i < total_shards; i++) {
        data[i] = (unsigned char*)malloc(shard_size);
        recovered[i] = (unsigned char*)malloc(shard_size);
        
        if (i < k) {
            // Fill data shards with some pattern
            for (size_t j = 0; j < shard_size; j++) {
                data[i][j] = (i * j + i) % 256;
            }
        } else {
            // Initialize parity shards to zero
            memset(data[i], 0, shard_size);
        }
    }
    
    // Allocate encode/decode matrices
    unsigned char* encode_matrix = (unsigned char*)malloc(k * total_shards);
    unsigned char* decode_matrix = (unsigned char*)malloc(k * total_shards);
    unsigned char* invert_matrix = (unsigned char*)malloc(k * k);
    unsigned char* temp_matrix = (unsigned char*)malloc(k * total_shards);
    
    // Generate encoding matrix
    gf_gen_cauchy1_matrix(encode_matrix, total_shards, k);
    
    // Allocate table memory for encoding
    unsigned char* g_tbls = (unsigned char*)malloc(k * m * 32);
    
    // Initialize tables for encoding
    ec_init_tables(k, m, &encode_matrix[k * k], g_tbls);
    
    // Create pointers to data and parity shards
    unsigned char* data_ptrs[k];
    unsigned char* parity_ptrs[m];
    
    for (int i = 0; i < k; i++)
        data_ptrs[i] = data[i];
    for (int i = 0; i < m; i++)
        parity_ptrs[i] = data[k + i];
    
    // Encode the data
    ec_encode_data(shard_size, k, m, g_tbls, data_ptrs, parity_ptrs);
    
    std::cout << "Encoding complete.\n";
    
    // Copy encoded data for recovery tests
    for (int i = 0; i < total_shards; i++) {
        memcpy(recovered[i], data[i], shard_size);
    }
    
    // Simulate erasures: lose 2 data shards (0 and 2)
    int erasures[3] = {0, 2, -1};  // -1 terminates the list
    for (int i = 0; erasures[i] != -1; i++) {
        std::cout << "Erasing shard " << erasures[i] << std::endl;
        memset(recovered[erasures[i]], 0, shard_size);
    }
    
    // Mark which shards are available
    int source_idx[k];
    int j = 0;
    for (int i = 0; i < total_shards && j < k; i++) {
        bool is_erased = false;
        for (int e = 0; erasures[e] != -1; e++) {
            if (erasures[e] == i) {
                is_erased = true;
                break;
            }
        }
        if (!is_erased) {
            source_idx[j++] = i;
        }
    }
    
    // Generate decode matrix
    if (gf_gen_decode_matrix(encode_matrix, decode_matrix, invert_matrix, 
                            temp_matrix, erasures, k, total_shards) != 0) {
        std::cerr << "Decode matrix generation failed!\n";
        return 1;
    }
    
    // Count erasures
    int num_erasures = 0;
    while (erasures[num_erasures] != -1) num_erasures++;
    
    // Create table for decoding
    unsigned char* decode_tbls = (unsigned char*)malloc(k * num_erasures * 32);
    ec_init_tables(k, num_erasures, decode_matrix, decode_tbls);
    
    // Create input and output recovery pointers
    unsigned char* recover_input[k];
    unsigned char* recover_output[num_erasures];
    
    // Set up input pointers (available shards)
    for (int i = 0; i < k; i++) {
        recover_input[i] = recovered[source_idx[i]];
    }
    
    // Set up output pointers (shards to recover)
    for (int i = 0; i < num_erasures; i++) {
        recover_output[i] = recovered[erasures[i]];
    }
    
    // Recover the data
    ec_encode_data(shard_size, k, num_erasures, decode_tbls, recover_input, recover_output);
    
    std::cout << "Recovery complete. Verifying...\n";
    
    // Verify recovery
    bool success = true;
    for (int i = 0; i < k; i++) {
        if (memcmp(data[i], recovered[i], shard_size) != 0) {
            std::cout << "Shard " << i << " recovery failed!\n";
            success = false;
        }
    }
    
    if (success) {
        std::cout << "Recovery successful: all data matches original.\n";
    } else {
        std::cout << "Recovery failed: data mismatch detected.\n";
    }
    
    // Cleanup
    for (int i = 0; i < total_shards; i++) {
        free(data[i]);
        free(recovered[i]);
    }
    
    free(encode_matrix);
    free(decode_matrix);
    free(invert_matrix);
    free(temp_matrix);
    free(g_tbls);
    free(decode_tbls);
    
    return 0;
}