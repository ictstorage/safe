#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "isa-l.h"

#define TEST_LEN  1024
#define TEST_SIZE (TEST_LEN / 2)

#ifndef TEST_SOURCES
#define TEST_SOURCES 16
#endif
#ifndef RANDOMS
#define RANDOMS 10
#endif

#define MMAX TEST_SOURCES
#define KMAX TEST_SOURCES

#define TEST_SEED 11

typedef unsigned char u8;

// Generate Random errors
static void gen_err_list(unsigned char *src_err_list, unsigned char *src_in_err, 
                        int *pnerrs, int *pnsrcerrs, int k, int m) {
    int i, err;
    int nerrs = 0, nsrcerrs = 0;

    for (i = 0, nerrs = 0, nsrcerrs = 0; i < m && nerrs < m - k; i++) {
        err = 1 & rand();
        src_in_err[i] = err;
        if (err) {
            src_err_list[nerrs++] = i;
            if (i < k) {
                nsrcerrs++;
            }
        }
    }
    if (nerrs == 0) { // should have at least one error
        err = rand() % m;
        src_err_list[nerrs++] = err;
        src_in_err[err] = 1;
        if (err < k)
            nsrcerrs = 1;
    }
    *pnerrs = nerrs;
    *pnsrcerrs = nsrcerrs;
}

#define NO_INVERT_MATRIX -2 // Error code: Matrix is not invertible
// Generate decode matrix from encode matrix
static int
gf_gen_decode_matrix(unsigned char *encode_matrix, unsigned char *decode_matrix,
                     unsigned char *invert_matrix, unsigned int *decode_index,
                     unsigned char *src_err_list, unsigned char *src_in_err, int nerrs,
                     int nsrcerrs, int k, int m)
{
        int i, j, p;
        int r;
        unsigned char *backup, *b, s;
        int incr = 0;

        b = (u8 *)malloc(MMAX * KMAX);
        backup = (u8 *)malloc(MMAX * KMAX);

        if (b == NULL || backup == NULL) {
                printf("Test failure! Error with malloc\n");
                free(b);
                free(backup);
                return -1;
        }
        // Construct matrix b by removing error rows
        for (i = 0, r = 0; i < k; i++, r++) {
                while (src_in_err[r])
                        r++;
                for (j = 0; j < k; j++) {
                        b[k * i + j] = encode_matrix[k * r + j];
                        backup[k * i + j] = encode_matrix[k * r + j];
                }
                decode_index[i] = r;
        }
        incr = 0;
        while (gf_invert_matrix(b, invert_matrix, k) < 0) {
                if (nerrs == (m - k)) {
                        free(b);
                        free(backup);
                        printf("BAD MATRIX\n");
                        return NO_INVERT_MATRIX;
                }
                incr++;
                memcpy(b, backup, MMAX * KMAX);
                for (i = nsrcerrs; i < nerrs - nsrcerrs; i++) {
                        if (src_err_list[i] == (decode_index[k - 1] + incr)) {
                                // skip the erased parity line
                                incr++;
                                continue;
                        }
                }
                if (decode_index[k - 1] + incr >= m) {
                        free(b);
                        free(backup);
                        printf("BAD MATRIX\n");
                        return NO_INVERT_MATRIX;
                }
                decode_index[k - 1] += incr;
                for (j = 0; j < k; j++)
                        b[k * (k - 1) + j] = encode_matrix[k * decode_index[k - 1] + j];
        };

        for (i = 0; i < nsrcerrs; i++) {
                for (j = 0; j < k; j++) {
                        decode_matrix[k * i + j] = invert_matrix[k * src_err_list[i] + j];
                }
        }
        /* src_err_list from encode_matrix * invert of b for parity decoding */
        for (p = nsrcerrs; p < nerrs; p++) {
                for (i = 0; i < k; i++) {
                        s = 0;
                        for (j = 0; j < k; j++)
                                s ^= gf_mul(invert_matrix[j * k + i],
                                            encode_matrix[k * src_err_list[p] + j]);

                        decode_matrix[k * p + i] = s;
                }
        }
        free(b);
        free(backup);
        return 0;
}

int main(int argc, char *argv[]) {
    int re = -1;
    int i, j, m, k;
    int nerrs, nsrcerrs;
    void *buf;
    unsigned int decode_index[MMAX];
    unsigned char *buffs[TEST_SOURCES] = { NULL };
    unsigned char *temp_buffs[TEST_SOURCES] = { NULL };
    unsigned char *encode_matrix = NULL, *decode_matrix = NULL;
    unsigned char *invert_matrix = NULL, *g_tbls = NULL;
    unsigned char src_in_err[TEST_SOURCES], src_err_list[TEST_SOURCES];
    unsigned char *recov[TEST_SOURCES];

    srand(TEST_SEED);

    // Allocate the arrays
    for (i = 0; i < TEST_SOURCES; i++) {
        buffs[i] = static_cast<unsigned char*>(malloc(TEST_LEN));
        if (buffs[i] == NULL) {
            printf("alloc error: Fail");
            goto exit;
        }
    }

    for (i = 0; i < TEST_SOURCES; i++) {
        temp_buffs[i] = static_cast<unsigned char*>(malloc(TEST_LEN));
        if (temp_buffs[i] == NULL) {
            printf("alloc error: Fail");
            goto exit;
        }
    }

    // Allocate matrices
    encode_matrix = static_cast<unsigned char*>(malloc(MMAX * KMAX));
    decode_matrix = static_cast<unsigned char*>(malloc(MMAX * KMAX));
    invert_matrix = static_cast<unsigned char*>(malloc(MMAX * KMAX));
    g_tbls = static_cast<unsigned char*>(malloc(KMAX * TEST_SOURCES * 32));
    if (!encode_matrix || !decode_matrix || !invert_matrix || !g_tbls) {
        printf("Test failure! Error with malloc\n");
        goto exit;
    }

    // Basic test with Cauchy matrix
    m = 6;  // Total number of fragments
    k = 4;  // Number of data fragments
    assert((m <= MMAX) && (k <= KMAX));

    // Make random data
    for (i = 0; i < k; i++)
        for (j = 0; j < TEST_LEN; j++)
            buffs[i][j] = rand();

    // Generate encode matrix using Cauchy method
    gf_gen_cauchy1_matrix(encode_matrix, m, k);

    // Generate g_tbls from encode matrix
    ec_init_tables(k, m - k, &encode_matrix[k * k], g_tbls);

    // Perform encoding
    ec_encode_data(TEST_LEN, k, m - k, g_tbls, buffs, &buffs[k]);

    // Choose random buffers to be in erasure
    memset(src_in_err, 0, TEST_SOURCES);
    gen_err_list(src_err_list, src_in_err, &nerrs, &nsrcerrs, k, m);

    // Generate decode matrix
    re = gf_gen_decode_matrix(encode_matrix, decode_matrix, invert_matrix, decode_index,
                            src_err_list, src_in_err, nerrs, nsrcerrs, k, m);
    if (re != 0) {
        printf("Fail to generate decode matrix\n");
        goto exit;
    }
    
    // Pack recovery array
    for (i = 0; i < k; i++) {
        recov[i] = buffs[decode_index[i]];
    }

    // Recover data
    ec_init_tables(k, nerrs, decode_matrix, g_tbls);
    ec_encode_data(TEST_LEN, k, nerrs, g_tbls, recov, &temp_buffs[k]);
    
    // Verify recovered data
    for (i = 0; i < nerrs; i++) {
        if (0 != memcmp(temp_buffs[k + i], buffs[src_err_list[i]], TEST_LEN)) {
            printf("Error recovery failed\n");
            re = -1;
            goto exit;
        }
    }

    printf("EC tests passed\n");
    re = 0;

exit:
    for (i = 0; i < TEST_SOURCES; i++) {
        if (buffs[i]) free(buffs[i]);
        if (temp_buffs[i]) free(temp_buffs[i]);
    }
    free(encode_matrix);
    free(decode_matrix);
    free(invert_matrix);
    free(g_tbls);

    return re;
}
