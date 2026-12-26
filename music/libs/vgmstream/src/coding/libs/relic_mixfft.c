/* The Fourier transform Relic's sound format needs: y[k] = sum of x[m] * exp(-2 * pi * i * k * m / n).
 *
 * Written for this project from that definition: halves first, as long as the length is even, and the sum itself for what is
 * left. It takes the place of the library the original used, whose terms forbid commercial use. */

#include <math.h>

#define MOST 2048

/* The turns of a circle in n steps, kept for the length asked for last. */
static _Thread_local int turns_of;
static _Thread_local double turn_cos[MOST], turn_sin[MOST];

/* Every `stride`-th value of x, n of them, into y. `all`: the whole length, which the turns are counted in. */
static void transform(int n, int stride, const float* x_re, const float* x_im, double* y_re, double* y_im, int all) {
    const int turn = all / n;

    if (n % 2) {
        for (int k = 0; k < n; k++) {
            double re = 0.0, im = 0.0;
            for (int m = 0; m < n; m++) {
                const int at = (int)((long long)k * m % n) * turn;
                const double a = x_re[m * stride], b = x_im[m * stride];
                re += a * turn_cos[at] + b * turn_sin[at];
                im += b * turn_cos[at] - a * turn_sin[at];
            }
            y_re[k] = re;
            y_im[k] = im;
        }
        return;
    }

    const int half = n / 2;
    transform(half, stride * 2, x_re, x_im, y_re, y_im, all);
    transform(half, stride * 2, x_re + stride, x_im + stride, y_re + half, y_im + half, all);
    for (int k = 0; k < half; k++) {
        const double c = turn_cos[k * turn], s = turn_sin[k * turn];
        const double a = y_re[half + k], b = y_im[half + k];
        const double re = a * c + b * s, im = b * c - a * s;
        y_re[half + k] = y_re[k] - re;
        y_im[half + k] = y_im[k] - im;
        y_re[k] += re;
        y_im[k] += im;
    }
}

void relic_mixfft_fft(int n, float* xRe, float* xIm, float* yRe, float* yIm) {
    double re[MOST], im[MOST];
    if (n < 1 || n > MOST)
        return;
    if (turns_of != n) {
        for (int i = 0; i < n; i++) {
            const double angle = 2.0 * 3.14159265358979323846 * i / n;
            turn_cos[i] = cos(angle);
            turn_sin[i] = sin(angle);
        }
        turns_of = n;
    }
    transform(n, 1, xRe, xIm, re, im, n);
    for (int i = 0; i < n; i++) {
        yRe[i] = (float)re[i];
        yIm[i] = (float)im[i];
    }
}
