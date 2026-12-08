#include <fstream>
#include <iostream>

#include "apis_c.h"

#define Row 100
#define Col 100

int idX, idY;

int main(int argc, char **argv) {
    idX = atoi(argv[1]);
    idY = atoi(argv[2]);

    int64_t *A = (int64_t *)malloc(sizeof(int64_t) * Row * Col);
    int64_t *B = (int64_t *)malloc(sizeof(int64_t) * Row * Col);
    int64_t *C1 = (int64_t *)malloc(sizeof(int64_t) * Col);
    int64_t *C2 = (int64_t *)malloc(sizeof(int64_t) * Col);
    int64_t *C3 = (int64_t *)malloc(sizeof(int64_t) * Col);

    for (int i = 0; i < Row * Col; i++) {
        A[i] = rand() % 51;
        B[i] = rand() % 51;
    }

    InterChiplet::sendMessage(0, 1, idX, idY, A, 10000 * sizeof(int64_t));
    InterChiplet::sendMessage(1, 0, idX, idY, A, 10000 * sizeof(int64_t));
    InterChiplet::sendMessage(1, 1, idX, idY, A, 10000 * sizeof(int64_t));

    InterChiplet::sendMessage(0, 1, idX, idY, B, 10000 * sizeof(int64_t));
    InterChiplet::sendMessage(1, 0, idX, idY, B, 10000 * sizeof(int64_t));
    InterChiplet::sendMessage(1, 1, idX, idY, B, 10000 * sizeof(int64_t));

    InterChiplet::receiveMessage(idX, idY, 0, 1, C1, 100 * sizeof(int64_t));
    InterChiplet::receiveMessage(idX, idY, 1, 0, C2, 100 * sizeof(int64_t));
    InterChiplet::receiveMessage(idX, idY, 1, 1, C3, 100 * sizeof(int64_t));

    for (int i = 0; i < 100; i++) {
        C1[i] += C2[i];
        C1[i] += C3[i];
    }
    // The GPU kernel returns the 10x10 leading block in row-major order.
    for (int row = 0; row < 10; ++row) {
        for (int col = 0; col < 10; ++col) {
            int64_t expected = 0;
            for (int k = 0; k < Col; ++k) expected += A[row * Col + k] * B[k * Col + col];
            if (C1[row * 10 + col] != 3 * expected) {
                std::cerr << "matmul verification failed at " << row << "," << col << std::endl;
                return 1;
            }
        }
    }
    std::cout << "PASS matmul: 100 returned values match CPU reference" << std::endl;
    free(A); free(B); free(C1); free(C2); free(C3);
    return 0;
}
