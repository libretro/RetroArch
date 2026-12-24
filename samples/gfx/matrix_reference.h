/* Independent full column-major product for the graphics tests. */
#ifndef TEST_MATRIX_REFERENCE_H
#define TEST_MATRIX_REFERENCE_H

static void test_matrix_product(float *out, const float *a, const float *b)
{
   unsigned row, col, k;
   for (col = 0; col < 4; col++)
      for (row = 0; row < 4; row++)
      {
         float sum = 0.0f;
         for (k = 0; k < 4; k++)
            sum += a[4 * k + row] * b[4 * col + k];
         out[4 * col + row] = sum;
      }
}

#endif
